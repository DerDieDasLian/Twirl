<p align="center"><img src="data/twirl.svg" width="112" alt=""></p>
<h1 align="center">Twirl</h1>
<p align="center">A living mouse pointer for <a href="https://github.com/YaLTeR/niri">niri</a>. It swings, turns with your movement and reacts to clicks, scrolling and links.</p>
<p align="center"><a href="https://github.com/DerDieDasLian/Twirl/actions/workflows/tests.yml"><img src="https://github.com/DerDieDasLian/Twirl/actions/workflows/tests.yml/badge.svg" alt="Tests"></a></p>
<p align="center"><img src="docs/img/pointers.webp" width="880" alt="The ten pointers of Twirl flying in loops and clicking"></p>

## What it does

- **Ten pointers:** drop, water, jelly, beads, outline, crystal, 3D arrow, arrow, rocket and ghost.
- **Your own pointers:** 3D models (`.glb`, with bones and animations), pictures (`.png`) and `.gif`.
- **Ten click effects,** chosen separately for the left, right and middle button, plus your own `.png` as particles.
- **Reacts to what you do:** it grows when you shake it, stretches while you drag, falls asleep when you stop, and shows arrows in the scroll direction.
- **A settings window** in English and German. Changes apply at once.
- **A way back:** if Twirl crashes or hangs, your normal pointer returns and Twirl starts again. If that keeps failing, the normal pointer stays. `Mod+Shift+Backspace` switches it off at any time.

| Look | Reactions |
| --- | --- |
| ![Settings for shape, color and size](docs/img/look.png) | ![Settings for clicks and scrolling](docs/img/reactions.png) |

## Install

Twirl needs niri 26.04 or newer, systemd, PipeWire and GTK 4.14 or newer, on x86_64.

```sh
curl -fsSL https://raw.githubusercontent.com/DerDieDasLian/Twirl/main/install.sh | sh
```

This installs missing packages with your package manager, then Twirl itself into `~/.local`. Only the packages need your password. It asks before it adds one line to your niri config and keeps a backup. [Read the script](install.sh) first if you like.

Then open **Twirl** in your app menu and switch it on. To remove it, add `-s -- --uninstall` after `sh`.

### Updates

Twirl looks at its GitHub releases once a day while it runs. It checks the download against its checksum, makes sure the new version starts, and only then switches to it. If the pointer does not come up, the old version returns. Under **System** you can choose to be told only, or turn this off. `twirl update` does it right away.

### Build it yourself

You need a C compiler, `make`, `pkg-config`, `wayland-scanner`, wayland-protocols, PipeWire, cairo, GLib and libXcursor. The settings window needs Python 3, PyGObject and GTK.

```sh
make
python3 tools/setup.py
```

### By hand

`tools/setup.py` does these steps for you. If you'd rather keep your niri config to yourself, answer no and add them where they fit, with your user id (`id -u`):

```kdl
include optional=true "/run/user/1000/twirl.kdl"   // after your own cursor section
binds {
    Mod+Shift+BackSpace allow-inhibiting=false { spawn "/home/you/.local/bin/twirl" "off"; }
}
```

## Commands

| Command | |
| --- | --- |
| `twirl on`, `twirl off`, `twirl toggle` | switch the pointer |
| `twirl settings` | open the settings window |
| `twirl update`, `twirl update --check` | install the newest version, or only look |
| `twirl status`, `twirl version` | what is running |

## Good to know

- Twirl only works on niri so far. Other Wayland compositors are planned.
- niri may show that the screen is being recorded, because that is how Twirl learns where the pointer is.
- Some programs draw their own pointer. Twirl recognizes the common shapes and leaves the rest as they are.

## Privacy

- **Screen:** Twirl reads only the pointer data from the screen cast, never the picture.
- **Mouse:** clicks and scrolling need read access to the mouse, which you can allow in the settings. The rule then lets every program you run read the mouse. Keyboards stay locked, and Twirl only receives buttons and the wheel.
- **Internet:** the only connection is the update check at GitHub. No account, no tracking.

## Contributing

Bug reports and pull requests are welcome, see [CONTRIBUTING.md](CONTRIBUTING.md). Please report security problems [in private](SECURITY.md).

## License

Twirl is free software under the [GPL-3.0](LICENSE) with an [additional term](NOTICE): you may use, change and share it, but you have to name where it comes from. If you pass on Twirl or something based on it, keep the notice and this credit where users can find it:

> Based on Twirl by whirlybyte - https://github.com/DerDieDasLian/Twirl

Twirl includes [cgltf](https://github.com/jkuhlmann/cgltf), [stb_image](https://github.com/nothings/stb) and the wlr-layer-shell protocol, see [THIRD_PARTY.md](THIRD_PARTY.md). The whirlybyte logo and mascot belong to [whirlybyte](https://whirlybyte.dev) and are not covered by the license.
