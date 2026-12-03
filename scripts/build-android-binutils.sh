#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-or-later
# Cross-compiles minimal GNU binutils (as + ld) for Android ARM64 (aarch64-linux-android31)
# so AegisPS4-Native can assemble and link libps4_game.so 100% on-device with zero Termux/root.
set -euo pipefail

BINUTILS_VER="${BINUTILS_VER:-2.43.1}"
OUT_DIR="${1:?usage: build-android-binutils.sh <output-jniLibs-arm64-dir>}"
NDK_HOME="${ANDROID_NDK_HOME:-${ANDROID_NDK_ROOT:-}}"

if [[ -z "$NDK_HOME" || ! -d "$NDK_HOME" ]]; then
  echo "ERROR: ANDROID_NDK_HOME is not set or missing" >&2
  exit 1
fi

TOOLCHAIN="$NDK_HOME/toolchains/llvm/prebuilt/linux-x86_64/bin"
export CC="$TOOLCHAIN/aarch64-linux-android31-clang"
export CXX="$TOOLCHAIN/aarch64-linux-android31-clang++"
export AR="$TOOLCHAIN/llvm-ar"
export RANLIB="$TOOLCHAIN/llvm-ranlib"
export STRIP="$TOOLCHAIN/llvm-strip"
export CFLAGS="-O2 -fPIE -Wno-error"
export LDFLAGS="-pie"

WORK_DIR="$(mktemp -d)"
trap 'rm -rf "$WORK_DIR"' EXIT

TARBALL="binutils-${BINUTILS_VER}.tar.xz"
URL="https://ftp.gnu.org/gnu/binutils/${TARBALL}"
echo "=== Downloading GNU binutils ${BINUTILS_VER} ==="
curl -fsSL "$URL" -o "$WORK_DIR/$TARBALL"
tar -xf "$WORK_DIR/$TARBALL" -C "$WORK_DIR"

mkdir -p "$WORK_DIR/build"
cd "$WORK_DIR/build"

echo "=== Configuring GNU gas + ld for aarch64-linux-android ==="
"$WORK_DIR/binutils-${BINUTILS_VER}/configure" \
  --host=aarch64-linux-android \
  --target=aarch64-linux-android \
  --prefix=/usr \
  --disable-nls \
  --disable-werror \
  --disable-gdb \
  --disable-gdbserver \
  --disable-sim \
  --disable-gprof \
  --disable-gprofng \
  --disable-gold \
  --disable-plugins \
  --disable-shared \
  --enable-static \
  --with-sysroot=/

NCPU="$(nproc)"
echo "=== Building gas + ld (${NCPU} jobs) ==="
make -j"$NCPU" all-gas all-ld

mkdir -p "$OUT_DIR"
cp "$WORK_DIR/build/gas/as-new" "$OUT_DIR/libaegis_as.so"
cp "$WORK_DIR/build/ld/ld-new"  "$OUT_DIR/libaegis_ld.so"
"$STRIP" --strip-all "$OUT_DIR/libaegis_as.so" "$OUT_DIR/libaegis_ld.so"
chmod 0755 "$OUT_DIR/libaegis_as.so" "$OUT_DIR/libaegis_ld.so"

ls -lh "$OUT_DIR/libaegis_as.so" "$OUT_DIR/libaegis_ld.so"
file "$OUT_DIR/libaegis_as.so" "$OUT_DIR/libaegis_ld.so"
