# stackgreeter

A login screen for [greetd](https://sr.ht/~kennylevinsen/greetd/), a sibling
of [stacktask](https://github.com/davekok/stacktask),
[stackterm](https://github.com/davekok/stackterm) and
[stackfolder](https://github.com/davekok/stackfolder).

![StackGreeter: a small window with Welcome and the time, the user name, password and session in a black inset, and the shut down and reboot icons and Log in below it, over the Debian wallpaper](docs/screenshot.png)

One small window in the middle of the first monitor, over a wallpaper that
covers every monitor, built like stackterm's and stackfolder's: a frame in the
labwc theme colour (`#353535`) with a title bar holding "Welcome" and the time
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

## Build

    su -c 'apt install build-essential pkg-config libgtk-4-dev libgtk4-layer-shell-dev'
    make
    ./stackgreeter --demo   # try it: any password "logs in" by printing the
                            # session's command; Escape quits
    # --test: talks to greetd ($GREETD_SOCK) as usual, but the shut down
    # and reboot icons only say what they would do; Escape quits
    su -c 'make install'    # PREFIX=/usr/local, SYSCONFDIR=/etc

## Use it with greetd

greetd runs it inside labwc, with a labwc config of its own that starts
nothing else. In `/etc/greetd/config.toml`:

    [default_session]
    command = "labwc --config-dir /etc/stackgreeter/labwc --session /usr/bin/stackgreeter"
    user = "_greetd"

(`/usr/local/bin/stackgreeter` for an install from source; see
`greetd-config.toml` for the whole file.) Put monitor scaling in
`/etc/stackgreeter/labwc/autostart` and the keyboard layout, cursor theme or
GPU in `/etc/stackgreeter/labwc/environment`.

## Configuration

`/etc/stackgreeter/stackgreeter.conf` (or `--config FILE`):

    [greeter]
    wallpaper=/usr/share/images/desktop-base/default
    session=stack
    x11-prefix=startx /usr/bin/env

- `wallpaper`: the picture, scaled to cover each monitor; empty for dark grey.
- `session`: the session picked when nobody has logged in yet (desktop file
  name without `.desktop`).
- `x11-prefix`: what X11 sessions are started through.

## License

StackGreeter is free software: you can redistribute it and/or modify it under
the terms of the GNU General Public License as published by the Free Software
Foundation, either version 3 of the License, or (at your option) any later
version. See [LICENSE](LICENSE).
