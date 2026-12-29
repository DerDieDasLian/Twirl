<p align="center"><img src="data/twirl.svg" width="112" alt=""></p>

# Twirl

A living mouse pointer for [niri](https://github.com/YaLTeR/niri). It swings, turns with your movement and reacts to clicks, scrolling and links.

Twirl is young and has only been used on niri 26.04 so far. Other Wayland compositors are planned.

## What it does

- Ten pointers: drop, water, jelly, beads, outline, crystal, 3D arrow, arrow, rocket and ghost.
- Your own pointers: 3D models (`.glb`, with bones and animations), pictures (`.png`) and `.gif`.
- Ten click effects, chosen separately for the left, right and middle button, plus your own `.png` as particles.
- Grows when you shake it, falls asleep when you stop, and shows arrows in the scroll direction.
- A settings window in German and English. Changes apply at once.

## Build

You need a C compiler, `make`, `pkg-config`, `wayland-scanner`, wayland-protocols, PipeWire, cairo, GLib and libXcursor. The settings window needs Python 3, PyGObject and GTK 4.14 or newer.

```sh
make
```

## Set up

1. Create the invisible theme that hides the normal pointer while Twirl runs. Use the folder of the cursor theme you have now:

   ```sh
   python3 tools/make-theme.py /usr/share/icons/Adwaita ~/.local/share/icons/twirl-hidden
   ```

2. Add this to your niri config, after your own `cursor` section. Replace `1000` with your user id (`id -u`). The file only exists while Twirl runs, so your normal pointer comes back when it stops:

   ```kdl
   include optional=true "/run/user/1000/twirl.kdl"
   ```

3. Add an emergency key inside `binds`, with the full path to this folder:

   ```kdl
   Mod+Shift+BackSpace allow-inhibiting=false { spawn "/path/to/Twirl/twirl" "off"; }
   ```

`twirl` reads your theme and size from `~/.config/niri/cfg/cursor.kdl`. If they are in another file, set `NIRI_CURSOR_CONF` to its path.

## Use

```sh
./twirl on
./twirl off
./twirl settings
```

If Twirl crashes or hangs, systemd stops it and your normal pointer returns.

## Privacy

- **Mouse:** clicks and scrolling need read access to the mouse, which you can allow in the settings. The rule then lets every program you run read the mouse. Keyboards stay locked, and Twirl only receives buttons and the wheel.
- **Screen:** niri reports the pointer position through a screen cast, so it may show that the screen is being recorded. Twirl never reads the picture, only the pointer data.
- Twirl does not connect to the internet.

## Tests

```sh
./build/twirl --selftest sheet.png   # draws every pointer in motion
./build/twirl --cliptest             # nothing may be cut off
./build/twirl --theme Adwaita --clicktest
```

`--clicktest` needs the hidden theme from step 1.

## Credits

Twirl includes [cgltf](https://github.com/jkuhlmann/cgltf) (MIT), [stb_image](https://github.com/nothings/stb) (MIT or public domain) and the wlr-layer-shell protocol by Drew DeVault. The whirlybyte name, logo and mascot belong to [whirlybyte](https://whirlybyte.dev).
