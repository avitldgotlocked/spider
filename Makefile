# Convenience wrapper around CMake, so the usual make commands work:
#
#   make                  configure (first time) and build into build/
#   make test             build and run the tests
#   make run              build and start spider
#   sudo make install     install to $(PREFIX) (default /opt/spider), launcher in $(BINDIR)
#   sudo make uninstall   remove what `make install` installed
#   make clean            remove compiled objects
#   make distclean        remove build/ entirely (CEF in third_party/ is kept)
#
# Variables: PREFIX=/opt/spider  BINDIR=/usr/bin  SHAREDIR=/usr/share
#            BUILD_TYPE=Release  BUILD=build  DESTDIR= (for packaging)
# CMake still does the real work; it generates its own Makefiles inside build/.

PREFIX ?= /opt/spider
BINDIR ?= /usr/bin
SHAREDIR ?= /usr/share
BUILD_TYPE ?= Release
BUILD ?= build
JOBS ?= $(shell nproc 2>/dev/null || echo 4)

.PHONY: all test run install uninstall clean distclean

CONFIGURE = cmake -S . -B $(BUILD) -DCMAKE_BUILD_TYPE=$(BUILD_TYPE) \
	-DCMAKE_INSTALL_PREFIX=$(PREFIX) -DSPIDER_LAUNCHER_DIR=$(BINDIR) -DSPIDER_SHARE_DIR=$(SHAREDIR)
VARS = $(BUILD_TYPE)|$(PREFIX)|$(BINDIR)|$(SHAREDIR)

# Configure on the first build and whenever the variables above change
# (CMake itself re-runs when CMakeLists.txt changes).
all:
	@if [ ! -f $(BUILD)/CMakeCache.txt ] || [ "$$(cat $(BUILD)/.make-vars 2>/dev/null)" != "$(VARS)" ]; then \
		$(CONFIGURE) && echo "$(VARS)" > $(BUILD)/.make-vars; fi
	cmake --build $(BUILD) -j $(JOBS)

test: all
	ctest --test-dir $(BUILD) --output-on-failure

run: all
	./$(BUILD)/spider

# Build as your user first (`make`), then `sudo make install` with the same
# variables: nothing is rebuilt or reconfigured, so build/ stays yours.
install: all
	cmake --install $(BUILD)

uninstall:
	@test -f $(BUILD)/install_manifest.txt || { echo "nothing installed from $(BUILD)/"; exit 1; }
	@# the manifest lists paths without DESTDIR
	sed 's|^|$(DESTDIR)|' $(BUILD)/install_manifest.txt | xargs -d '\n' rm -f
	rm -f "$(DESTDIR)$(BINDIR)/spider"
	-rmdir "$(DESTDIR)$(PREFIX)/locales" "$(DESTDIR)$(PREFIX)/licenses" "$(DESTDIR)$(PREFIX)" 2>/dev/null
	@echo "uninstalled from $(DESTDIR)$(PREFIX)"

clean:
	@test -d $(BUILD) && cmake --build $(BUILD) --target clean || true

distclean:
	rm -rf $(BUILD)
