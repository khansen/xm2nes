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
		$(INSTALL) -m 0644 "$$tool.1" "$(DESTDIR)$(mandir)/man1/$$tool.1"; \
		gzip -f "$(DESTDIR)$(mandir)/man1/$$tool.1"; \
	done

uninstall:
	@set -e; for tool in $(TOOLS); do \
		rm -f "$(DESTDIR)$(bindir)/$$tool" "$(DESTDIR)$(mandir)/man1/$$tool.1.gz"; \
	done

doc: doc/converters.docbook
	@echo "Generating man + HTML docs..."
	@set -e; XSLDIR="$(docbookxsldir)"; \
	if [ -z "$$XSLDIR" ]; then \
	  if command -v brew >/dev/null 2>&1; then \
	    PFX="$$(brew --prefix docbook-xsl 2>/dev/null || :)"; \
	  else \
	    PFX=""; \
	  fi; \
	  for d in \
	    "$$PFX/docbook-xsl" \
	    "$$PFX/docbook-xsl-nons" \
	    "$$PFX/share/xsl/docbook-xsl" \
	    "$$PFX/share/xsl/docbook-xsl-nons" \
	    /usr/share/xml/docbook/stylesheet/docbook-xsl-nons \
	    /usr/share/xml/docbook/stylesheet/docbook-xsl \
	    /opt/local/share/xsl/docbook-xsl-nons \
	    /opt/local/share/xsl/docbook-xsl \
	    /usr/share/sgml/docbook/xsl-stylesheets \
	    /sw/share/xml/xsl/docbook-xsl ; do \
	    if [ -f "$$d/manpages/profile-docbook.xsl" ]; then \
	      XSLDIR="$$d"; \
	      break; \
	    fi; \
	  done; \
	fi; \
	if [ -z "$$XSLDIR" ]; then \
	  echo "Error: DocBook XSL stylesheets not found."; \
	  echo "Try: make docbookxsldir=\"$$PFX/docbook-xsl\" doc"; \
	  exit 1; \
	fi; \
	tmp=$$(mktemp -d doc/.man.XXXXXX); \
	trap 'rm -rf "$$tmp"' EXIT; \
	XSLDIR=$$(cd "$$XSLDIR" && pwd); \
	for tool in $(TOOLS); do \
	  (cd "$$tmp" && xsltproc --nonet --stringparam profile.condition "$$tool" \
	    "$$XSLDIR/manpages/profile-docbook.xsl" "$(CURDIR)/$<"); \
	  test -s "$$tmp/$$tool.1"; \
	done; \
	xsltproc --nonet --stringparam profile.condition html \
	  --stringparam html.stylesheet manual.css \
	  "$$XSLDIR/html/profile-docbook.xsl" $< > "$$tmp/index.html"; \
	mv "$$tmp"/*.1 .; \
	mv "$$tmp/index.html" doc/index.html; \
	echo "Documentation generated."

test: all
	XM_VERSION="$(VERSION)" $(PYTHON) tests/test_suite.py
	XM2NES="$(CURDIR)/xm2nes" $(PYTHON) tests/test_xm2nes.py
	@set -e; for tool in $(TOOLS); do \
		echo "Testing $$tool"; \
		export XM_TOOL="$(CURDIR)/$$tool"; \
		$(PYTHON) tests/test_commands.py; \
		if [ "$$tool" != xm2nes ]; then $(PYTHON) tests/test_volume.py; fi; \
	done
	XM_TOOL="$(CURDIR)/xm2gb" XM_ASM=wla-dx $(PYTHON) tests/test_commands.py
	XM_TOOL="$(CURDIR)/xm2gb" XM_ASM=wla-dx $(PYTHON) tests/test_volume.py

clean:
	rm -f $(COMMON) $(TOOLS:xm2%=main-%.o) $(TOOLS)

.PHONY: all clean install uninstall test doc
