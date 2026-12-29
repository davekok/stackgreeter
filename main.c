/*
 * stackgreeter - a login screen for greetd, a sibling of stacktask,
 * stackterm and stackfolder.
 *
 * Copyright (C) 2026 Dave Kok
 *
 * This program is free software: you can redistribute it and/or modify it
 * under the terms of the GNU General Public License as published by the Free
 * Software Foundation, either version 3 of the License, or (at your option)
 * any later version. See LICENSE.
 *
 * greetd runs it inside labwc. Every monitor gets a layer-shell surface with
 * the wallpaper; the first one also holds the panel: user name, password,
 * session, and Reboot, Shut down and Log in.
 *
 * It talks to greetd over $GREETD_SOCK: each message is a 32-bit length in
 * native byte order followed by that many bytes of JSON. The replies are
 * flat objects of strings, which is all the JSON parsed here.
 *
 * Without $GREETD_SOCK (or with --demo) it runs as a demo: any non-empty
 * password logs in by printing the session's command, and Escape quits.
 */

#include <gtk/gtk.h>
#include <gtk4-layer-shell.h>
#include <gio/gunixsocketaddress.h>
#include <errno.h>
#include <string.h>

#include "stack-theme-client.h"

#define APP_ID      "nl.davekok.StackGreeter"
#ifndef VERSION
#define VERSION "0.1.2"        /* normally set by the Makefile */
#endif
#ifndef SYSCONFDIR
#define SYSCONFDIR "/etc"
#endif
#define CONFIG_FILE        SYSCONFDIR "/stackgreeter/stackgreeter.conf"
#define DEFAULT_WALLPAPER  "/usr/share/images/desktop-base/default"
#define DEFAULT_X11_PREFIX "startx /usr/bin/env"
#define FIELD_WIDTH        240  /* the window grows around them */
#define MAX_REPLY          65536

/* ------------------------------------------------------------------ */
/* State                                                              */

typedef struct {
    char    *id;        /* desktop file name without .desktop */
    char    *name;
    char   **cmd;
    char    *desktops;  /* DesktopNames, ':' separated, or NULL */
    gboolean x11;
} Session;

static struct {
    GtkApplication *app;
    gboolean        demo;
    gboolean        test;  /* --test or --demo: no reboot, no shutdown, Escape quits */
    char           *config_path;

    /* configuration */
    char   *wallpaper;
    char  **x11_prefix;
    char   *default_session;

    GPtrArray  *sessions;  /* Session* */
    GdkTexture *texture;   /* the wallpaper, or NULL */
    gboolean    themed;    /* the background is the remembered user's theme's: */
    int         bg_mode;   /* ... its mode (stack_theme_client_bg_mode()) */
    GdkRGBA     bg_color;  /* ... and colour */

    GtkWindow *main;       /* the surface with the panel */
    GPtrArray *others;     /* GtkWindow*: wallpaper only */
    GtkWidget *card, *user, *pass, *session, *message, *login, *clock;
    gboolean   busy;
    char      *msg;        /* the message line: a message, or ... */
    gboolean   msg_error;
    const char *hint;      /* ... while the pointer or focus is on an icon, its name */
} S;

/* greetd conversation */
static struct {
    GSocketConnection *conn;
    GInputStream      *in;
    GOutputStream     *out;
    guint32            len;
    char              *buf;
    gboolean  created;     /* a session exists in greetd */
    gboolean  answered;    /* the password field went to the first secret prompt */
    gboolean  starting;    /* start_session sent */
    gboolean  cancelling;  /* cancel_session sent, its reply to be ignored */
    GString  *info;        /* PAM info and error messages, shown together */
} G;

static void login(void);

/* ------------------------------------------------------------------ */
/* Configuration and the last login                                   */

static void load_config(void)
{
    GKeyFile *kf = g_key_file_new();
    GError *err = NULL;
    if (!g_key_file_load_from_file(kf, S.config_path, G_KEY_FILE_NONE, &err)) {
        if (!g_error_matches(err, G_FILE_ERROR, G_FILE_ERROR_NOENT))
            g_warning("%s: %s", S.config_path, err->message);
        g_clear_error(&err);
    }
    S.wallpaper = g_key_file_get_string(kf, "greeter", "wallpaper", NULL);
    if (!S.wallpaper)
        S.wallpaper = g_strdup(DEFAULT_WALLPAPER);
    S.default_session = g_key_file_get_string(kf, "greeter", "session", NULL);

    char *prefix = g_key_file_get_string(kf, "greeter", "x11-prefix", NULL);
    if (!g_shell_parse_argv(prefix ? prefix : DEFAULT_X11_PREFIX, NULL, &S.x11_prefix, &err)) {
        /* an empty prefix runs X11 sessions as they are */
        if (!g_error_matches(err, G_SHELL_ERROR, G_SHELL_ERROR_EMPTY_STRING))
            g_warning("%s: x11-prefix: %s", S.config_path, err->message);
        g_clear_error(&err);
        S.x11_prefix = g_new0(char *, 1);
    }
    g_free(prefix);
    g_key_file_unref(kf);
}

/* The greeter's own state: greetd's user has a home in /var/lib/greetd */
static char *state_path(void)
{
    return g_build_filename(g_get_user_state_dir(), "stackgreeter", "state", NULL);
}

static void load_state(char **user, char **session)
{
    char *path = state_path();
    GKeyFile *kf = g_key_file_new();
    if (g_key_file_load_from_file(kf, path, G_KEY_FILE_NONE, NULL)) {
        *user = g_key_file_get_string(kf, "last", "user", NULL);
        *session = g_key_file_get_string(kf, "last", "session", NULL);
    }
    g_key_file_unref(kf);
    g_free(path);
}

static void save_state(const char *user, const char *session)
{
    char *path = state_path();
    char *dir = g_path_get_dirname(path);
    GKeyFile *kf = g_key_file_new();
    GError *err = NULL;
    g_key_file_set_string(kf, "last", "user", user);
    g_key_file_set_string(kf, "last", "session", session);
    if (g_mkdir_with_parents(dir, 0700) < 0 || !g_key_file_save_to_file(kf, path, &err)) {
        g_warning("%s: %s", path, err ? err->message : g_strerror(errno));
        g_clear_error(&err);
    }
    g_key_file_unref(kf);
    g_free(dir);
    g_free(path);
}

/* ------------------------------------------------------------------ */
/* Sessions: /usr/share/wayland-sessions and /usr/share/xsessions     */

