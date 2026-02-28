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

## Key Commands

```bash
make xremap-install                              # Build xremap, set permissions, install user service
make xremap-reload                               # Redeploy xremap.yaml and restart service (no sudo)
cd asdbctl && make install && make enable        # Build + install asdbctl (sudo prompts internally)
```

## Important Details

- xremap runs as systemd user service: `systemctl --user restart xremap.service`
- xremap built with `--features gnome` for Wayland/GNOME; needs GNOME Shell extension `xremap@k0kubun.com`
- asdbctl daemon runs as systemd user service: `systemctl --user status asdbctl.service`
- Daemon socket: `$XDG_RUNTIME_DIR/asdbctl.sock` (typically `/run/user/1000/asdbctl.sock`)
- Daemon refuses to start if another listener already owns the socket; stale socket files are `unlink()`d
- One-shot CLI (`asdbctl get|set|up|down`) auto-detects the daemon; falls back to direct hidraw access if no daemon is running
- Apple Studio Display USB ID: vendor `05ac`, product `1114`. Brightness via HID feature report id 1, raw range 400-60000, gamma 2.2 for perceptual uniformity
- GNOME's `org.gnome.Shell.ShowOSD` D-Bus method is locked down since GNOME 41 — bypassed via the `linuxOS-asdbctl@mirek.github.io` extension which exposes its own `Show(i)` method
- GNOME 49 changed `OsdWindowManager.show(monitorIndex, icon, label, level)` to `showAll(icon, label, level)` (level is 0.0–1.0). The extension feature-detects `showAll` and falls back to `show(-1, ...)` for GNOME 45–48.
- D-Bus address for the OSD: dest `org.gnome.Shell`, object `/org/gnome/Shell/Extensions/Asdbctl`, method `org.gnome.Shell.Extensions.Asdbctl.Show` (takes int 0-100)
- Terminal WM_CLASS is `org.gnome.Ptyxis` (Ubuntu default), not `Gnome-terminal`
- `hid_apple` driver `swap_opt_cmd` setting persists in initramfs — `sudo update-initramfs -u` + reboot needed after changes

## Editing Guidelines

- `asdbctl/` is self-contained and intended to be published — keep its README, LICENSE, and Makefile clean. Don't add linuxOS-specific stuff to it.
- `asdbctl.c`: zero external deps, links only `-lm`. Keep it minimal.
- When changing `xremap.yaml`: redeploy with `make xremap-reload`
- When changing `asdbctl.c`: `cd asdbctl && make && sudo make install-bin && systemctl --user restart asdbctl.service`
- When changing the OSD extension: re-run `make install-extension`; on Wayland gnome-shell can't be restarted, so a logout/login may be needed for the new code to load
- After installing the extension for the first time, you must enable it with `gnome-extensions enable linuxOS-asdbctl@mirek.github.io` (the `make enable` target tries this, but it has to run *after* gnome-shell rescans on logout/login)
- The xremap GNOME extension (`xremap@k0kubun.com`) and the asdbctl extension (`linuxOS-asdbctl@mirek.github.io`) are separate — both must be enabled
- `xremap/` directory is an upstream clone — don't modify it

## Updating This File

After making changes to this project, update this AGENTS.md to reflect the current state. Keep it concise and accurate. This file is the primary context for future AI assistant conversations about this project.
