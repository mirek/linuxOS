# asdbctl

Brightness control for the Apple Studio Display on Linux, with GNOME's native on-screen overlay.

Speaks USB HID directly to the display (vendor `05ac`, product `1114`) — no `ddcutil`, no DDC/CI. A long-lived user-session daemon keeps the hidraw device handle open so each change is one ioctl (~1 ms), giving you the same responsiveness as GNOME's built-in volume keys.

## Components

| | |
|---|---|
| `asdbctl daemon` | User-session daemon. Opens `/dev/hidraw*` once, listens on `$XDG_RUNTIME_DIR/asdbctl.sock`, and fires GNOME's native OSD after every brightness change. |
| `asdbctl get \| set \| up \| down` | One-shot CLI. Auto-detects the daemon and forwards over the socket; falls back to direct hidraw access if no daemon is running. |
| `linuxOS-asdbctl@mirek.github.io` | GNOME Shell extension. Exposes a D-Bus method the daemon calls to render the OSD, working around GNOME's lockdown of the built-in `ShowOSD` method (GNOME 41+). |

## Requirements

- Apple Studio Display, connected over USB-C
- Linux with `hidraw`
- GNOME 45 or newer (Wayland or X11) — needed only for the OSD; the daemon and CLI work without it
- A C compiler and `make`
- `gdbus` (`glib2.0-bin` on Debian/Ubuntu; usually pre-installed under GNOME)

No external library dependencies — `asdbctl` links only against `-lm`.

## Install

```sh
make                # build the binary
make install        # install everything (will prompt for sudo for the root-owned bits)
make enable         # start the daemon and enable the GNOME extension
```

`make install` is split internally: the binary and udev rule are installed as root via `sudo`; the systemd user unit and GNOME extension are installed under `$HOME` as your user. Do **not** run the whole thing under `sudo` or `$HOME` will resolve to `/root`.

After installing, **log out and log back in** once so gnome-shell scans the new extension directory (Wayland can't hot-load extensions). Then verify:

```sh
gnome-extensions info linuxOS-asdbctl@mirek.github.io      # should say STATE: ACTIVE
asdbctl get                               # prints current brightness 0-100
asdbctl set 50
asdbctl up                                # +5%
asdbctl down 10                           # -10%
```

You should see the native GNOME OSD pop up on each change.

## Wiring up brightness keys

Any tool that can launch a command on keypress works. With [xremap](https://github.com/xremap/xremap):

```yaml
# ~/.config/xremap/config.yml
keymap:
  - name: Apple Studio Display brightness
    remap:
      KEY_BRIGHTNESSDOWN:
        launch: ["/usr/local/bin/asdbctl", "down"]
      KEY_BRIGHTNESSUP:
        launch: ["/usr/local/bin/asdbctl", "up"]
```

Each keypress forks a tiny client process that talks to the daemon over the socket and exits in under a millisecond — no shell wrappers, no hidraw scans, no `gdbus` fork in the hot path. Holding the key down at the kernel auto-repeat rate stays well within the daemon's serial-processing budget.

## How it works

```mermaid
flowchart TD
    key(["Brightness key"])
    xremap["xremap"]
    cli["asdbctl up/down"]
    daemon["asdbctl daemon<br/>long-lived, hidraw FD held open"]
    ioctl["ioctl HIDIOCSFEATURE<br/>/dev/hidrawN"]
    display(["Apple Studio Display"])
    gdbus["fork gdbus"]
    shell["org.gnome.Shell"]
    ext["linuxOS-asdbctl@mirek.github.io extension"]
    osdmgr["Main.osdWindowManager.showAll"]
    osd(["Native brightness OSD"])

    key --> xremap
    xremap -- launches --> cli
    cli -- "Unix socket ~1ms" --> daemon
    daemon --> ioctl
    daemon --> gdbus
    ioctl --> display
    gdbus --> shell
    shell --> ext
    ext --> osdmgr
    osdmgr --> osd
```

The brightness curve uses gamma 2.2 so each 1 % step feels perceptually equal (the raw HID range is 400–60000, which is roughly linear in photons but very non-linear in perceived brightness).

## Troubleshooting

**`Apple Studio Display not found`** — confirm `lsusb` shows `05ac:1114`. Then check `ls -l /dev/hidraw*`: with the udev rule installed and a logged-in local user, the device's ACL should grant your user read/write. If you installed before plugging in the display, replug it or run `sudo udevadm trigger --subsystem-match=hidraw`.

**Brightness changes but no OSD appears** — `gnome-extensions info linuxOS-asdbctl@mirek.github.io` should say `STATE: ACTIVE`. If it reports the extension doesn't exist, log out and back in so gnome-shell rescans `~/.local/share/gnome-shell/extensions/`. If it's `INACTIVE`, run `gnome-extensions enable linuxOS-asdbctl@mirek.github.io`.

**Daemon not running** — `systemctl --user status asdbctl.service` shows the reason. Logs: `journalctl --user -u asdbctl.service -f`.

**Two daemons fighting** — the daemon refuses to start if `$XDG_RUNTIME_DIR/asdbctl.sock` already has a listener. If you suspect a stale socket file with no listener, just start fresh; the daemon `unlink()`s it before binding.

## Uninstall

```sh
sudo make uninstall
```

Removes the binary, udev rule, systemd unit, and the extension folder. Does not touch your xremap config.

## License

[CC0 1.0 Universal](LICENSE.md) — public domain. Use anything here however you like.
