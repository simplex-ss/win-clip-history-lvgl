# win-clip-history-lvgl

A Windows **Win+V**-style clipboard history widget for Linux, written in
**C with [LVGL](https://lvgl.io) 9.2.2** (SDL2/X11). This is a faithful
recreation of the Rust+Slint original in `../win-clip-history` — same
design, same behaviour, same history file — alongside it. The two editions
can coexist; they even share `~/.local/share/win-clip-history/history.json`.
Press `Super+V` (or run `--toggle`), see your last **50** copied texts in a
minimal floating dark-grey widget, and pick one with mouse or keyboard:
selecting an entry **both** makes it your latest clipboard text **and**
types it directly into the app you were using (after the panel closes).

## Features

- **Freely movable widget** — drag the panel by its header area (or any
  panel background padding) to move it anywhere on the desktop. Buttons,
  cards, text scrolling and scrollbars are unaffected.
- **Layered darkest greys** — panel `#0A0B0D`, cards `#131416` (hover
  `#1A1C1F`, selected `#1E2024` with a 2px `#C9CDD2` border), text
  `#FFFFFF`/`#C9CDD2`/`#AEB4BC`/`#8A9199`. No footer, no chrome — a slim
  header row only.
- **Every entry fully readable** — each card (~132px) has its own nested
  scrollable text viewport (≈4 lines, full untruncated text). Mouse-wheel
  over a card scrolls that card's text and chains to the outer list at the
  bounds. A per-card scrollbar thumb lives in its own 10px side gutter —
  never over the text — and the outer list has a proper draggable
  scrollbar in a separate 12px gutter column.
- **Material icons** — Google Material Symbols outlined `delete` and
  `close` (Apache-2.0, attribution in `src/ui/icons/`), rasterised to 96px
  and embedded as LVGL images, shown at 26px/24px and recolourable.
- **Instant paste on select** — the entry is copied, then a single paste
  chord is sent (`Ctrl+V`, `Ctrl+Shift+V` in terminals, `Shift+Insert` in
  xterm; chosen from the focused window captured before the panel showed)
  via `ydotool`/`wtype`/`xdotool`, falling back to character typing only if
  the chord fails. `WIN_CLIP_PASTE_METHOD=chord|type` overrides,
  `WIN_CLIP_NO_INJECT=1` disables, `WIN_CLIP_INJECT_TOOL=...` forces a backend.
- **Clear all** (two-step confirm, auto-disarms after 3s), **per-item
  trash delete**, close button.
- **Keyboard-first** — `↑`/`↓`/`PgUp`/`PgDn` move (auto-scrolls), `Enter`
  selects, `Esc` closes, start typing to filter, `Backspace` edits.
- **System font via FreeType** — Noto Sans / DejaVu Sans / Cantarell etc.
  from `/usr/share/fonts` (16px preview, 14px bold header, 13px meta/buttons);
  LVGL Montserrat builtins are the fallback.

## Install

```bash
git clone <this-repo> win-clip-history-lvgl   # or copy the directory
cd win-clip-history-lvgl
./scripts/fetch-lvgl.sh        # clones pinned LVGL v9.2.2 into ./lvgl (gitignored)
./install.sh --install-deps    # deps + build + install to ~/.local/bin, autostart
# or without deps step:
./install.sh
NO_AUTOSTART=1 ./install.sh    # skip the autostart entry
```

`install.sh` does **not** rebind Super+V. On X11 the daemon grabs Super+V
itself; where the desktop already owns it (Mint Xfce's `xfsettingsd` does),
you'll see a warning and should bind `win-clip-history-lvgl --toggle`
manually in Settings > Keyboard > Shortcuts if you want Super+V for this
edition. (The Rust edition's existing binding is left untouched.)

### Dependencies

Build (per distro family — `install.sh --install-deps` does this):

| Family | Packages |
|---|---|
| Debian/Ubuntu/Mint | `build-essential cmake pkg-config git libsdl2-dev libfreetype-dev libx11-dev xclip xsel wl-clipboard` |
| Fedora/RHEL | `gcc gcc-c++ make cmake pkgconf-pkg-config git SDL2-devel freetype-devel libX11-devel xclip xsel wl-clipboard` |
| Arch/Manjaro | `base-devel cmake pkgconf git sdl2 freetype2 libx11 xclip xsel wl-clipboard` |
| openSUSE | `gcc gcc-c++ make cmake pkg-config git libSDL2-devel freetype2-devel xorg-x11-libX11-devel xclip xsel wl-clipboard` |
| Gentoo | `sys-devel/gcc dev-util/cmake virtual/pkgconfig dev-vcs/git media-libs/libsdl2 media-libs/freetype x11-libs/libX11 x11-misc/xclip x11-misc/xsel gui-apps/wl-clipboard` (via `emerge`) |

Runtime: one clipboard tool is enough — `xclip` or `xsel` (X11),
`wl-clipboard` (Wayland). SDL2 + window server.

## Usage

| Action | How |
|---|---|
| Open/close | `Super+V` where the grab succeeds; on Mint Xfce bind **`Super+Shift+V`** → `win-clip-history-lvgl --toggle` (coexists with the Rust edition's Super+V), or run `win-clip-history-lvgl --toggle` |
| Move the widget | Drag its header area / panel padding |
| Choose an entry | Click it, or `↑`/`↓` + `Enter` — copied **and** typed into your app |
| Read a long entry | Mouse-wheel over its card (chains to the list at bounds) |
| Delete one entry | Trash button on its card |
| Delete everything | **Clear all** → **Confirm clear?** (clipboard is kept) |
| Filter | Start typing while open; `Backspace` edits, `Esc` closes |

```bash
win-clip-history-lvgl            # daemon (panel hidden, watcher + hotkey)
win-clip-history-lvgl --show     # show (starts daemon if not running)
win-clip-history-lvgl --toggle
win-clip-history-lvgl --hide
win-clip-history-lvgl --no-hotkey --no-watcher --version --help
```

### Environment variables

| Variable | Effect |
|---|---|
| `WIN_CLIP_HISTORY_FILE` | History JSON path (default `~/.local/share/win-clip-history/history.json`, honouring `XDG_DATA_HOME`) |
| `WIN_CLIP_NO_INJECT=1` | Copy-only: never type into the focused app |
| `WIN_CLIP_INJECT_TOOL=wtype\|ydotool\|xdotool` | Force injection backend |
| `WIN_CLIP_NO_HOTKEY=1` / `WIN_CLIP_NO_WATCHER=1` | Same as `--no-hotkey` / `--no-watcher` |
| `WIN_CLIP_DEBUG=1` | Extra layout/wheel/drag diagnostics on stderr |

## Wayland notes

- Clipboard via `wl-clipboard` (`wl-paste`/`wl-copy`) when
  `WAYLAND_DISPLAY` is set, else `xclip`/`xsel`.
- There is no portable global key grab on Wayland: bind Super+V to
  `win-clip-history-lvgl --toggle` in your compositor (e.g. Hyprland:
  `bind = SUPER, V, exec, win-clip-history-lvgl --toggle`).
- Injection order on Wayland: `wtype` → `ydotool` → `xdotool`.
- Window dragging uses X11 pointer querying/SetWindowPosition; under a
  pure Wayland compositor that does not honour client positioning, drag
  may not move the window (XWayland/X11 sessions are fully supported).

## Notes & limitations

- Single system TTF: characters outside that font (e.g. CJK in Noto Sans
  Latin) render as boxes; Latin/Greek/Cyrillic accents are fine.
- History JSON is the Rust edition's format
  (`{"entries":[{"text":..,"timestamp":..}]}`), written atomically;
  custom parser handles `\uXXXX` incl. surrogate pairs. The two editions
  share the file but run as separate single-instance daemons (different
  socket names), so don't run both watchers at once against one file.
- Panel window is a borderless, always-on-top SDL window (456×584).

## Development

```bash
./scripts/fetch-lvgl.sh                 # LVGL v9.2.2 (pinned) into ./lvgl/
python3 scripts/gen_icons.py            # regenerate embedded icons (needs librsvg2-bin + Pillow)
cmake -S . -B build && cmake --build build
./build/win-clip-history-lvgl --show    # run (uses your real history unless WIN_CLIP_HISTORY_FILE=...)
```

Layout: `src/main.c` (everything: history JSON, clipboard/inject, UI,
scrollbars, drag, watcher, socket, hotkey), `src/ui/icons.c` (embedded
Material icons), `lv_conf.h` (custom LVGL config, `LV_CONF_PATH`),
`CMakeLists.txt`.

## License

MIT — see [LICENSE](LICENSE). Material Symbols icons are Google's,
Apache-2.0 (see `src/ui/icons/LICENSE-material-symbols.txt`).
