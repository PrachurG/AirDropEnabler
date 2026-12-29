#!/usr/bin/env bash
set -euo pipefail

ROOT_DIR="$(cd "$(dirname "$0")" && pwd)"
MAGISK_DIR="$ROOT_DIR/magisk"
OUT_DIR="$ROOT_DIR/out"

# Compile portable ARM64 mosey_tune helper if Android NDK is available
NDK_CLANG="${NDK_CLANG:-}"
if [ -z "$NDK_CLANG" ]; then
    for candidate in \
        /opt/homebrew/share/android-ndk/toolchains/llvm/prebuilt/*/bin/aarch64-linux-android33-clang \
        "${ANDROID_NDK_HOME:-}/toolchains/llvm/prebuilt/*/bin/aarch64-linux-android33-clang" \
        "${ANDROID_NDK_ROOT:-}/toolchains/llvm/prebuilt/*/bin/aarch64-linux-android33-clang"; do
        if [ -x "$candidate" ]; then
            NDK_CLANG="$candidate"
            break
        fi
    done
fi

mkdir -p "$MAGISK_DIR/bin" "$OUT_DIR"

if [ -n "$NDK_CLANG" ] && [ -f "$ROOT_DIR/jni/mosey_tune.c" ]; then
    echo "Compiling jni/mosey_tune.c with $NDK_CLANG..."
    "$NDK_CLANG" -O2 -Wall -Wextra -Werror -s \
        "$ROOT_DIR/jni/mosey_tune.c" \
        -o "$MAGISK_DIR/bin/mosey_tune" \
        -lz
elif [ ! -x "$MAGISK_DIR/bin/mosey_tune" ]; then
    echo "ERROR: magisk/bin/mosey_tune missing and Android NDK not found (set NDK_CLANG)." >&2
    exit 1
fi

VERSION="$(grep '^version=' "$MAGISK_DIR/module.prop" | cut -d= -f2)"
ZIP_NAME="AirDropEnabler-${VERSION}.zip"
ZIP_PATH="$OUT_DIR/$ZIP_NAME"

rm -f "$ZIP_PATH"

chmod 755 "$MAGISK_DIR/service.sh" "$MAGISK_DIR/customize.sh" "$MAGISK_DIR/bin/mosey_tune"
(
    cd "$MAGISK_DIR"
    zip -qr "$ZIP_PATH" \
        module.prop \
        customize.sh \
        service.sh \
        bin/mosey_tune \
        META-INF
)

unzip -tq "$ZIP_PATH"
echo "Built: $ZIP_PATH ($(du -h "$ZIP_PATH" | awk '{print $1}'))"
