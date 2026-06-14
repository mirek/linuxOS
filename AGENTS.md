# linuxOS

Ubuntu Desktop setup for Apple hardware (Magic Keyboard + Apple Studio Display) on GNOME/Wayland.

## Project Structure

```
Makefile              # Top-level: xremap install/reload only
xremap.yaml           # Key remapping config → deployed to ~/.config/xremap/config.yml
asdbctl/              # Self-contained brightness project (own Makefile, README, LICENSE.md)
  src/asdbctl.c         # Daemon + client + one-shot CLI (single C file, libm only)
  src/version.h
  data/99-apple-studio-display.rules   # udev (TAG+="uaccess" for hidraw)
  data/asdbctl.service.in              # systemd user unit template (Makefile substitutes @BINDIR@)
  extension/linuxOS-asdbctl@mirek.github.io/  # GNOME Shell 45+ extension exposing Show(i) D-Bus method
  Makefile                             # `make install` auto-escalates sudo only for system bits
ddcbctl/              # Sibling of asdbctl for DDC/CI displays (own Makefile, README, LICENSE.md)
  src/ddcbctl.c         # Daemon + client + one-shot CLI (single C file, ZERO deps — no libm)
  src/version.h
  data/99-ddcbctl-i2c.rules            # udev (TAG+="uaccess" for class-0x03 i2c buses)
  data/ddcbctl.service.in              # systemd user unit template (Makefile substitutes @BINDIR@)
  Makefile                             # No extension target — reuses asdbctl's OSD extension
xremap/               # Cloned upstream xremap repo (not our code)
```

## Runtime Flow

```
F1/F2 pressed → xremap (user service) → asdbctl up|down
  → client opens $XDG_RUNTIME_DIR/asdbctl.sock, sends "up\n"/"down\n", exits (~1ms)
  → asdbctl daemon (long-lived, holds /dev/hidraw* FD open) issues HIDIOCSFEATURE ioctl
  → daemon forks gdbus → calls org.gnome.Shell.Extensions.Asdbctl.Show on session bus
  → linuxOS-asdbctl@mirek.github.io extension's Show(level) → Main.osdWindowManager.showAll() → native OSD

Cmd+C/V in terminal → xremap → Ctrl+Shift+C/V (app-specific for org.gnome.Ptyxis)
```

`ddcbctl` is the same flow for DDC/CI displays — `xremap → ddcbctl up|down → daemon
(holds /dev/i2c-N open) → DDC/CI Set VCP 0x10 over I²C → forks gdbus → the SAME
Asdbctl.Show OSD extension`. Pick asdbctl OR ddcbctl per machine depending on hardware;
they share the socket-client architecture and the OSD extension, differ only in transport
(USB HID vs DDC/CI over i2c).

## Key Commands

```bash
make xremap-install                              # Build xremap, set permissions, install user service
make xremap-reload                               # Redeploy xremap.yaml and restart service (no sudo)
cd asdbctl && make install && make enable        # Build + install asdbctl (sudo prompts internally)
cd ddcbctl && make install && make enable         # Build + install ddcbctl (DDC/CI displays)
```

## Important Details

