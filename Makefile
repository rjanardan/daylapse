PREFIX ?= $(HOME)/.local
BINDIR := $(PREFIX)/bin
APPDIR := $(PREFIX)/share/applications
ICONDIR := $(PREFIX)/share/icons/hicolor/256x256/apps
UNITDIR := $(HOME)/.config/systemd/user
KWINDIR := $(HOME)/.local/share/kwin/scripts
FONTDIR := $(PREFIX)/share/daylapse/fonts

CXX ?= g++
CXXFLAGS ?= -O2 -fPIC -std=c++20
QT_CFLAGS := $(shell pkg-config --cflags Qt6Widgets Qt6Network)
QT_LIBS := $(shell pkg-config --libs Qt6Widgets Qt6Network)
DBUS_CFLAGS := $(shell pkg-config --cflags Qt6DBus Qt6Core)
DBUS_LIBS := $(shell pkg-config --libs Qt6DBus Qt6Core)

all: build/daylapse-gui build/daylapse-focusd

build/daylapse-gui: gui/daylapse-gui.cpp
	@mkdir -p build
	$(CXX) $(CXXFLAGS) $< $(QT_CFLAGS) $(QT_LIBS) -o $@

build/daylapse-focusd: focusd/daylapse-focusd.cpp
	@mkdir -p build
	$(CXX) $(CXXFLAGS) $< $(DBUS_CFLAGS) $(DBUS_LIBS) -o $@

# The GUI writes its own icon into the hicolor theme on first start, which is
# what lets the launcher entry resolve Icon=daylapse.
install: all
	install -d $(BINDIR) $(APPDIR) $(UNITDIR) $(ICONDIR) $(KWINDIR)/daylapse-focus/contents/code $(FONTDIR)
	install -m 0755 bin/daylapse $(BINDIR)/daylapse
	install -m 0755 bin/daylapse-index $(BINDIR)/daylapse-index
	install -m 0755 bin/daylapse-move $(BINDIR)/daylapse-move
	install -m 0755 build/daylapse-gui $(BINDIR)/daylapse-gui
	install -m 0755 build/daylapse-focusd $(BINDIR)/daylapse-focusd
	install -m 0644 desktop/daylapse.desktop $(APPDIR)/daylapse.desktop
	install -m 0644 systemd/daylapse.service $(UNITDIR)/daylapse.service
	install -m 0644 systemd/daylapse-gui.service $(UNITDIR)/daylapse-gui.service
	install -m 0644 systemd/daylapse-focusd.service $(UNITDIR)/daylapse-focusd.service
	install -m 0644 assets/fonts/PatrickHand-Regular.ttf $(FONTDIR)/PatrickHand-Regular.ttf
	install -m 0644 assets/fonts/IndieFlower-Regular.ttf $(FONTDIR)/IndieFlower-Regular.ttf
	install -m 0644 assets/fonts/OFL.txt $(FONTDIR)/OFL.txt
	install -m 0644 kwin/daylapse-focus/metadata.json $(KWINDIR)/daylapse-focus/metadata.json
	install -m 0644 kwin/daylapse-focus/contents/code/main.js $(KWINDIR)/daylapse-focus/contents/code/main.js
	@echo
	@echo "installed. enable capture and the panel at login with:"
	@echo "  systemctl --user daemon-reload"
	@echo "  systemctl --user enable --now daylapse.service daylapse-gui.service"
	@echo "optional window titles (KDE Plasma):"
	@echo "  make enable-kwin-script"

enable-kwin-script:
	kwriteconfig6 --file kwinrc --group Plugins --key daylapse-focusEnabled true
	qdbus6 org.kde.KWin /KWin reconfigure
	@echo "KWin script enabled; start the receiver with:"
	@echo "  systemctl --user enable --now daylapse-focusd.service"

uninstall:
	rm -f $(BINDIR)/daylapse $(BINDIR)/daylapse-gui $(BINDIR)/daylapse-index $(BINDIR)/daylapse-focusd $(BINDIR)/daylapse-move
	rm -f $(APPDIR)/daylapse.desktop
	rm -f $(UNITDIR)/daylapse.service $(UNITDIR)/daylapse-gui.service $(UNITDIR)/daylapse-focusd.service
	rm -rf $(KWINDIR)/daylapse-focus

clean:
	rm -rf build

.PHONY: all install uninstall clean enable-kwin-script
