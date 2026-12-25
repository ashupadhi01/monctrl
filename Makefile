CC ?= gcc
CFLAGS ?= -O2 -Wall -Wextra -std=c11
PREFIX ?= $(HOME)/.local
BINDIR ?= $(PREFIX)/bin

.PHONY: all clean install

all: monctrl

monctrl: src/monctrl.c
	$(CC) $(CFLAGS) -o $@ $<

install: monctrl
	install -Dm755 monctrl $(DESTDIR)$(BINDIR)/monctrl

clean:
	rm -f monctrl
