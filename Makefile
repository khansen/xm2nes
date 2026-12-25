VERSION = 7.0.0-alpha.1
INSTALL = install
PYTHON = python3
CFLAGS = -Wall -g
TOOLS = xm2nes xm2gb xm2gg xm2sms xm2gba
COMMON = cli.o xm.o convert.o pattern.o output.o

prefix = /usr/local
bindir = $(prefix)/bin
mandir = $(prefix)/share/man

all: $(TOOLS)

$(TOOLS): xm2%: main-%.o $(COMMON)
	$(CC) $(LDFLAGS) $(LFLAGS) $^ $(LDLIBS) -o $@

main-nes.o: player = NES
main-gb.o: player = GB
main-gg.o: player = GG
main-sms.o: player = SMS
main-gba.o: player = GBA

main-%.o: main.c convert.h instrmap.h xm.h Makefile
	$(CC) $(CPPFLAGS) $(CFLAGS) -DPLAYER=$(player) -c $< -o $@

cli.o: cli.c convert.h instrmap.h xm.h Makefile
	$(CC) $(CPPFLAGS) $(CFLAGS) -DVERSION='"$(VERSION)"' -c $< -o $@

xm.o: xm.h
convert.o pattern.o: pattern.h
convert.o pattern.o output.o: convert.h instrmap.h xm.h

install: all
	$(INSTALL) -d "$(DESTDIR)$(bindir)" "$(DESTDIR)$(mandir)/man1"
	@set -e; for tool in $(TOOLS); do \
		$(INSTALL) -m 0755 "$$tool" "$(DESTDIR)$(bindir)/$$tool"; \
		$(INSTALL) -m 0644 xm2nes.1 "$(DESTDIR)$(mandir)/man1/$$tool.1"; \
	done

uninstall:
	@set -e; for tool in $(TOOLS); do \
		rm -f "$(DESTDIR)$(bindir)/$$tool" "$(DESTDIR)$(mandir)/man1/$$tool.1"; \
	done

test: all
	$(PYTHON) tests/test_commands.py
	$(PYTHON) tests/test_xm2nes.py

clean:
	rm -f $(COMMON) $(TOOLS:xm2%=main-%.o) $(TOOLS)

.PHONY: all clean install uninstall test
