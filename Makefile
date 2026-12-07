# flowerzzz — build, test, install
#
#   make            compile-check + run the test suite
#   make test       run the test suite
#   make install    install to PREFIX (default ~/.local)
#   make uninstall  remove installed files
#   make dist       build a release tarball in dist/
#   make clean      remove generated .c files and binaries

PREFIX     ?= $(HOME)/.local
BINDIR     ?= $(PREFIX)/bin
MANDIR     ?= $(PREFIX)/share/man/man1
DATADIR    ?= $(PREFIX)/share/flowerzzz
# the version lives in exactly one place: VERSION in flowerzzz.py
VERSION    := $(shell awk -F"'" '/^VERSION = /{print $$2}' flowerzzz.py)
PYTHON     ?= python3
PKG        := flowerzzz-$(VERSION)

.PHONY: all test install uninstall dist clean help

all: test

help:
	@sed -n '3,8p' Makefile | sed 's/^# \{0,1\}//'

test:
	@sh tests/run_tests.sh

# Install the compiler, its runtime, the wrapper and the man page.
# The wrapper resolves its own path through readlink -f, so it can be
# symlinked from BINDIR and will still find flowerzzz.py next door.
install:
	@echo "installing to $(PREFIX)"
	install -d $(DESTDIR)$(DATADIR)
	install -m 0644 flowerzzz.py          $(DESTDIR)$(DATADIR)/flowerzzz.py
	install -m 0644 runtime/fz_runtime.h  $(DESTDIR)$(DATADIR)/fz_runtime.h
	install -d $(DESTDIR)$(BINDIR)
	install -m 0755 fz                   $(DESTDIR)$(BINDIR)/fz
	install -d $(DESTDIR)$(MANDIR)
	install -m 0644 man/fz.1              $(DESTDIR)$(MANDIR)/fz.1
	install -m 0644 man/fzlib.7           $(DESTDIR)$(MANDIR)/fzlib.7
	install -d $(DESTDIR)$(DATADIR)/lib
	install -m 0644 lib/*.fz              $(DESTDIR)$(DATADIR)/lib/
	@echo "done. 'fz --version' should print $(VERSION)"
	@echo "libraries installed to $(DATADIR)/lib, found by 'use' automatically"

uninstall:
	rm -f $(DESTDIR)$(BINDIR)/fz
	rm -f $(DESTDIR)$(MANDIR)/fz.1
	rm -f $(DESTDIR)$(MANDIR)/fzlib.7
	rm -rf $(DESTDIR)$(DATADIR)
	-rmdir -p $(DESTDIR)$(BINDIR) 2>/dev/null || true
	@echo "removed from $(PREFIX)"

dist: clean
	@mkdir -p dist
	tar --exclude='./dist' --exclude='./.git' --exclude-vcs \
	    --transform 's,^\.,$(PKG),' -czf dist/$(PKG).tar.gz .
	@echo "dist/$(PKG).tar.gz"
	@ls -lh dist/$(PKG).tar.gz

clean:
	@rm -f tests/*.c examples/*.c man/*.gz
	@find tests examples -maxdepth 1 -type f ! -name '*.fz' ! -name '*.sh' -delete
	@rm -rf __pycache__ dist
	@echo "clean"