static void session_free(gpointer p)
{
    Session *s = p;
    g_free(s->id);
    g_free(s->name);
    g_strfreev(s->cmd);
    g_free(s->desktops);
    g_free(s);
}

static gboolean program_exists(const char *prog)
{
    if (g_path_is_absolute(prog))
        return g_file_test(prog, G_FILE_TEST_IS_EXECUTABLE);
    char *path = g_find_program_in_path(prog);
    g_free(path);
    return path != NULL;
}

/* Exec= without its field codes (%f, %U, ...); %% is a percent sign */
static char **parse_exec(const char *exec)
{
    char **argv;
    if (!g_shell_parse_argv(exec, NULL, &argv, NULL))
        return NULL;
    GPtrArray *out = g_ptr_array_new();
    for (char **a = argv; *a; a++) {
        if ((*a)[0] == '%' && (*a)[1] && !(*a)[2] && (*a)[1] != '%')
            continue;
        GString *s = g_string_new(NULL);
        for (const char *c = *a; *c; c++) {
            if (c[0] == '%' && c[1] == '%')
                c++;
            g_string_append_c(s, *c);
        }
        g_ptr_array_add(out, g_string_free(s, FALSE));
    }
    g_strfreev(argv);
    if (out->len == 0) {
        g_ptr_array_free(out, TRUE);
        return NULL;
    }
    g_ptr_array_add(out, NULL);
    return (char **)g_ptr_array_free(out, FALSE);
}

static gboolean session_known(const char *id, gboolean x11)
{
    for (guint i = 0; i < S.sessions->len; i++) {
        Session *s = g_ptr_array_index(S.sessions, i);
        if (s->x11 == x11 && strcmp(s->id, id) == 0)
            return TRUE;
    }
    return FALSE;
}

static void load_session(const char *path, const char *id, gboolean x11)
{
    GKeyFile *kf = g_key_file_new();
    const char *g = G_KEY_FILE_DESKTOP_GROUP;
    if (!g_key_file_load_from_file(kf, path, G_KEY_FILE_NONE, NULL) ||
        g_key_file_get_boolean(kf, g, G_KEY_FILE_DESKTOP_KEY_HIDDEN, NULL) ||
        g_key_file_get_boolean(kf, g, G_KEY_FILE_DESKTOP_KEY_NO_DISPLAY, NULL)) {
        g_key_file_unref(kf);
        return;
    }
    char *name = g_key_file_get_locale_string(kf, g, G_KEY_FILE_DESKTOP_KEY_NAME, NULL, NULL);
    char *exec = g_key_file_get_string(kf, g, G_KEY_FILE_DESKTOP_KEY_EXEC, NULL);
    char *try = g_key_file_get_string(kf, g, G_KEY_FILE_DESKTOP_KEY_TRY_EXEC, NULL);
    char **cmd = exec ? parse_exec(exec) : NULL;
    if (name && cmd && (!try || program_exists(try))) {
        Session *s = g_new0(Session, 1);
        s->id = g_strdup(id);
        s->name = name;
        s->cmd = cmd;
        s->x11 = x11;
        char **names = g_key_file_get_string_list(kf, g, "DesktopNames", NULL, NULL);
        if (names && names[0])
            s->desktops = g_strjoinv(":", names);
        g_strfreev(names);
        g_ptr_array_add(S.sessions, s);
        name = NULL;
        cmd = NULL;
    }
    g_free(name);
    g_free(exec);
    g_free(try);
    g_strfreev(cmd);
    g_key_file_unref(kf);
}

static void load_session_dir(const char *dir, gboolean x11)
{
    GDir *d = g_dir_open(dir, 0, NULL);
    if (!d)
        return;
    const char *file;
    while ((file = g_dir_read_name(d))) {
        if (!g_str_has_suffix(file, ".desktop"))
            continue;
        char *id = g_strndup(file, strlen(file) - strlen(".desktop"));
        if (!session_known(id, x11)) {  /* the first data dir wins */
            char *path = g_build_filename(dir, file, NULL);
            load_session(path, id, x11);
            g_free(path);
        }
        g_free(id);
    }
    g_dir_close(d);
}

static int session_cmp(gconstpointer a, gconstpointer b)
{
    const Session *x = *(Session **)a, *y = *(Session **)b;
    if (x->x11 != y->x11)
        return x->x11 - y->x11;  /* Wayland first */
    return g_utf8_collate(x->name, y->name);
}

static void load_sessions(void)
{
    S.sessions = g_ptr_array_new_with_free_func(session_free);
    const char *const *dirs = g_get_system_data_dirs();
    for (int x11 = 0; x11 <= 1; x11++)
        for (int i = 0; dirs[i]; i++) {
            char *dir = g_build_filename(dirs[i], x11 ? "xsessions" : "wayland-sessions", NULL);
            load_session_dir(dir, x11);
            g_free(dir);
        }
    g_ptr_array_sort(S.sessions, session_cmp);
}

static Session *selected_session(void)
{
    guint i = gtk_drop_down_get_selected(GTK_DROP_DOWN(S.session));
    return i < S.sessions->len ? g_ptr_array_index(S.sessions, i) : NULL;
}

/* ------------------------------------------------------------------ */
/* The panel's state                                                  */

/* The message line is always shown: an empty label keeps a line free, so
 * the panel does not jump when a message comes or goes. An icon's name, in
 * place of a tooltip, goes there too, over the message for as long as the
 * pointer or the focus is on the icon. */
static void render_message(void)
{
    gboolean error = !S.hint && S.msg_error;
    gtk_label_set_text(GTK_LABEL(S.message), S.hint ? S.hint : S.msg ? S.msg : "");
    if (error)
        gtk_widget_remove_css_class(S.message, "sg-info");
    else
        gtk_widget_add_css_class(S.message, "sg-info");
}

static void show_message(const char *text, gboolean error)
{
    g_free(S.msg);
    S.msg = g_strdup(text);
    S.msg_error = error;
    render_message();
}

static void show_hint(const char *hint)
{
    S.hint = hint;
    render_message();
}

static void set_busy(gboolean busy)
{
    S.busy = busy;
    gtk_widget_set_sensitive(S.card, !busy);
}

/* Back to a fresh start, with the focus in the password field */
static void reset(const char *error)
{
    G.created = G.answered = G.starting = FALSE;
    if (G.info)
        g_string_truncate(G.info, 0);
    set_busy(FALSE);
    show_message(error, TRUE);
    gtk_editable_set_text(GTK_EDITABLE(S.pass), "");
    gtk_widget_grab_focus(S.pass);
}

/* ------------------------------------------------------------------ */
/* JSON: written by hand, read as flat objects                        */

