#!/usr/bin/env bash
# CPU-only test. No flasher, GPIO or target driver.
set -euo pipefail
cd "$(dirname "$0")/../.."
# build.sh passes the compiler built from source for the router images.
source=${1:-}
sdk=( "$PWD"/work/uf-wifi-build/openwrt-toolchain-25.12.6-realtek-rtl838x*/toolchain-mips_24kc_gcc-14.3.0_musl )
export STAGING_DIR="${source:-${sdk[0]}}"
prefix="$STAGING_DIR/bin/mips-openwrt-linux-musl-"
sources=(tests/driver/test_reset.c openwrt/gpon/reset_writer.c)
flags=(-std=c11 -pedantic -Wall -Wextra -Werror -Os)
mkdir -p work/gpon
cc "${flags[@]}" -fsanitize=undefined -fsanitize-undefined-trap-on-error -I openwrt/gpon -I tests/driver "${sources[@]}" -o work/gpon/check-reset
work/gpon/check-reset
# The recorded image carries this RAM test. The define keeps its bytes until
# a new image is recorded. test_held.c covers the sequence it leaves out.
for file in "${sources[@]}"; do
    "${prefix}gcc" "${flags[@]}" -DUF_PACKAGED_TEST -I openwrt/gpon -I tests/driver -c "$file" -o "work/gpon/$(basename "$file" .c).o"
done
"${prefix}ld" -r work/gpon/{test_reset,reset_writer}.o -o work/gpon/check-reset.o
test "$("${prefix}nm" -u work/gpon/check-reset.o | awk '{print $NF}')" = $'memcpy\nmemset\nputs'
"${prefix}gcc" -s -Wl,--gc-sections work/gpon/check-reset.o -o work/gpon/check-reset-mips
file work/gpon/check-reset-mips
if [[ -z $source ]]; then (cd work/gpon && sha256sum -c ../../openwrt/gpon/reset.sha256); fi
