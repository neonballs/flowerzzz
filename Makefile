# flowerzzz — build, test, install
#
#   make            compile-check + run the test suite
#   make test       run the test suite
#   make ide        open fzide in the current directory
#   make install    install to PREFIX (default ~/.local)
#   make uninstall  remove installed files
#   make dist       build a release tarball in dist/
#   make clean      remove generated .c files and binaries

PREFIX     ?= $(HOME)/.local
BINDIR     ?= $(PREFIX)/bin
MANDIR     ?= $(PREFIX)/share/man/man1
DATADIR    ?= $(PREFIX)/share/flowerzzz
MANDIR7    ?= $(PREFIX)/share/man/man7
# the version lives in exactly one place: VERSION in flowerzzz.py
VERSION    := $(shell awk -F"'" '/^VERSION = /{print $$2}' flowerzzz.py)
PYTHON     ?= python3
PKG        := flowerzzz-$(VERSION)

.PHONY: all test ide install uninstall dist slimdist slim clean help fmt playground

all: test

help:
	@sed -n '3,9p' Makefile | sed 's/^# \{0,1\}//'

test:
	@sh tests/run_tests.sh
	@$(PYTHON) editor/fzide --selfcheck

# the bundled editor; opens the current directory
ide:
	@$(PYTHON) editor/fzide $(wildcard *.fz)

# Install the compiler, its runtime, the wrapper and the man page.
# The wrapper resolves its own path through readlink -f, so it can be
# symlinked from BINDIR and will still find flowerzzz.py next door.
fmt:
	@python3 fzfmt.py examples lib tests
	@echo "formatted examples lib tests"

# build the single-file browser playground (Pyodide) for the current VERSION
playground:
	@$(PYTHON) tools/mkplayground.py