static void json_str(GString *out, const char *s)
{
    g_string_append_c(out, '"');
    for (; *s; s++) {
        unsigned char c = *s;
        if (c == '"' || c == '\\')
            g_string_append_printf(out, "\\%c", c);
        else if (c < 0x20)
            g_string_append_printf(out, "\\u%04x", c);
        else
            g_string_append_c(out, c);
    }
    g_string_append_c(out, '"');
}

static void json_member(GString *out, const char *key, const char *value)
{
    if (out->len > 1)
        g_string_append_c(out, ',');
    json_str(out, key);
    g_string_append_c(out, ':');
    json_str(out, value);
}

static void json_array(GString *out, const char *key, char **values)
{
    if (out->len > 1)
        g_string_append_c(out, ',');
    json_str(out, key);
    g_string_append(out, ":[");
    for (int i = 0; values[i]; i++) {
        if (i)
            g_string_append_c(out, ',');
        json_str(out, values[i]);
    }
    g_string_append_c(out, ']');
}

static const char *skip_ws(const char *p)
{
    while (*p == ' ' || *p == '\t' || *p == '\n' || *p == '\r')
        p++;
    return p;
}

static int hex4(const char *p)
{
    int v = 0;
    for (int i = 0; i < 4; i++) {
        int d = g_ascii_xdigit_value(p[i]);
        if (d < 0)
            return -1;
        v = v * 16 + d;
    }
    return v;
}

/* A string at *pp (on its opening quote); NULL when malformed */
static char *json_parse_str(const char **pp)
{
    const char *p = *pp + 1;
    GString *s = g_string_new(NULL);
    while (*p && *p != '"') {
        if (*p != '\\') {
            g_string_append_c(s, *p++);
            continue;
        }
        p++;
        switch (*p) {
        case '"': case '\\': case '/': g_string_append_c(s, *p); break;
        case 'b': g_string_append_c(s, '\b'); break;
        case 'f': g_string_append_c(s, '\f'); break;
        case 'n': g_string_append_c(s, '\n'); break;
        case 'r': g_string_append_c(s, '\r'); break;
        case 't': g_string_append_c(s, '\t'); break;
        case 'u': {
            int c = hex4(p + 1);
            if (c < 0)
                goto bad;
            p += 4;
            if (c >= 0xd800 && c < 0xdc00 && p[1] == '\\' && p[2] == 'u') {
                int lo = hex4(p + 3);
                if (lo >= 0xdc00 && lo < 0xe000) {
                    c = 0x10000 + ((c - 0xd800) << 10) + (lo - 0xdc00);
                    p += 6;
                }
            }
            g_string_append_unichar(s, c);
            break;
        }
        default:
            goto bad;
        }
        p++;
    }
    if (*p != '"')
        goto bad;
    *pp = p + 1;
    return g_string_free(s, FALSE);
bad:
    g_string_free(s, TRUE);
    return NULL;
}

/* A flat object: string -> string; numbers and booleans as their text,
 * nulls left out. NULL when malformed or nested. */
static GHashTable *json_parse(const char *p)
{
    GHashTable *t = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, g_free);
    p = skip_ws(p);
    if (*p++ != '{')
        goto bad;
    p = skip_ws(p);
    if (*p == '}')
        return t;
    for (;;) {
        if (*p != '"')
            goto bad;
        char *key = json_parse_str(&p);
        if (!key)
            goto bad;
        p = skip_ws(p);
        if (*p++ != ':') {
            g_free(key);
            goto bad;
        }
        p = skip_ws(p);
        char *value = NULL;
        if (*p == '"') {
            value = json_parse_str(&p);
        } else if (strncmp(p, "null", 4) == 0) {
            p += 4;
            g_free(key);
            key = NULL;
        } else {
            const char *start = p;
            while (g_ascii_isalnum(*p) || *p == '-' || *p == '+' || *p == '.')
                p++;
            if (p > start)
                value = g_strndup(start, p - start);
        }
        if (key && !value) {
            g_free(key);
            goto bad;
        }
        if (key)
            g_hash_table_replace(t, key, value);
        p = skip_ws(p);
        if (*p == '}')
            return t;
        if (*p++ != ',')
            goto bad;
        p = skip_ws(p);
    }
bad:
    g_hash_table_unref(t);
    return NULL;
}

/* ------------------------------------------------------------------ */
/* greetd                                                             */

static void on_reply(GHashTable *r);

static void greetd_fail(const char *what, GError *err)
{
    g_warning("greetd: %s: %s", what, err ? err->message : "malformed reply");
    char *msg = g_strdup_printf("greetd: %s", err ? err->message : "malformed reply");
    G.cancelling = FALSE;
    reset(msg);
    g_free(msg);
    g_clear_error(&err);
}

static void on_body(GObject *src, GAsyncResult *res, gpointer data)
{
    (void)data;
    GError *err = NULL;
    gsize n = 0;
    if (!g_input_stream_read_all_finish(G_INPUT_STREAM(src), res, &n, &err) || n != G.len) {
        g_clear_pointer(&G.buf, g_free);
        greetd_fail("read", err);
        return;
    }
    G.buf[G.len] = '\0';
    GHashTable *r = json_parse(G.buf);
    g_clear_pointer(&G.buf, g_free);
    if (!r || !g_hash_table_lookup(r, "type")) {
        if (r)
            g_hash_table_unref(r);
        greetd_fail("read", NULL);
        return;
    }
    on_reply(r);
    g_hash_table_unref(r);
}

static void on_header(GObject *src, GAsyncResult *res, gpointer data)
{
    (void)data;
    GError *err = NULL;
    gsize n = 0;
    if (!g_input_stream_read_all_finish(G_INPUT_STREAM(src), res, &n, &err) || n != 4 ||
        G.len > MAX_REPLY) {
        greetd_fail("read", err);
        return;
    }
    G.buf = g_malloc(G.len + 1);
    g_input_stream_read_all_async(G.in, G.buf, G.len, G_PRIORITY_DEFAULT, NULL, on_body, NULL);
}

