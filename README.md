# screenhunter
Automated cursor positioning and clicking tool for Linux (X11 & Wayland), macOS, and Windows.

### build
```sh
make
```

Run the built-in unit test suite:
```sh
make test
```

#### Platform notes
- **Linux (X11 + Wayland):** Requires `libpng`, `libX11`, and `libXtst` headers by default. Both `x11` and `wayland` backends are compiled into one binary and auto-selected at runtime via `WAYLAND_DISPLAY` / `DISPLAY` (or forced with `-B`).
  - Wayland-only build (no X11 headers required): `make ENABLE_X11=0`
  - X11-only build: `make ENABLE_WAYLAND=0`
  - Wayland runtime requirements: a Wayland screenshot utility (`grim`, `wayshot`, `spectacle`, or `gnome-screenshot`) and either write access to `/dev/uinput` (e.g. `input` group + udev rule) or `ydotool`.
- **macOS (14.0+):** Uses `ScreenCaptureKit` and `CoreGraphics` with full Retina/HiDPI scaling support. Requires `libpng` (e.g. `brew install libpng`) and macOS **Screen Recording** + **Accessibility** permissions for your terminal/app.
- **Windows:** Uses Win32 GDI (`BitBlt`/`PrintWindow`), Per-Monitor DPI Awareness V2, and `SendInput`. Build with MSYS2/MinGW-w64 (`pacman -S mingw-w64-x86_64-gcc mingw-w64-x86_64-libpng` then `make`) or link `screenhunter.c util.c png_loader.c matcher.c backend_win32.c` against `libpng`, `gdi32`, and `user32` with MSVC.

### install / uninstall
```sh
sudo make install          # installs to /usr/local/bin/screenhunter
sudo make uninstall
```
Override `PREFIX` or `DESTDIR` as needed (e.g. `make PREFIX=$HOME/.local install`).

### usage
```
Usage: screenhunter [options] path/to/target1.png [path/to/target2.png [...]]

  -s            scan only, do not perform any clicks
  -k            do not return the cursor to its original position
  -r            randomize delays and coordinates
  -o            exit after the first match
  -f            capture a fresh screenshot before each target file
  -a            allow overlapping matches (disable overlap deduplication)
  -c <count>    set the amount of clicks done per matching area (1-255)
  -b <button>   mouse button to click: 1=left (default), 2=middle, 3=right
  -t <0-255>    per-channel RGB matching tolerance (default: 0 = exact)
  -W <seconds>  wait/poll up to N seconds until a match appears
  -w <ID>       target a specific window by its platform ID (X11/macOS/Win32)
  -B <backend>  force a specific display backend (e.g. x11, wayland, macos, win32)
  -V            verbose output (print match coordinates to stderr)
  -v            output version information and exit
  -h            display this help message and exit

Exit status:
  0  one or more matches found
  1  no matches found
  2  an error occurred
```

### examples
Wait up to 10 seconds for a button in a specific X11 window and click it with slight color tolerance:
```sh
win_id=$(wmctrl -l | grep Firefox | awk '/./{line=$0} END{print $1;}')
if screenhunter -w "$win_id" -o -s -W 10 -t 4 button.png; then
    wmctrl -a -i "$win_id"
    screenhunter -w "$win_id" -o -r -t 4 button.png
fi
```

Click a sequence of two UI elements where clicking the first reveals the second:
```sh
screenhunter -f -o step1.png step2.png
```

### how it works
`screenhunter` loads one or more PNG target images (any valid PNG color type or bit depth is supported), captures the current display or target window, locates matching regions, and injects native OS mouse clicks.

### notes
- Different applications may render the same element slightly differently due to font hinting, subpixel anti-aliasing, or color profiles. Capture target crops from the application you are automating, or pass a small tolerance (e.g. `-t 5`).
- Any non-opaque pixel (alpha < 255) in a target PNG is treated as a positive wildcard match, letting you match non-rectangular elements.
- Under Wayland, compositors intentionally do not expose global window IDs or global pointer positions, so `-w` is unsupported and cursor restoration is skipped.
