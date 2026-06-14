# ddcbctl

Brightness control for any **DDC/CI-capable display** on Linux, with GNOME's native on-screen overlay.

The sibling of [`asdbctl`](../asdbctl): same idea, different transport. Where `asdbctl` speaks USB HID to an Apple Studio Display, `ddcbctl` speaks **DDC/CI over I²C** (VCP feature `0x10`) — which works for a desktop's external monitors *and* for all-in-one internal panels that expose no `/sys/class/backlight` device (e.g. a 2012 iMac's panel under the `nouveau` driver). A long-lived user-session daemon keeps the i2c device handle open so each change is a single DDC write (~50 ms).

No external dependencies — `ddcbctl` is a single C file that links against nothing (not even `-lm`); no `ddcutil`, no `libddcutil`.

## Components

| | |
|---|---|
| `ddcbctl daemon` | User-session daemon. Auto-detects the display's i2c bus, holds it open, listens on `$XDG_RUNTIME_DIR/ddcbctl.sock`, and fires GNOME's native OSD after every change. |
| `ddcbctl get \| set \| up \| down` | One-shot CLI. Auto-detects the daemon and forwards over the socket; falls back to direct DDC access if no daemon is running. |

The native OSD overlay is rendered by **asdbctl's** GNOME Shell extension (`linuxOS-asdbctl@mirek.github.io`) — `ddcbctl` calls the same `Show(i)` D-Bus method. Install and enable it from [`../asdbctl`](../asdbctl) if you want the overlay; without it, brightness still changes and the OSD call simply no-ops.

## Requirements

- A display that answers DDC/CI on VCP `0x10` (most external monitors; many AIO internal panels). Verify with `ddcbctl get`.
- Linux with `i2c-dev` (`sudo modprobe i2c-dev`; the install adds it to `/etc/modules-load.d`).
- A C compiler and `make`.
- GNOME (Wayland or X11) only for the OSD — the daemon and CLI work without it.

## Install

```sh
make                # build the binary
make install        # binary + udev rule (sudo) and systemd user unit ($HOME)
make enable         # start the daemon
```

`make install` is split internally: the binary and udev rule are installed as root via `sudo`; the systemd user unit is installed under `$HOME` as your user. Do **not** run the whole thing under `sudo` or `$HOME` resolves to `/root`.

Then verify:

```sh
systemctl --user status ddcbctl.service   # active (running)
ddcbctl get                               # current brightness 0-100
ddcbctl set 50
ddcbctl up                                # +5%
ddcbctl down 10                           # -10%
```

## Wiring up brightness keys

Any tool that launches a command on keypress works. With [xremap](https://github.com/xremap/xremap) (see [`../xremap.yaml`](../xremap.yaml)):

```yaml
keymap:
  - name: Display brightness (DDC/CI)
    remap:
      KEY_BRIGHTNESSDOWN:
        launch: ["/usr/local/bin/ddcbctl", "down"]
      KEY_BRIGHTNESSUP:
        launch: ["/usr/local/bin/ddcbctl", "up"]
```

Each keypress forks a tiny client that talks to the daemon over the socket and exits. The daemon processes requests serially and honours the DDC/CI minimum inter-transaction gap (~50 ms), so holding a key ramps at the bus's natural rate without flooding it.

## How it works

```
KEY_BRIGHTNESSDOWN/UP  ──▶  xremap  ──▶  ddcbctl up|down (tiny client)
                                              │  Unix socket
                                              ▼
                            ddcbctl daemon (holds /dev/i2c-N open)
                                              │
                       ┌──────────────────────┼───────────────────────┐
                       ▼                                               ▼
        DDC/CI Set VCP 0x10 over I²C                       fork gdbus → Asdbctl.Show
                       │                                               │
                       ▼                                               ▼
                  the display                              native GNOME brightness OSD
```

Brightness is mapped **linearly** to VCP `0x10` over the display's reported range (read from the Get-VCP reply — 0–65535 on the iMac panel, often 0–100 on external monitors). DDC/CI `0x10` is already a perceptual control, so no gamma curve is applied (unlike `asdbctl`, whose raw HID range is linear in photons).

## Bus selection

The daemon probes the openable `/dev/i2c-*` buses for the first that answers a Get-VCP on `0x10`. The shipped udev rule (`99-ddcbctl-i2c.rules`) grants the active user access only to **display-controller** i2c buses (PCI class `0x03xxxx`), so non-display buses stay root-only and probing can't poke them. To pin a specific bus and skip probing, set `DDCBCTL_BUS=N`.

## Troubleshooting

**`no DDC/CI display found`** — confirm a display answers DDC: `ddcutil detect` (if installed) or check `ls /dev/i2c-*`. Make sure `i2c-dev` is loaded (`lsmod | grep i2c_dev`). If your user can't open the display's i2c bus, the udev rule may not have applied — `sudo udevadm control --reload-rules && sudo udevadm trigger`, then re-log in.

**Brightness changes but no OSD** — install/enable asdbctl's extension (`cd ../asdbctl && make install-extension && make enable`), then log out/in so GNOME Shell loads it.

**Daemon won't start** — `systemctl --user status ddcbctl.service`. It refuses to start if another listener already owns the socket.

## Uninstall

```sh
make uninstall
```

## License

[CC0 1.0 Universal](LICENSE.md) — public domain.