/* Send one request; its reply comes to on_reply */
static void greetd_send(GString *json)
{
    g_string_append_c(json, '}');
    GError *err = NULL;
    guint32 len = json->len;
    if (!G.conn) {
        GSocketClient *client = g_socket_client_new();
        GSocketAddress *addr = g_unix_socket_address_new(g_getenv("GREETD_SOCK"));
        G.conn = g_socket_client_connect(client, G_SOCKET_CONNECTABLE(addr), NULL, &err);
        g_object_unref(addr);
        g_object_unref(client);
        if (!G.conn) {
            g_string_free(json, TRUE);
            greetd_fail("connect", err);
            return;
        }
        G.in = g_io_stream_get_input_stream(G_IO_STREAM(G.conn));
        G.out = g_io_stream_get_output_stream(G_IO_STREAM(G.conn));
    }
    gboolean ok = g_output_stream_write_all(G.out, &len, 4, NULL, NULL, &err) &&
                  g_output_stream_write_all(G.out, json->str, len, NULL, NULL, &err);
    g_string_free(json, TRUE);
    if (!ok) {
        g_clear_object(&G.conn);
        greetd_fail("write", err);
        return;
    }
    g_input_stream_read_all_async(G.in, &G.len, 4, G_PRIORITY_DEFAULT, NULL, on_header, NULL);
}

static GString *request(const char *type)
{
    GString *json = g_string_new("{");
    json_member(json, "type", type);
    return json;
}

static void answer(const char *response)
{
    GString *json = request("post_auth_message_response");
    if (response)
        json_member(json, "response", response);
    greetd_send(json);
}

static void cancel(void)
{
    G.cancelling = TRUE;
    greetd_send(request("cancel_session"));
}

static void start_session(void)
{
    Session *s = selected_session();
    GPtrArray *cmd = g_ptr_array_new();
    if (s->x11)
        for (char **a = S.x11_prefix; *a; a++)
            g_ptr_array_add(cmd, *a);
    for (char **a = s->cmd; *a; a++)
        g_ptr_array_add(cmd, *a);
    g_ptr_array_add(cmd, NULL);

    GPtrArray *env = g_ptr_array_new_with_free_func(g_free);
    g_ptr_array_add(env, g_strconcat("XDG_SESSION_TYPE=", s->x11 ? "x11" : "wayland", NULL));
    g_ptr_array_add(env, g_strconcat("XDG_SESSION_DESKTOP=", s->id, NULL));
    if (s->desktops)
        g_ptr_array_add(env, g_strconcat("XDG_CURRENT_DESKTOP=", s->desktops, NULL));
    g_ptr_array_add(env, NULL);

    save_state(gtk_editable_get_text(GTK_EDITABLE(S.user)), s->id);
    if (S.demo) {
        char *c = g_strjoinv(" ", (char **)cmd->pdata);
        char *e = g_strjoinv(" ", (char **)env->pdata);
        g_print("would start: %s %s\n", e, c);
        g_free(c);
        g_free(e);
        g_application_quit(G_APPLICATION(S.app));
    } else {
        GString *json = request("start_session");
        json_array(json, "cmd", (char **)cmd->pdata);
        json_array(json, "env", (char **)env->pdata);
        G.starting = TRUE;
        greetd_send(json);
    }
    g_ptr_array_free(cmd, TRUE);
    g_ptr_array_free(env, TRUE);
}

static void on_reply(GHashTable *r)
{
    const char *type = g_hash_table_lookup(r, "type");

    if (G.cancelling) {  /* the answer to cancel_session: nothing to do */
        G.cancelling = FALSE;
        return;
    }

    if (strcmp(type, "success") == 0) {
        if (G.starting)  /* greetd starts the session once we are gone */
            g_application_quit(G_APPLICATION(S.app));
        else
            start_session();
        return;
    }

    if (strcmp(type, "error") == 0) {
        const char *kind = g_hash_table_lookup(r, "error_type");
        const char *desc = g_hash_table_lookup(r, "description");
        char *msg = kind && strcmp(kind, "auth_error") == 0 ? g_strdup("Login incorrect")
                  : g_strdup(desc ? desc : "Login failed");
        gboolean had_session = G.created;
        reset(msg);
        g_free(msg);
        if (had_session)
            cancel();
        return;
    }

    if (strcmp(type, "auth_message") == 0) {
        const char *kind = g_hash_table_lookup(r, "auth_message_type");
        const char *text = g_hash_table_lookup(r, "auth_message");
        if (!G.info)
            G.info = g_string_new(NULL);
        if (kind && (strcmp(kind, "info") == 0 || strcmp(kind, "error") == 0)) {
            if (text && *text) {
                if (G.info->len)
                    g_string_append_c(G.info, '\n');
                char *line = g_strchomp(g_strdup(text));
                g_string_append(G.info, line);
                g_free(line);
            }
            show_message(G.info->str, strcmp(kind, "error") == 0);
            answer(NULL);
            return;
        }
        /* secret or visible: the first one is the password */
        if (!G.answered) {
            G.answered = TRUE;
            answer(gtk_editable_get_text(GTK_EDITABLE(S.pass)));
            return;
        }
        /* a further question (a code, a new password): ask it in the panel;
         * Log in answers it */
        GString *q = g_string_new(G.info->str);
        if (text && *text) {
            if (q->len)
                g_string_append_c(q, '\n');
            g_string_append(q, text);
        }
        set_busy(FALSE);
        show_message(q->str, FALSE);
        g_string_free(q, TRUE);
        g_string_truncate(G.info, 0);
        gtk_editable_set_text(GTK_EDITABLE(S.pass), "");
        gtk_widget_grab_focus(S.pass);
        return;
    }

    greetd_fail("read", NULL);
}

/* ------------------------------------------------------------------ */
/* Actions                                                            */

static void login(void)
{
    if (S.busy)
        return;
    const char *user = gtk_editable_get_text(GTK_EDITABLE(S.user));
    if (!*user) {
        gtk_widget_grab_focus(S.user);
        return;
    }
    if (!selected_session()) {
        show_message("No sessions installed", TRUE);
        return;
    }
    if (S.demo) {
        if (!*gtk_editable_get_text(GTK_EDITABLE(S.pass)))
            reset("Login incorrect");
        else
            start_session();
        return;
    }
    set_busy(TRUE);
    if (G.created) {  /* answering a further question */
        answer(gtk_editable_get_text(GTK_EDITABLE(S.pass)));
        return;
    }
    show_message(NULL, TRUE);
    G.created = TRUE;
    G.answered = FALSE;
    GString *json = request("create_session");
    json_member(json, "username", user);
    greetd_send(json);
}

static void on_logind_done(GObject *src, GAsyncResult *res, gpointer data)
{
    GError *err = NULL;
    GVariant *ret = g_dbus_connection_call_finish(G_DBUS_CONNECTION(src), res, &err);
    if (ret)
        g_variant_unref(ret);
    if (err) {
        g_warning("%s: %s", (char *)data, err->message);
        show_message(err->message, TRUE);
        g_error_free(err);
    }
    g_free(data);
    g_object_unref(src);
}

