# gtk4-layer-shell must come before libwayland-client on the link line
PKGS       = gtk4-layer-shell-0 gtk4 gio-unix-2.0
PREFIX     ?= /usr/local
SYSCONFDIR ?= /etc
VERSION    = 0.1.0

CFLAGS ?= -O2 -g
CFLAGS += -Wall -Wextra -DVERSION=\"$(VERSION)\" -DSYSCONFDIR=\"$(SYSCONFDIR)\" \
          $(shell pkg-config --cflags $(PKGS))
LDLIBS += $(shell pkg-config --libs $(PKGS))

stackgreeter: main.c Makefile
	$(CC) $(CPPFLAGS) $(CFLAGS) -o $@ $< $(LDFLAGS) $(LDLIBS)

install: stackgreeter
	install -Dm755 stackgreeter $(DESTDIR)$(PREFIX)/bin/stackgreeter
	install -Dm644 stackgreeter.conf $(DESTDIR)$(SYSCONFDIR)/stackgreeter/stackgreeter.conf
	for f in rc.xml menu.xml environment autostart; do \
	    install -Dm644 labwc/$$f $(DESTDIR)$(SYSCONFDIR)/stackgreeter/labwc/$$f; \
	done

uninstall:
	rm -f $(DESTDIR)$(PREFIX)/bin/stackgreeter
	rm -rf $(DESTDIR)$(SYSCONFDIR)/stackgreeter

clean:
	rm -f stackgreeter

.PHONY: install uninstall clean