- xremap runs as systemd user service: `systemctl --user restart xremap.service`
- xremap built with `--features gnome` for Wayland/GNOME; needs GNOME Shell extension `xremap@k0kubun.com`
- asdbctl daemon runs as systemd user service: `systemctl --user status asdbctl.service`
- Daemon socket: `$XDG_RUNTIME_DIR/asdbctl.sock` (typically `/run/user/1000/asdbctl.sock`)
- Daemon refuses to start if another listener already owns the socket; stale socket files are `unlink()`d
- One-shot CLI (`asdbctl get|set|up|down`) auto-detects the daemon; falls back to direct hidraw access if no daemon is running
- Apple Studio Display USB ID: vendor `05ac`, product `1114`. Brightness via HID feature report id 1, raw range 400-60000, gamma 2.2 for perceptual uniformity
- ddcbctl drives DDC/CI VCP feature `0x10` over `/dev/i2c-*` (slave `0x37`). Set-VCP frame `51 84 03 10 hi lo chk` (checksum seed `0x6e`); Get-VCP request `51 82 01 10 chk`, reply `6e 88 02 00 10 type MH ML SH SL chk` (checksum seed `0x50`), `>=50ms` between transactions. Range is the display's reported max (65535 on the iMac panel, often 100 on external monitors); mapped **linearly**, NO gamma (VCP 0x10 is already perceptual). Socket `$XDG_RUNTIME_DIR/ddcbctl.sock`
- ddcbctl bus auto-detect: probes openable `/dev/i2c-*` for the first answering Get-VCP `0x10`. The `99-ddcbctl-i2c.rules` udev rule (`ATTRS{class}=="0x03*"` → `uaccess`) grants the user only display-controller i2c buses, so probing can't poke SMBus/etc. Pin with `DDCBCTL_BUS=N`. Needs `i2c-dev` loaded
- nouveau does NOT populate `/sys/class/drm/*/ddc/i2c-dev/`, so connector→bus mapping via sysfs is unavailable on it — hence ddcbctl probes. On the 2012 iMac there is no `/sys/class/backlight` at all (panel shows up as `card1-DP-1`), which is the whole reason DDC/CI is needed there
- GNOME's `org.gnome.Shell.ShowOSD` D-Bus method is locked down since GNOME 41 — bypassed via the `linuxOS-asdbctl@mirek.github.io` extension which exposes its own `Show(i)` method
- GNOME 49 changed `OsdWindowManager.show(monitorIndex, icon, label, level)` to `showAll(icon, label, level)` (level is 0.0–1.0). The extension feature-detects `showAll` and falls back to `show(-1, ...)` for GNOME 45–48.
- D-Bus address for the OSD: dest `org.gnome.Shell`, object `/org/gnome/Shell/Extensions/Asdbctl`, method `org.gnome.Shell.Extensions.Asdbctl.Show` (takes int 0-100)
- Terminal WM_CLASS is `org.gnome.Ptyxis` (Ubuntu default), not `Gnome-terminal`
- `hid_apple` driver `swap_opt_cmd` setting persists in initramfs — `sudo update-initramfs -u` + reboot needed after changes

## Editing Guidelines

- `asdbctl/` is self-contained and intended to be published — keep its README, LICENSE, and Makefile clean. Don't add linuxOS-specific stuff to it.
- `asdbctl.c`: zero external deps, links only `-lm`. Keep it minimal.
- `ddcbctl/` is likewise self-contained/publishable; keep parity with asdbctl's structure. `ddcbctl.c`: zero deps, links nothing (no `-lm`). It deliberately reuses asdbctl's OSD extension rather than shipping its own — so the `Asdbctl.Show` D-Bus name appears in ddcbctl too. When changing `ddcbctl.c`: `cd ddcbctl && make && sudo make install-bin && systemctl --user restart ddcbctl.service`
- When changing `xremap.yaml`: redeploy with `make xremap-reload`
- When changing `asdbctl.c`: `cd asdbctl && make && sudo make install-bin && systemctl --user restart asdbctl.service`
- When changing the OSD extension: re-run `make install-extension`; on Wayland gnome-shell can't be restarted, so a logout/login may be needed for the new code to load
- After installing the extension for the first time, you must enable it with `gnome-extensions enable linuxOS-asdbctl@mirek.github.io` (the `make enable` target tries this, but it has to run *after* gnome-shell rescans on logout/login)
- The xremap GNOME extension (`xremap@k0kubun.com`) and the asdbctl extension (`linuxOS-asdbctl@mirek.github.io`) are separate — both must be enabled
- `xremap/` directory is an upstream clone — don't modify it

## Updating This File

After making changes to this project, update this AGENTS.md to reflect the current state. Keep it concise and accurate. This file is the primary context for future AI assistant conversations about this project.