/* Ask logind to reboot or power off */
static void logind(const char *method)
{
    if (S.test) {
        g_print("would call logind %s\n", method);
        char *msg = g_strdup_printf("Test: would %s", strcmp(method, "Reboot") == 0 ? "reboot" : "shut down");
        show_message(msg, FALSE);
        g_free(msg);
        return;
    }
    GError *err = NULL;
    GDBusConnection *sys = g_bus_get_sync(G_BUS_TYPE_SYSTEM, NULL, &err);
    if (!sys) {
        show_message(err->message, TRUE);
        g_error_free(err);
        return;
    }
    g_dbus_connection_call(sys, "org.freedesktop.login1", "/org/freedesktop/login1",
                           "org.freedesktop.login1.Manager", method, g_variant_new("(b)", FALSE),
                           NULL, G_DBUS_CALL_FLAGS_NONE, -1, NULL,
                           on_logind_done, g_strdup(method));
}

static void on_button(GtkButton *b, gpointer which)
{
    (void)b;
    const char *what = which;
    if (strcmp(what, "login") == 0)
        login();
    else
        logind(what);
}

/* ------------------------------------------------------------------ */
/* Keys                                                               */

static gboolean inside(GtkWidget *focus, GtkWidget *w)
{
    return focus && (focus == w || gtk_widget_is_ancestor(focus, w));
}

/* Enter or Tab in the user name goes to the password; Tab in the password
 * to the session; Enter anywhere else logs in */
static gboolean on_key(GtkEventControllerKey *k, guint keyval, guint code,
                       GdkModifierType mods, gpointer data)
{
    (void)k; (void)code; (void)data;
    GtkWidget *focus = gtk_root_get_focus(GTK_ROOT(S.main));
    for (GtkWidget *p = focus; p; p = gtk_widget_get_parent(p))
        if (GTK_IS_POPOVER(p))
            return FALSE;  /* the session list is open: it picks */

    switch (keyval) {
    case GDK_KEY_Return:
    case GDK_KEY_KP_Enter:
    case GDK_KEY_ISO_Enter:
        if (inside(focus, S.user))
            gtk_widget_grab_focus(S.pass);
        else
            login();
        return TRUE;
    case GDK_KEY_Tab:
        if (mods & (GDK_SHIFT_MASK | GDK_CONTROL_MASK | GDK_ALT_MASK))
            return FALSE;
        if (inside(focus, S.user)) {
            gtk_widget_grab_focus(S.pass);
            return TRUE;
        }
        if (inside(focus, S.pass)) {
            gtk_widget_grab_focus(S.session);
            return TRUE;
        }
        return FALSE;
    case GDK_KEY_Escape:
        if (S.test) {
            g_application_quit(G_APPLICATION(S.app));
            return TRUE;
        }
        return FALSE;
    }
    return FALSE;
}

/* ------------------------------------------------------------------ */
/* The surfaces                                                       */

/* The colours and fonts are the Stack theme's (var(--st-...), see
 * stack-theme-client.h): the greeter's own, or the remembered user's */
static const char *css =
    "window.sg-surface { background: var(--st-surface); }"
    /* a window like stackterm's and stackfolder's: a title bar on the frame,
     * the fields in a black inset with a 10px border, the buttons on a taller
     * strip of frame below it */
    ".sg-card { background: var(--st-frame); padding: 0 10px 6px; border-radius: 8px;"
    "  font-family: var(--st-font-ui); font-size: var(--st-size-normal); color: var(--st-text);"
    "  box-shadow: 0 4px 16px var(--st-shadow); }"
    ".sg-titlebar { min-height: 29px; padding: 0 2px; }"
    ".sg-title { font-size: var(--st-size-label); font-weight: bold; color: var(--st-text); }"
    /* room around the fields: as wide as stackterm's tab bar (44px) at the
     * sides, as high as its title bar (29px) above them, and more below for
     * the message line. Sunk into the frame: the base colour, with an inner
     * shadow opaque at the edge and fading over 5px: a grey a little lighter
     * than the frame along the bottom and right edges, the frame colour
     * along the top and left. */
    ".sg-inset { border-radius: 8px; padding: 29px 44px; background: var(--st-base);"
    "  box-shadow: inset -3px 0 4px -1px var(--st-frame-hover), inset 0 -3px 4px -1px var(--st-frame-hover),"
    "  inset 0 0 5px 2px var(--st-frame); }"
    ".sg-buttons { padding: 8px 0 4px; }"
    ".sg-card entry, .sg-card passwordentry { color: var(--st-text-strong); background: var(--st-field);"
    "  padding: 4px 8px; border-radius: 5px; min-height: 22px; box-shadow: none;"
    "  border: none; outline: none; caret-color: var(--st-text-strong); }"
    ".sg-card entry:focus-within, .sg-card passwordentry:focus-within"
    "  { box-shadow: inset 0 0 0 1px var(--st-accent); }"
    ".sg-card text placeholder { color: var(--st-text-faint); }"
    ".sg-card text selection { background: var(--st-selection); color: var(--st-text-strong); }"
    ".sg-card dropdown > button { color: var(--st-text); background: var(--st-field); padding: 4px 8px;"
    "  border-radius: 5px; min-height: 22px; box-shadow: none; border: none; outline: none; }"
    ".sg-card dropdown > button:hover { background: var(--st-field-hover); }"
    ".sg-card dropdown:focus-within > button { box-shadow: inset 0 0 0 1px var(--st-accent); }"
    ".sg-card button.sg-action { padding: 4px 12px; min-height: 0; border-radius: 5px;"
    "  color: var(--st-text); background: var(--st-button); box-shadow: none; border: none; outline: none; }"
    ".sg-card button.sg-action:hover { background: var(--st-button-hover); }"
    /* the icons on the frame, like the window buttons of stackterm */
    ".sg-card button.sg-icon { padding: 4px 6px; min-height: 0; min-width: 0; border-radius: 5px;"
    "  color: var(--st-text); background: none; box-shadow: none; border: none; outline: none; }"
    ".sg-card button.sg-icon:hover { background: var(--st-frame-hover); }"
    ".sg-card button.sg-icon:focus-visible { box-shadow: inset 0 0 0 1px var(--st-focus-ring); }"
    ".sg-card button.sg-reboot { color: var(--st-text-muted); }"
    ".sg-card button.sg-reboot:hover { color: var(--st-text); }"
    ".sg-card button.sg-off { color: var(--st-danger-text); }"
    /* no theme key for it yet: a lighter shut down red */
    ".sg-card button.sg-off:hover { color: #ff7b63; }"
    ".sg-card button.sg-login { background: var(--st-accent); color: var(--st-accent-text); }"
    ".sg-card button.sg-login:hover { background: var(--st-accent-hover); }"
    ".sg-card button.sg-action:focus-visible { box-shadow: inset 0 0 0 1px var(--st-focus-ring); }"
    ".sg-card:disabled { color: var(--st-text-dim); }"
    ".sg-clock { font-feature-settings: \"tnum\"; }"
    ".sg-message { color: var(--st-danger-text); font-size: var(--st-size-label); padding: 0 2px; }"
    ".sg-message.sg-info { color: var(--st-text-body); }"
    /* the session list: our frame colour */
    "popover > contents { background: var(--st-frame); color: var(--st-text); border-radius: 8px;"
    "  padding: 6px; box-shadow: 0 2px 8px var(--st-shadow); }"
    "popover listview, popover list { background: transparent; }"
    "popover row { border-radius: 5px; padding: 4px 10px; min-height: 0; }"
    "popover row:hover, popover row:selected { background: var(--st-accent); color: var(--st-accent-text); }";

