# stackgreeter

A login screen for [greetd](https://sr.ht/~kennylevinsen/greetd/), a sibling
of [stacktask](https://github.com/davekok/stacktask),
[stackterm](https://github.com/davekok/stackterm) and
[stackfolder](https://github.com/davekok/stackfolder).

![StackGreeter: a small window with Welcome and the time, the user name, password and session in a black inset, and the shut down and reboot icons and Log in below it, over the Debian wallpaper](docs/screenshot.png)

One small window in the middle of the first monitor, over a wallpaper that
covers every monitor, built like stackterm's and stackfolder's: a frame in the
labwc theme colour (`#353535`, or the Stack theme's, see below) with a title bar holding "Welcome" and the time
(24-hour, HH:MM), a black inset with the user name, the password, the session
and a line for messages, and below it, on the frame, a red shut down icon, a
grey reboot icon and Log in, the default button. Pointing at an icon (or
tabbing to it) shows its name in the message line.

| Key                         | Action                              |
|-----------------------------|-------------------------------------|
| Enter or Tab in user name   | To the password                     |
| Tab in password             | To the session                      |
| Enter (anywhere else)       | Log in                              |
| Space on the session        | Open the list; Enter picks          |

The last user and session are remembered (in greetd's home,
`/var/lib/greetd/.local/state/stackgreeter/state`); with a remembered user
the password field has the focus at start. Sessions come from
`/usr/share/wayland-sessions` and `/usr/share/xsessions`, Wayland first.
Reboot and Shut down go to logind.

When PAM asks more than the password (a one-time code, a new password), the
question shows in the panel; type the answer in the password field and log
in again.

## Themes

StackGreeter uses the Stack theme (`stack-theme`)
when `libstacktheme` is installed; it is not needed to build or run it.
Without it, the login screen looks as described above (Stack Dark) over the
wallpaper of `stackgreeter.conf`.

With it, the login screen can show the theme of the **remembered user** (the
last one to log in here): its colours and its background (picture, mode and
colour). Only that user's, and only when they allow it: in the theme dialog
(StackTask's session card, Theme...), switch on **Show my theme on the login
screen**. That lets greetd's user, `_greetd`, read `~/.stack/themes` and
`~/.stack/backgrounds` and nothing else in the home folder (ACLs; switching
it off removes them again). Their default theme is then read as untrusted:
pictures only from their `~/.stack/backgrounds` or from `/usr/share`, and
not larger than 32 MiB. If nobody is remembered, the switch is off, the
home folder doesn't support ACLs or the theme can't be read, the login
screen shows the greeter's own theme over the `stackgreeter.conf` wallpaper.

## Build

    su -c 'apt install build-essential pkg-config stack-ui-dev libgtk-4-dev libgtk4-layer-shell-dev'
    make
    ./stackgreeter --demo   # try it: any password "logs in" by printing the
                            # session's command; Escape quits
    # --test: talks to greetd ($GREETD_SOCK) as usual, but the shut down
    # and reboot icons only say what they would do; Escape quits
    su -c 'make install'    # PREFIX=/usr/local, SYSCONFDIR=/etc

## Use it with greetd

Installing StackGreeter does not change the login screen. To make it the
login screen:

    su -c 'stackgreeterctl enable'

and to go back to the one in `/etc/greetd/config.toml`:

    su -c 'stackgreeterctl disable'

Either shows from the next boot: greetd is not restarted, as that would end
the sessions it started.

`enable` writes a systemd drop-in,
`/etc/systemd/system/greetd.service.d/stackgreeter.conf`, that starts greetd
with StackGreeter's own config, `/etc/stackgreeter/greetd.toml`; greetd's
`/etc/greetd/config.toml` is never changed. greetd runs StackGreeter inside
labwc, with the labwc config in `/etc/greetd/labwc`: `enable` adds the files
missing there (`rc.xml` and `menu.xml` keep labwc's key bindings and menus
out; `environment` and `autostart` hold commented examples) and leaves the
ones already there alone. Put monitor scaling in
`/etc/greetd/labwc/autostart` and the keyboard layout, cursor theme or GPU in
`/etc/greetd/labwc/environment`.

Removing the package also removes the drop-in.

## Configuration

`/etc/stackgreeter/stackgreeter.conf` (or `--config FILE`):

    [greeter]
    wallpaper=/usr/share/images/desktop-base/default
    session=stack
    x11-prefix=startx /usr/bin/env

- `wallpaper`: the picture, scaled to cover each monitor; empty for dark grey.
  Not used while the remembered user's theme is shown (see Themes).
- `session`: the session picked when nobody has logged in yet (desktop file
  name without `.desktop`).
- `x11-prefix`: what X11 sessions are started through.

## License

StackGreeter is free software: you can redistribute it and/or modify it under
the terms of the GNU General Public License as published by the Free Software
Foundation, either version 3 of the License, or (at your option) any later
version. See [LICENSE](LICENSE).
