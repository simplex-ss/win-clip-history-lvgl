#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")/.."
LVGL_TAG="v9.2.2"
if [ -d lvgl/.git ]; then echo "lvgl already present"; exit 0; fi
rm -rf lvgl
git clone --depth 1 --branch "$LVGL_TAG" https://github.com/lvgl/lvgl.git lvgl
echo "fetched LVGL $LVGL_TAG"
