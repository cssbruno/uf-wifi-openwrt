#!/usr/bin/env bash
# CPU-only test. No flasher, GPIO or target driver.
set -euo pipefail
cd "$(dirname "$0")/../.."
sdk=( "$PWD"/work/uf-wifi-build/openwrt-toolchain-25.12.6-realtek-rtl838x*/toolchain-mips_24kc_gcc-14.3.0_musl )
export STAGING_DIR="${sdk[0]}"
prefix="$STAGING_DIR/bin/mips-openwrt-linux-musl-"
flags=(-std=c11 -pedantic -Wall -Wextra -Werror -Os)
mkdir -p work/gpon
cc "${flags[@]}" -fsanitize=undefined -fsanitize-undefined-trap-on-error openwrt/gpon/test_reset.c -o work/gpon/check-reset
work/gpon/check-reset
"${prefix}gcc" "${flags[@]}" -c openwrt/gpon/test_reset.c -o work/gpon/check-reset.o
test "$("${prefix}nm" -u work/gpon/check-reset.o | awk '{print $NF}')" = $'memcpy\nputs'
"${prefix}gcc" -s -Wl,--gc-sections work/gpon/check-reset.o -o work/gpon/check-reset-mips
file work/gpon/check-reset-mips
sha256sum work/gpon/check-reset-mips
