# linuxOS

Ubuntu/GNOME configuration for people running Linux on a PC alongside Apple peripherals — Apple Studio Display, Apple Magic Keyboard, and friends — who want their muscle memory from macOS to carry over.

If you've migrated from a Mac (or you're dual-driving one), this repo aims to make Ubuntu feel familiar: Cmd-C / Cmd-V in the terminal, brightness keys that actually drive your Studio Display with the native OSD, and a few other rough edges sanded down. More config will land here over time.

## What's in here

| | |
|---|---|
| [`asdbctl/`](asdbctl/) | Self-contained C daemon + GNOME extension that drives the Apple Studio Display's brightness over USB HID and renders GNOME's native OSD. Has its own README and license; can be published independently. |
| [`xremap.yaml`](xremap.yaml) | Key remapping config consumed by [xremap](https://github.com/xremap/xremap) — Cmd→Ctrl globally, Cmd+C/V in the terminal, and brightness keys wired to `asdbctl`. |
| [`Makefile`](Makefile) | Builds and installs xremap from source as a systemd user service. |
| [`AGENTS.md`](AGENTS.md) | Project notes / architecture reference, picked up by AI coding assistants (Claude Code, Codex, etc.). |

## Requirements

- Ubuntu (tested on a recent release) with GNOME on Wayland
- The Apple peripheral(s) you want to support — currently: Studio Display, Magic Keyboard
- A C compiler, `make`, `cargo` (for building xremap)

## Quick start

```sh
# 1. Brightness control + native OSD for the Apple Studio Display
cd asdbctl
make install        # prompts for sudo internally for the root-owned bits
make enable         # start the daemon and enable the GNOME extension
cd ..

# 2. Key remapping (Cmd→Ctrl globally, Cmd+C/V in terminal, F1/F2 → brightness)
make xremap-install
```

Then log out and back in once so GNOME Shell loads the brightness OSD extension. After that, `F1`/`F2` should adjust the display with the native overlay, and `Cmd+C` / `Cmd+V` should work in the terminal.

## Apple Magic Keyboard notes

The `hid_apple` kernel driver controls how the Cmd/Alt keys are mapped at the HID level via the `swap_opt_cmd` module parameter. The setting is baked into the initramfs, so changing it requires a rebuild and reboot:

```sh
echo 'options hid_apple swap_opt_cmd=0' | sudo tee /etc/modprobe.d/hid_apple.conf
sudo update-initramfs -u
sudo reboot
```

`xremap.yaml` is set up to work whichever way `swap_opt_cmd` is configured — adjust to taste.

## Repo layout philosophy

The [`asdbctl/`](asdbctl/) subdirectory is intentionally self-contained — its own Makefile, README, and license — so it can be packaged or upstreamed without dragging the rest of this repo along. Anything that's broadly useful belongs there or in its own subdirectory; the top level just glues them together with config and a thin install Makefile.

## License

[CC0 1.0 Universal](LICENSE.md) — public domain. Use anything here however you like.

The [`asdbctl/`](asdbctl/) subdirectory is also CC0 (it carries its own `LICENSE.md` / `AUTHORS.md` so it stays self-contained if extracted into its own repo).
