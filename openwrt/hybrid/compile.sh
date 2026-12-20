#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")/../.."
mkdir -p work/hybrid
sdk=( "$PWD"/work/uf-wifi-build/openwrt-toolchain-25.12.6-realtek-rtl838x*/toolchain-mips_24kc_gcc-14.3.0_musl )
export STAGING_DIR="${sdk[0]}"
for name in "$@"; do
    case "$name" in receive|isolate) ;; *) exit 2 ;; esac
    "$STAGING_DIR/bin/mips-openwrt-linux-musl-gcc" -Os -static -s -Wall -Wextra -Werror \
        -ffunction-sections -fdata-sections -Wl,--gc-sections -o "work/hybrid/$name" "openwrt/hybrid/$name.c"
done