static void on_icon_enter(GtkEventController *c, gpointer name)
{
    (void)c;
    show_hint(name);
}

/* The pointer left: keep the name while the icon has the focus */
static void on_icon_unhover(GtkEventController *c, gpointer name)
{
    GtkWidget *b = gtk_event_controller_get_widget(c);
    if (S.hint == name && !gtk_widget_has_focus(b))
        show_hint(NULL);
}

/* The focus left: keep the name while the pointer is on the icon */
static void on_icon_unfocus(GtkEventController *c, gpointer name)
{
    GtkWidget *b = gtk_event_controller_get_widget(c);
    if (S.hint == name && !(gtk_widget_get_state_flags(b) & GTK_STATE_FLAG_PRELIGHT))
        show_hint(NULL);
}

/* Reboot and Shut down: an icon on the frame; its name shows in the
 * message line (tooltips land in the wrong place at fractional scales) */
static GtkWidget *icon_button(const char *icon, const char *name, const char *which)
{
    GtkWidget *b = gtk_button_new_from_icon_name(icon);
    gtk_widget_add_css_class(b, "sg-icon");
    gtk_accessible_update_property(GTK_ACCESSIBLE(b), GTK_ACCESSIBLE_PROPERTY_LABEL, name, -1);
    g_signal_connect(b, "clicked", G_CALLBACK(on_button), (gpointer)which);
    GtkEventController *motion = gtk_event_controller_motion_new();
    g_signal_connect(motion, "enter", G_CALLBACK(on_icon_enter), (gpointer)name);
    g_signal_connect(motion, "leave", G_CALLBACK(on_icon_unhover), (gpointer)name);
    gtk_widget_add_controller(b, motion);
    GtkEventController *focus = gtk_event_controller_focus_new();
    g_signal_connect(focus, "enter", G_CALLBACK(on_icon_enter), (gpointer)name);
    g_signal_connect(focus, "leave", G_CALLBACK(on_icon_unfocus), (gpointer)name);
    gtk_widget_add_controller(b, focus);
    return b;
}

static GtkWidget *button(const char *label, const char *which)
{
    GtkWidget *b = gtk_button_new_with_label(label);
    gtk_widget_add_css_class(b, "sg-action");
    g_signal_connect(b, "clicked", G_CALLBACK(on_button), (gpointer)which);
    return b;
}

/* The clock: HH:MM, set again at the start of every minute */
static gboolean clock_tick(gpointer data)
{
    (void)data;
    GDateTime *now = g_date_time_new_now_local();
    char *text = g_date_time_format(now, "%H:%M");
    gtk_label_set_text(GTK_LABEL(S.clock), text);
    g_free(text);
    int ms = 60000 - (g_date_time_get_second(now) * 1000 +
                      g_date_time_get_microsecond(now) / 1000);
    g_date_time_unref(now);
    g_timeout_add(ms + 50, clock_tick, NULL);
    return G_SOURCE_REMOVE;
}

static GtkWidget *build_panel(void)
{
    GtkWidget *title = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    gtk_widget_add_css_class(title, "sg-titlebar");
    GtkWidget *welcome = gtk_label_new("Welcome");
    gtk_widget_add_css_class(welcome, "sg-title");
    gtk_label_set_xalign(GTK_LABEL(welcome), 0);
    gtk_widget_set_hexpand(welcome, TRUE);
    S.clock = gtk_label_new(NULL);
    gtk_widget_add_css_class(S.clock, "sg-title");
    gtk_widget_add_css_class(S.clock, "sg-clock");
    gtk_box_append(GTK_BOX(title), welcome);
    gtk_box_append(GTK_BOX(title), S.clock);
    clock_tick(NULL);

    S.user = gtk_entry_new();
    gtk_entry_set_placeholder_text(GTK_ENTRY(S.user), "User name");
    gtk_entry_set_input_hints(GTK_ENTRY(S.user), GTK_INPUT_HINT_NO_SPELLCHECK);

    S.pass = gtk_password_entry_new();
    g_object_set(S.pass, "placeholder-text", "Password", NULL);

    GtkStringList *names = gtk_string_list_new(NULL);
    for (guint i = 0; i < S.sessions->len; i++) {
        Session *s = g_ptr_array_index(S.sessions, i);
        gtk_string_list_append(names, s->name);
    }
    S.session = gtk_drop_down_new(G_LIST_MODEL(names), NULL);

    S.message = gtk_label_new(NULL);
    gtk_widget_add_css_class(S.message, "sg-message");
    gtk_label_set_xalign(GTK_LABEL(S.message), 0);
    gtk_label_set_wrap(GTK_LABEL(S.message), TRUE);
    gtk_label_set_max_width_chars(GTK_LABEL(S.message), 1);  /* wrap at the panel's width */

    GtkWidget *buttons = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
    gtk_widget_add_css_class(buttons, "sg-buttons");
    GtkWidget *off = icon_button("system-shutdown-symbolic", "Shut down", "PowerOff");
    gtk_widget_add_css_class(off, "sg-off");
    gtk_box_append(GTK_BOX(buttons), off);
    GtkWidget *reboot = icon_button("system-reboot-symbolic", "Reboot", "Reboot");
    gtk_widget_add_css_class(reboot, "sg-reboot");
    gtk_box_append(GTK_BOX(buttons), reboot);
    GtkWidget *gap = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
    gtk_widget_set_hexpand(gap, TRUE);
    gtk_box_append(GTK_BOX(buttons), gap);
    S.login = button("Log in", "login");
    gtk_widget_add_css_class(S.login, "sg-login");
    gtk_box_append(GTK_BOX(buttons), S.login);

    GtkWidget *inset = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6);
    gtk_widget_add_css_class(inset, "sg-inset");
    gtk_box_append(GTK_BOX(inset), S.user);
    gtk_box_append(GTK_BOX(inset), S.pass);
    gtk_box_append(GTK_BOX(inset), S.session);
    gtk_box_append(GTK_BOX(inset), S.message);

    S.card = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    gtk_widget_add_css_class(S.card, "sg-card");
    gtk_widget_set_size_request(S.user, FIELD_WIDTH, -1);
    gtk_widget_set_halign(S.card, GTK_ALIGN_CENTER);
    gtk_widget_set_valign(S.card, GTK_ALIGN_CENTER);
    gtk_box_append(GTK_BOX(S.card), title);
    gtk_box_append(GTK_BOX(S.card), inset);
    gtk_box_append(GTK_BOX(S.card), buttons);

    /* the last login: its user and session; else the configured session */
    char *last_user = NULL, *last_session = NULL;
    load_state(&last_user, &last_session);
    const char *want = last_session ? last_session : S.default_session;
    for (guint i = 0; want && i < S.sessions->len; i++)
        if (strcmp(((Session *)g_ptr_array_index(S.sessions, i))->id, want) == 0) {
            gtk_drop_down_set_selected(GTK_DROP_DOWN(S.session), i);
            break;
        }
    if (last_user)
        gtk_editable_set_text(GTK_EDITABLE(S.user), last_user);
    g_free(last_user);
    g_free(last_session);
    if (S.sessions->len == 0)
        show_message("No sessions installed", TRUE);
    return S.card;
}

