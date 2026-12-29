# gtk4-layer-shell must come before libwayland-client on the link line
PKGS       = gtk4-layer-shell-0 gtk4 gio-unix-2.0
PREFIX     ?= /usr/local
SYSCONFDIR ?= /etc
DATADIR    ?= $(PREFIX)/share
VERSION    = 0.1.2

CFLAGS ?= -O2 -g
CFLAGS += -Wall -Wextra -DVERSION=\"$(VERSION)\" -DSYSCONFDIR=\"$(SYSCONFDIR)\" \
          $(shell pkg-config --cflags $(PKGS))
LDLIBS += $(shell pkg-config --libs $(PKGS))

all: stackgreeter stackgreeterctl.sh greetd.toml

# libstacktheme is optional: stack-theme-client.h dlopen()s it at run time
stackgreeter: main.c stack-theme-client.h stack-theme-defaults.h Makefile
	$(CC) $(CPPFLAGS) $(CFLAGS) -o $@ $< $(LDFLAGS) $(LDLIBS)

SUBST = sed -e 's|@BINDIR@|$(PREFIX)/bin|' -e 's|@DATADIR@|$(DATADIR)|' -e 's|@SYSCONFDIR@|$(SYSCONFDIR)|'

stackgreeterctl.sh: stackgreeterctl Makefile
	$(SUBST) stackgreeterctl > $@

greetd.toml: greetd.toml.in Makefile
	$(SUBST) greetd.toml.in > $@

# The labwc config for the login screen goes to /usr/share: stackgreeterctl
# enable copies it to /etc/greetd/labwc, next to greetd's own config.
install: all
	install -Dm755 stackgreeter $(DESTDIR)$(PREFIX)/bin/stackgreeter
	install -Dm755 stackgreeterctl.sh $(DESTDIR)$(PREFIX)/bin/stackgreeterctl
	install -Dm644 stackgreeter.conf $(DESTDIR)$(SYSCONFDIR)/stackgreeter/stackgreeter.conf
	install -Dm644 greetd.toml $(DESTDIR)$(SYSCONFDIR)/stackgreeter/greetd.toml
	for f in rc.xml menu.xml environment autostart; do \
	    install -Dm644 labwc/$$f $(DESTDIR)$(DATADIR)/stackgreeter/labwc/$$f; \
	done

uninstall:
	rm -f $(DESTDIR)$(PREFIX)/bin/stackgreeter $(DESTDIR)$(PREFIX)/bin/stackgreeterctl
	rm -rf $(DESTDIR)$(SYSCONFDIR)/stackgreeter $(DESTDIR)$(DATADIR)/stackgreeter

clean:
	rm -f stackgreeter stackgreeterctl.sh greetd.toml

.PHONY: all install uninstall clean
