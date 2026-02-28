PREFIX = /usr/local

# https://doc.rust-lang.org/cargo/getting-started/installation.html
install-rust:
	curl https://sh.rustup.rs -sSf | sh

xremap:
	git clone git@github.com:xremap/xremap.git

xremap-build: xremap
	cd xremap && cargo install xremap --features gnome

# Full xremap install: permissions, config, systemd service
xremap-install: xremap-build xremap-permissions
	mkdir -p ~/.config/xremap
	cp xremap.yaml ~/.config/xremap/config.yml
	sudo ln -sf ~/.cargo/bin/xremap /usr/bin/xremap
	mkdir -p ~/.config/systemd/user
	cp xremap/example/xremap.service ~/.config/systemd/user/xremap.service
	systemctl --user daemon-reload
	systemctl --user enable --now xremap.service
	@echo ""
	@echo "xremap installed and running. Install the GNOME Shell extension for app-specific remapping:"
	@echo "  https://extensions.gnome.org/extension/5060/xremap/"
	@echo ""
	@echo "NOTE: A reboot is needed for input group membership to take effect."
	@echo "Until then, the service runs but may need: sudo xremap --watch=device ~/.config/xremap/config.yml"

# Set up uinput/evdev permissions so xremap can run without sudo
xremap-permissions:
	sudo gpasswd -a $(USER) input
	echo 'KERNEL=="uinput", GROUP="input", TAG+="uaccess", MODE:="0660", OPTIONS+="static_node=uinput"' | sudo tee /etc/udev/rules.d/99-input.rules
	echo uinput | sudo tee /etc/modules-load.d/uinput.conf
	sudo modprobe uinput
	sudo udevadm control --reload-rules && sudo udevadm trigger

xremap-reload:
	cp xremap.yaml ~/.config/xremap/config.yml
	systemctl --user restart xremap.service

# Reverse of xremap-install. Auto-escalates sudo for the system bits so
# `make xremap-uninstall` (no sudo) does the right thing. Leaves the cargo-built
# binary at ~/.cargo/bin/xremap and the 'input' group membership in place — both
# are managed outside this Makefile and removing them has side effects.
xremap-uninstall:
	@echo "Removing per-user files..."
	-systemctl --user disable --now xremap.service
	rm -f ~/.config/systemd/user/xremap.service
	-systemctl --user daemon-reload
	rm -f ~/.config/xremap/config.yml
	-rmdir ~/.config/xremap 2>/dev/null
	@echo ""
	@echo "Removing system files (sudo required)..."
	sudo rm -f /usr/bin/xremap
	sudo rm -f /etc/udev/rules.d/99-input.rules
	sudo rm -f /etc/modules-load.d/uinput.conf
	-sudo udevadm control --reload-rules
	@echo ""
	@echo "Uninstalled. Left in place (remove manually if desired):"
	@echo "  ~/.cargo/bin/xremap                    cargo uninstall xremap"
	@echo "  'input' group membership for $(USER)        sudo gpasswd -d $(USER) input"

# Brightness control: see asdbctl/ (self-contained project with its own
# Makefile). `cd asdbctl && make install` / `make uninstall`.

# hid-apple-swap-opt-cmd:
# 	echo 'options hid_apple swap_opt_cmd=1' | sudo tee /etc/modprobe.d/hid_apple.conf
# 	sudo update-initramfs -u
