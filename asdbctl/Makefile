# asdbctl
#
# Targets:
#   make                    Build the asdbctl binary
#   make install            Install binary, udev rule, systemd unit, extension
#                           (auto-escalates sudo internally for the root-owned bits)
#   make enable             Start the daemon and enable the GNOME extension
#   make uninstall          Remove everything installed by `make install`
#                           (also auto-escalates sudo internally)
#
# Do NOT run install/uninstall under sudo from the outside — $HOME would resolve
# to /root and the per-user files (systemd unit, GNOME extension) would land in
# the wrong place or fail to remove.

PREFIX      ?= /usr/local
BINDIR       = $(PREFIX)/bin
UDEV_DIR     = /etc/udev/rules.d
UNITDIR      = $(HOME)/.config/systemd/user
EXT_UUID     = linuxOS-asdbctl@mirek.github.io
EXT_DIR      = $(HOME)/.local/share/gnome-shell/extensions/$(EXT_UUID)

CFLAGS      ?= -O2 -Wall -Wextra
LDLIBS       = -lm

BIN          = asdbctl
SRC          = src/asdbctl.c
HDRS         = src/version.h

.PHONY: all clean install install-bin install-udev install-service \
        install-extension uninstall enable disable

all: $(BIN)

$(BIN): $(SRC) $(HDRS)
	$(CC) $(CFLAGS) -o $@ $(SRC) $(LDLIBS)

clean:
	rm -f $(BIN)

# Aggregate install. The binary and udev rule need root; the systemd user
# unit and extension live under $HOME and must run as the user. The target
# escalates internally so `make install` (no sudo) does the right thing.
install: $(BIN)
	@echo "Installing per-user files..."
	@$(MAKE) --no-print-directory install-service install-extension
	@echo ""
	@echo "Installing system files (sudo required)..."
	sudo $(MAKE) --no-print-directory install-bin install-udev
	@echo ""
	@echo "Installed. Next steps:"
	@echo "    make enable           # start the daemon + enable extension"
	@echo "Then log out and log back in (Wayland can't hot-load extensions)."

install-bin: $(BIN)
	install -Dm 755 $(BIN) $(DESTDIR)$(BINDIR)/$(BIN)

install-udev:
	install -Dm 644 data/99-apple-studio-display.rules \
	    $(DESTDIR)$(UDEV_DIR)/99-apple-studio-display.rules
	-udevadm control --reload-rules
	-udevadm trigger --subsystem-match=hidraw

install-service:
	@test -n "$$HOME" || (echo "HOME not set"; exit 1)
	mkdir -p $(UNITDIR)
	sed 's|@BINDIR@|$(BINDIR)|g' data/asdbctl.service.in > $(UNITDIR)/asdbctl.service
	-systemctl --user daemon-reload

install-extension:
	mkdir -p $(EXT_DIR)
	install -m 644 extension/$(EXT_UUID)/metadata.json $(EXT_DIR)/metadata.json
	install -m 644 extension/$(EXT_UUID)/extension.js $(EXT_DIR)/extension.js

enable:
	systemctl --user enable --now asdbctl.service
	-gnome-extensions enable $(EXT_UUID)
	@echo ""
	@echo "If 'gnome-extensions enable' reported the extension doesn't exist,"
	@echo "log out and back in, then re-run: gnome-extensions enable $(EXT_UUID)"

disable:
	-systemctl --user disable --now asdbctl.service
	-gnome-extensions disable $(EXT_UUID)

uninstall:
	@$(MAKE) --no-print-directory disable
	rm -f $(UNITDIR)/asdbctl.service
	rm -rf $(EXT_DIR)
	-systemctl --user daemon-reload
	@echo ""
	@echo "Removing system files (sudo required)..."
	sudo rm -f $(DESTDIR)$(BINDIR)/$(BIN)
	sudo rm -f $(DESTDIR)$(UDEV_DIR)/99-apple-studio-display.rules
	-sudo udevadm control --reload-rules
	@echo ""
	@echo "Uninstalled."
