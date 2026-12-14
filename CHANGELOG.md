# Changelog

All notable changes to this project will be documented in this file.

The format is based on [Keep a Changelog](https://keepachangelog.com/en/1.1.0/),
and this project adheres to [Semantic Versioning](https://semver.org/spec/v2.0.0.html).

## [0.1.0] - 2026-12-15

First release of the LVGL/C recreation of win-clip-history.

### Added

- Floating clipboard-history widget in C with LVGL 9.2.2 + SDL2, native
  FreeType system-font rendering (Noto/DejaVu/Cantarell).
- Layered darkest-grey theme (`#0A0B0D` widget behind `#131416` cards),
  zero colour accents, no footer text.
- Side-gutter scrollbars everywhere: per-card thumb between text and the
  delete button, plus a draggable outer-list scrollbar — never over text.
- Google Material Symbols outlined trash/close icons (96px embedded,
  Apache-2.0 attribution in `src/ui/icons/`).
- Freely movable widget (drag header/background).
- Same behaviour as the Rust edition: 50-entry de-duplicated history in the
  same JSON format, Super+V/Super+Shift+V toggle, select = copy latest +
  type into the focused app (`ydotool`/`wtype`/`xdotool`).
- Multi-distro installer (`--install-deps`: Debian/Ubuntu/Mint, Fedora,
  Arch, openSUSE, Gentoo) and x86_64/aarch64 release builds.
