# ddcbctl
#
# Targets:
#   make                    Build the ddcbctl binary
#   make install            Install binary, udev rule, systemd unit
#                           (auto-escalates sudo internally for the root-owned bits)
#   make enable             Start the daemon
#   make uninstall          Remove everything installed by `make install`
#                           (also auto-escalates sudo internally)
#
# The native brightness OSD is provided by asdbctl's GNOME extension
# (linuxOS-asdbctl@mirek.github.io) — install/enable it from ../asdbctl. Without
# it, brightness still changes; only the on-screen overlay is missing.
#
# Do NOT run install/uninstall under sudo from the outside — $HOME would resolve
# to /root and the per-user systemd unit would land in the wrong place.

PREFIX      ?= /usr/local
BINDIR       = $(PREFIX)/bin
UDEV_DIR     = /etc/udev/rules.d
UNITDIR      = $(HOME)/.config/systemd/user

CFLAGS      ?= -O2 -Wall -Wextra

BIN          = ddcbctl
SRC          = src/ddcbctl.c
HDRS         = src/version.h

.PHONY: all clean install install-bin install-udev install-service \
        uninstall enable disable

all: $(BIN)

$(BIN): $(SRC) $(HDRS)
	$(CC) $(CFLAGS) -o $@ $(SRC)

clean:
	rm -f $(BIN)

# Aggregate install. The binary and udev rule need root; the systemd user unit
# lives under $HOME and must run as the user. The target escalates internally
# so `make install` (no sudo) does the right thing.
install: $(BIN)
	@echo "Installing per-user files..."
	@$(MAKE) --no-print-directory install-service
	@echo ""
	@echo "Installing system files (sudo required)..."
	sudo $(MAKE) --no-print-directory install-bin install-udev
	@echo ""
	@echo "Installed. Next steps:"
	@echo "    make enable           # start the daemon"
	@echo "For the native OSD overlay, also install asdbctl's extension:"
	@echo "    cd ../asdbctl && make install-extension && make enable"

install-bin: $(BIN)
	install -Dm 755 $(BIN) $(DESTDIR)$(BINDIR)/$(BIN)

install-udev:
	install -Dm 644 data/99-ddcbctl-i2c.rules \
	    $(DESTDIR)$(UDEV_DIR)/99-ddcbctl-i2c.rules
	-udevadm control --reload-rules
	-udevadm trigger --subsystem-match=i2c-dev

install-service:
	@test -n "$$HOME" || (echo "HOME not set"; exit 1)
	mkdir -p $(UNITDIR)
	sed 's|@BINDIR@|$(BINDIR)|g' data/ddcbctl.service.in > $(UNITDIR)/ddcbctl.service
	-systemctl --user daemon-reload

enable:
	systemctl --user enable --now ddcbctl.service
	@echo ""
	@echo "Brightness control is live. Wire your brightness keys to it via"
	@echo "xremap (see ../xremap.yaml): KEY_BRIGHTNESSDOWN/UP -> ddcbctl down/up."

disable:
	-systemctl --user disable --now ddcbctl.service

uninstall:
	@$(MAKE) --no-print-directory disable
	rm -f $(UNITDIR)/ddcbctl.service
	-systemctl --user daemon-reload
	@echo ""
	@echo "Removing system files (sudo required)..."
	sudo rm -f $(DESTDIR)$(BINDIR)/$(BIN)
	sudo rm -f $(DESTDIR)$(UDEV_DIR)/99-ddcbctl-i2c.rules
	-sudo udevadm control --reload-rules
	@echo ""
	@echo "Uninstalled."
