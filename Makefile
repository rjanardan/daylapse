PREFIX ?= $(HOME)/.local
BINDIR := $(PREFIX)/bin
APPDIR := $(PREFIX)/share/applications
ICONDIR := $(PREFIX)/share/icons/hicolor/256x256/apps
UNITDIR := $(HOME)/.config/systemd/user

CXX ?= g++
CXXFLAGS ?= -O2 -fPIC -std=c++20
QT_CFLAGS := $(shell pkg-config --cflags Qt6Widgets Qt6Network)
QT_LIBS := $(shell pkg-config --libs Qt6Widgets Qt6Network)

all: build/daylapse-gui

build/daylapse-gui: gui/daylapse-gui.cpp
	@mkdir -p build
	$(CXX) $(CXXFLAGS) $< $(QT_CFLAGS) $(QT_LIBS) -o $@

# The GUI writes its own icon into the hicolor theme on first start, which is
# what lets the launcher entry resolve Icon=daylapse.
install: all
	install -d $(BINDIR) $(APPDIR) $(UNITDIR) $(ICONDIR)
	install -m 0755 bin/daylapse $(BINDIR)/daylapse
	install -m 0755 build/daylapse-gui $(BINDIR)/daylapse-gui
	install -m 0644 desktop/daylapse.desktop $(APPDIR)/daylapse.desktop
	install -m 0644 systemd/daylapse.service $(UNITDIR)/daylapse.service
	@echo
	@echo "installed. enable capture at login with:"
	@echo "  systemctl --user daemon-reload && systemctl --user enable --now daylapse.service"

uninstall:
	rm -f $(BINDIR)/daylapse $(BINDIR)/daylapse-gui
	rm -f $(APPDIR)/daylapse.desktop
	rm -f $(UNITDIR)/daylapse.service

clean:
	rm -rf build

.PHONY: all install uninstall clean
