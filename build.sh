#!/usr/bin/env bash
set -euo pipefail

ROOT_DIR="$(cd "$(dirname "$0")" && pwd)"
MAGISK_DIR="$ROOT_DIR/magisk"
OUT_DIR="$ROOT_DIR/out"

VERSION="$(grep '^version=' "$MAGISK_DIR/module.prop" | cut -d= -f2)"
ZIP_NAME="AirDropEnabler-${VERSION}.zip"
ZIP_PATH="$OUT_DIR/$ZIP_NAME"

mkdir -p "$OUT_DIR"
rm -f "$ZIP_PATH"

chmod 755 "$MAGISK_DIR/service.sh"
(
    cd "$MAGISK_DIR"
    zip -qr "$ZIP_PATH" \
        module.prop \
        customize.sh \
        service.sh \
        META-INF
)

unzip -tq "$ZIP_PATH"
echo "Built: $ZIP_PATH ($(du -h "$ZIP_PATH" | awk '{print $1}'))"