/* A user theme's background: the colour, and over it the picture (if any)
 * placed by the theme's mode, as swaybg does on the desktop */
enum { BG_FILL, BG_FIT, BG_CENTER, BG_TILE, BG_STRETCH, BG_SOLID };

typedef GtkWidget SgBackdrop;
typedef GtkWidgetClass SgBackdropClass;
static GType sg_backdrop_get_type(void);
G_DEFINE_TYPE(SgBackdrop, sg_backdrop, GTK_TYPE_WIDGET)

static void sg_backdrop_snapshot(GtkWidget *w, GtkSnapshot *snap)
{
    float width = gtk_widget_get_width(w), height = gtk_widget_get_height(w);
    graphene_rect_t all = GRAPHENE_RECT_INIT(0, 0, width, height);
    gtk_snapshot_append_color(snap, &S.bg_color, &all);
    if (!S.texture || S.bg_mode == BG_SOLID)
        return;

    float iw = gdk_texture_get_width(S.texture), ih = gdk_texture_get_height(S.texture);
    /* center and tile: one image pixel per screen pixel */
    double scale = 1;
    GtkNative *native = gtk_widget_get_native(w);
    GdkSurface *surface = native ? gtk_native_get_surface(native) : NULL;
    if (surface)
        scale = gdk_surface_get_scale(surface);
    float f, pw, ph;
    switch (S.bg_mode) {
    case BG_TILE: {
        graphene_rect_t tile = GRAPHENE_RECT_INIT(0, 0, iw / scale, ih / scale);
        gtk_snapshot_push_repeat(snap, &all, &tile);
        gtk_snapshot_append_texture(snap, S.texture, &tile);
        gtk_snapshot_pop(snap);
        return;
    }
    case BG_STRETCH:
        pw = width, ph = height;
        break;
    case BG_CENTER:
        pw = iw / scale, ph = ih / scale;
        break;
    case BG_FIT:
        f = MIN(width / iw, height / ih);
        pw = iw * f, ph = ih * f;
        break;
    default:  /* fill */
        f = MAX(width / iw, height / ih);
        pw = iw * f, ph = ih * f;
        break;
    }
    gtk_snapshot_push_clip(snap, &all);
    gtk_snapshot_append_texture(snap, S.texture,
        &GRAPHENE_RECT_INIT((width - pw) / 2, (height - ph) / 2, pw, ph));
    gtk_snapshot_pop(snap);
}

static void sg_backdrop_class_init(SgBackdropClass *c)
{
    c->snapshot = sg_backdrop_snapshot;
}

static void sg_backdrop_init(SgBackdrop *w)
{
    gtk_widget_set_hexpand(w, TRUE);
    gtk_widget_set_vexpand(w, TRUE);
}

static GtkWidget *wallpaper(void)
{
    if (S.themed)
        return g_object_new(sg_backdrop_get_type(), NULL);
    if (!S.texture)
        return gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
    GtkWidget *pic = gtk_picture_new_for_paintable(GDK_PAINTABLE(S.texture));
    gtk_picture_set_content_fit(GTK_PICTURE(pic), GTK_CONTENT_FIT_COVER);
    gtk_picture_set_can_shrink(GTK_PICTURE(pic), TRUE);
    return pic;
}

/* The background: the remembered user's theme's when it is shown, else
 * the wallpaper of stackgreeter.conf */
static void load_background(gboolean user_theme)
{
    GError *err = NULL;
    g_clear_object(&S.texture);
    S.themed = user_theme;
    if (user_theme) {
        StackThemeClientColor c = stack_theme_client_bg_color();
        S.bg_color = (GdkRGBA){ c.r, c.g, c.b, c.a };
        S.bg_mode = stack_theme_client_bg_mode();
        const char *image = stack_theme_client_bg_image();  /* checked by the library */
        if (image && S.bg_mode != BG_SOLID &&
            !(S.texture = gdk_texture_new_from_filename(image, &err))) {
            g_warning("background: %s", err->message);  /* the colour alone, then */
            g_clear_error(&err);
        }
    } else if (*S.wallpaper && !(S.texture = gdk_texture_new_from_filename(S.wallpaper, &err))) {
        g_warning("wallpaper: %s", err->message);
        g_clear_error(&err);
    }
}

