CC ?= gcc
CFLAGS ?= -O2 -Wall -Wextra -Werror -std=c11
PREFIX ?= /usr/local

.PHONY: all clean test install uninstall

all: lw-keytickd lw-bridge

lw-keytickd: src/lw-keytickd.c
	$(CC) $(CFLAGS) $< -o $@

lw-bridge: src/lw-bridge.c
	$(CC) $(CFLAGS) $< -o $@ -ldl

test: all
	./lw-bridge --check-x11
	./tests/test_daemon.sh

install: all
	install -Dm755 lw-keytickd $(DESTDIR)$(PREFIX)/bin/lw-keytickd
	install -Dm755 lw-bridge $(DESTDIR)$(PREFIX)/bin/lw-bridge
	install -Dm755 scripts/lw-steam-wrap $(DESTDIR)$(PREFIX)/bin/lw-steam-wrap

uninstall:
	rm -f $(DESTDIR)$(PREFIX)/bin/lw-keytickd
	rm -f $(DESTDIR)$(PREFIX)/bin/lw-bridge
	rm -f $(DESTDIR)$(PREFIX)/bin/lw-steam-wrap

clean:
	rm -f lw-keytickd lw-bridge