install:
	@echo "installing to $(PREFIX)"
	install -d $(DESTDIR)$(DATADIR)
	install -m 0644 flowerzzz.py          $(DESTDIR)$(DATADIR)/flowerzzz.py
	install -m 0644 runtime/fz_runtime.h  $(DESTDIR)$(DATADIR)/fz_runtime.h
	install -m 0644 fzsearch.py           $(DESTDIR)$(DATADIR)/fzsearch.py
	install -m 0644 fzfmt.py              $(DESTDIR)$(DATADIR)/fzfmt.py
	install -m 0644 fzrepl.py             $(DESTDIR)$(DATADIR)/fzrepl.py
	install -m 0644 fzbuild.py            $(DESTDIR)$(DATADIR)/fzbuild.py
	install -m 0644 fzpkg.py              $(DESTDIR)$(DATADIR)/fzpkg.py
	$(PYTHON) tools/mkindex.py            $(DESTDIR)$(DATADIR)/index.json
	install -d $(DESTDIR)$(BINDIR)
	install -m 0755 fz                   $(DESTDIR)$(BINDIR)/fz
	install -d $(DESTDIR)$(MANDIR)
	install -m 0644 man/fz.1              $(DESTDIR)$(MANDIR)/fz.1
	install -d $(DESTDIR)$(MANDIR7)
	install -m 0644 man/fzlib.7           $(DESTDIR)$(MANDIR7)/fzlib.7
	gzip -f $(DESTDIR)$(MANDIR)/fz.1 $(DESTDIR)$(MANDIR7)/fzlib.7
	install -d $(DESTDIR)$(DATADIR)/lib
	install -m 0644 lib/*.fz              $(DESTDIR)$(DATADIR)/lib/
	install -d $(DESTDIR)$(DATADIR)/examples
	install -m 0644 examples/editor.fz    $(DESTDIR)$(DATADIR)/examples/editor.fz
	@if [ -f editor/fzide ]; then install -m 0755 editor/fzide $(DESTDIR)$(BINDIR)/fzide; fi
	@echo "done. 'fz --version' should print $(VERSION)  [$(shell git rev-parse --short HEAD 2>/dev/null || echo no-git)]"
	@cmp -s flowerzzz.py $(DESTDIR)$(DATADIR)/flowerzzz.py || { echo "install: flowerzzz.py is stale in $(DATADIR)"; exit 1; }
	@cmp -s runtime/fz_runtime.h $(DESTDIR)$(DATADIR)/fz_runtime.h || { echo "install: fz_runtime.h is stale in $(DATADIR)"; exit 1; }
	@echo "verified $(DATADIR): flowerzzz.py and fz_runtime.h match this checkout"
	@echo "libraries installed to $(DATADIR)/lib, found by 'use' automatically"
	@echo "'fz gfxview' opens the 3D box editor"
	@if [ -f editor/fzide ]; then echo "'fzide' installed to $(BINDIR) - a modal editor for .fz files"; fi
	@echo "'fz search' indexes $(shell $(PYTHON) -c "import json;print(len(json.load(open('index.json'))['entries']))" 2>/dev/null || echo many) builtins and library procedures"

uninstall:
	rm -f $(DESTDIR)$(BINDIR)/fz
	rm -f $(DESTDIR)$(BINDIR)/fzide
	rm -f $(DESTDIR)$(MANDIR)/fz.1
	rm -f $(DESTDIR)$(MANDIR7)/fzlib.7
	rm -f $(DESTDIR)$(MANDIR)/fzlib.7
	rm -rf $(DESTDIR)$(DATADIR)
	-rmdir -p $(DESTDIR)$(BINDIR) 2>/dev/null || true
	@echo "removed from $(PREFIX)"

slim:
	@# single self-contained executable: compiler + formatter + search, no
	@# python needed on the target machine. See README-slim.md.
	@command -v pyinstaller >/dev/null || { echo "slim: needs pyinstaller (pip install pyinstaller)"; exit 1; }
	@mkdir -p dist
	pyinstaller --onefile --noconfirm --clean --name fz-slim \
	    --add-data "$(CURDIR)/runtime/fz_runtime.h:runtime" \
	    --add-data "$(CURDIR)/lib:lib" --add-data "$(CURDIR)/index.json:." --add-data "$(CURDIR)/man:man" \
	    --hidden-import fzfmt --hidden-import fzsearch \
	    --hidden-import fzrepl \
	    --distpath dist --workpath build/slim --specpath build/slim \
	    "$(CURDIR)/slim_main.py"
	@echo "dist/fz-slim"

# the slim release: one executable plus docs and examples, no python needed.
# separate from `dist` because `dist` starts with `clean`, which would delete
# dist/fz-slim out from under us.
slimdist: slim
	@rm -rf build/slimstage && mkdir -p build/slimstage/$(PKG)-slim/examples
	@cp dist/fz-slim build/slimstage/$(PKG)-slim/fz-slim
	@cp README.md README-slim.md CHANGELOG.md build/slimstage/$(PKG)-slim/
	@cp examples/*.fz build/slimstage/$(PKG)-slim/examples/
	@cp runtime/fz_runtime.h build/slimstage/$(PKG)-slim/examples/
	@tar -czf dist/$(PKG)-slim.tar.gz -C build/slimstage $(PKG)-slim
	@echo "dist/$(PKG)-slim.tar.gz"

dist: clean
	@mkdir -p dist
	@# archive tracked files only: tar -czf . would ship gitignored dirs
	@# (assignments/, playground/) that are local-only.
	git archive --prefix=$(PKG)/ -o dist/$(PKG).tar.gz HEAD
	@echo "dist/$(PKG).tar.gz"
	@ls -lh dist/$(PKG).tar.gz

clean:
	@rm -f tests/*.c examples/*.c man/*.gz
	@find tests examples -maxdepth 1 -type f ! -name '*.fz' ! -name '*.sh' -delete
	@rm -rf __pycache__ dist
	@echo "clean"