static GtkWindow *surface_new(GdkMonitor *monitor, GtkWidget *panel)
{
    GtkWindow *w = GTK_WINDOW(gtk_window_new());
    gtk_application_add_window(S.app, w);
    gtk_window_set_title(w, "StackGreeter");
    gtk_widget_add_css_class(GTK_WIDGET(w), "sg-surface");
    gtk_layer_init_for_window(w);
    gtk_layer_set_namespace(w, "stackgreeter");
    gtk_layer_set_layer(w, GTK_LAYER_SHELL_LAYER_OVERLAY);
    gtk_layer_set_monitor(w, monitor);
    gtk_layer_set_exclusive_zone(w, -1);
    gtk_layer_set_keyboard_mode(w, panel ? GTK_LAYER_SHELL_KEYBOARD_MODE_EXCLUSIVE
                                         : GTK_LAYER_SHELL_KEYBOARD_MODE_NONE);
    gtk_layer_set_anchor(w, GTK_LAYER_SHELL_EDGE_LEFT, TRUE);
    gtk_layer_set_anchor(w, GTK_LAYER_SHELL_EDGE_RIGHT, TRUE);
    gtk_layer_set_anchor(w, GTK_LAYER_SHELL_EDGE_TOP, TRUE);
    gtk_layer_set_anchor(w, GTK_LAYER_SHELL_EDGE_BOTTOM, TRUE);

    GtkWidget *overlay = gtk_overlay_new();
    gtk_overlay_set_child(GTK_OVERLAY(overlay), wallpaper());
    if (panel)
        gtk_overlay_add_overlay(GTK_OVERLAY(overlay), panel);
    gtk_window_set_child(w, overlay);
    gtk_window_present(w);
    return w;
}

/* The panel's surface on the first monitor, the wallpaper on the others */
static void place_surfaces(void)
{
    GListModel *monitors = gdk_display_get_monitors(gdk_display_get_default());
    guint n = g_list_model_get_n_items(monitors);
    GdkMonitor *first = n ? g_list_model_get_item(monitors, 0) : NULL;
    gtk_layer_set_monitor(S.main, first);
    g_clear_object(&first);

    while (S.others->len)
        gtk_window_destroy(g_ptr_array_steal_index(S.others, S.others->len - 1));
    for (guint i = 1; i < n; i++) {
        GdkMonitor *m = g_list_model_get_item(monitors, i);
        g_ptr_array_add(S.others, surface_new(m, NULL));
        g_object_unref(m);
    }
}

static void on_monitors_changed(GListModel *m, guint pos, guint removed, guint added, gpointer d)
{
    (void)m; (void)pos; (void)removed; (void)added; (void)d;
    place_surfaces();
}

static void on_activate(GtkApplication *app, gpointer data)
{
    (void)data;
    if (S.main) {
        gtk_window_present(S.main);
        return;
    }
    /* the same look whoever runs it: Adwaita's symbolic icons, and the
     * Stack theme's colours, which also set GTK's light or dark; without
     * the library, dark. Everything themed is in the CSS, which GTK keeps
     * current by itself: no callback. */
    g_object_set(gtk_settings_get_default(), "gtk-icon-theme-name", "Adwaita", NULL);
    if (!stack_theme_client_init(NULL, NULL))
        g_object_set(gtk_settings_get_default(), "gtk-application-prefer-dark-theme", TRUE, NULL);
    /* the remembered user's theme, if they let the login screen read it */
    char *last_user = NULL, *last_session = NULL;
    load_state(&last_user, &last_session);
    gboolean user_theme = last_user && stack_theme_client_use_user(last_user);
    g_free(last_user);
    g_free(last_session);
    load_background(user_theme);

    GtkCssProvider *provider = gtk_css_provider_new();
    gtk_css_provider_load_from_string(provider, css);
    gtk_style_context_add_provider_for_display(gdk_display_get_default(),
        GTK_STYLE_PROVIDER(provider), GTK_STYLE_PROVIDER_PRIORITY_APPLICATION);
    g_object_unref(provider);

    S.app = app;
    S.others = g_ptr_array_new();
    GListModel *monitors = gdk_display_get_monitors(gdk_display_get_default());
    GdkMonitor *first = g_list_model_get_n_items(monitors) ?
                        g_list_model_get_item(monitors, 0) : NULL;
    S.main = surface_new(first, build_panel());
    g_clear_object(&first);
    gtk_window_set_default_widget(S.main, S.login);
    place_surfaces();
    g_signal_connect(monitors, "items-changed", G_CALLBACK(on_monitors_changed), NULL);

    GtkEventController *keys = gtk_event_controller_key_new();
    gtk_event_controller_set_propagation_phase(keys, GTK_PHASE_CAPTURE);
    g_signal_connect(keys, "key-pressed", G_CALLBACK(on_key), NULL);
    gtk_widget_add_controller(GTK_WIDGET(S.main), keys);

    if (*gtk_editable_get_text(GTK_EDITABLE(S.user))) {
        gtk_widget_grab_focus(S.pass);
        gtk_editable_select_region(GTK_EDITABLE(S.user), -1, -1);
    } else
        gtk_widget_grab_focus(S.user);
}

int main(int argc, char **argv)
{
    gboolean demo = FALSE, test = FALSE, version = FALSE;
    char *config = NULL;
    GOptionEntry entries[] = {
        { "config", 'c', 0, G_OPTION_ARG_FILENAME, &config,
          "Configuration file (default " CONFIG_FILE ")", "FILE" },
        { "demo", 0, 0, G_OPTION_ARG_NONE, &demo,
          "Run without greetd: print the session instead of starting it", NULL },
        { "test", 0, 0, G_OPTION_ARG_NONE, &test,
          "Talk to greetd, but do not reboot or shut down; Escape quits", NULL },
        { "version", 0, 0, G_OPTION_ARG_NONE, &version, "Show the version", NULL },
        { NULL, 0, 0, 0, NULL, NULL, NULL }
    };
    GOptionContext *ctx = g_option_context_new("- login screen for greetd");
    g_option_context_add_main_entries(ctx, entries, NULL);
    GError *err = NULL;
    if (!g_option_context_parse(ctx, &argc, &argv, &err)) {
        g_printerr("stackgreeter: %s\n", err->message);
        return 2;
    }
    g_option_context_free(ctx);
    if (version) {
        g_print("stackgreeter " VERSION "\n");
        return 0;
    }

    S.config_path = config ? config : g_strdup(CONFIG_FILE);
    S.demo = demo || !g_getenv("GREETD_SOCK");
    S.test = test || S.demo;
    if (S.demo)
        g_message("no greetd: running as a demo (Escape quits)");
    load_config();
    load_sessions();

    GtkApplication *app = gtk_application_new(APP_ID, G_APPLICATION_NON_UNIQUE);
    g_signal_connect(app, "activate", G_CALLBACK(on_activate), NULL);
    int status = g_application_run(G_APPLICATION(app), 1, argv);
    g_object_unref(app);
    return status;
}
