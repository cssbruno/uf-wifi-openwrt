#!/usr/bin/env bash
# CPU-only test. No flasher, GPIO or target driver.
set -euo pipefail
cd "$(dirname "$0")/../.."
# build.sh passes the compiler that stack/build.sh built.
export STAGING_DIR="$1"
prefix="$STAGING_DIR/bin/mips-openwrt-linux-musl-"
sources=(tests/driver/test_reset.c openwrt/gpon/reset_writer.c)
flags=(-std=c11 -pedantic -Wall -Wextra -Werror -Os)
mkdir -p work/gpon
cc "${flags[@]}" -fsanitize=undefined -fsanitize-undefined-trap-on-error -I openwrt/gpon -I tests/driver "${sources[@]}" -o work/gpon/check-reset
work/gpon/check-reset
# The images carry this test, which only works on a model of the registers.
# The define keeps its bytes. test_held.c covers the sequence it leaves out.
for file in "${sources[@]}"; do
    "${prefix}gcc" "${flags[@]}" -DUF_PACKAGED_TEST -I openwrt/gpon -I tests/driver -c "$file" -o "work/gpon/$(basename "$file" .c).o"
done
"${prefix}ld" -r work/gpon/{test_reset,reset_writer}.o -o work/gpon/check-reset.o
test "$("${prefix}nm" -u work/gpon/check-reset.o | awk '{print $NF}')" = $'memcpy\nmemset\nputs'
"${prefix}gcc" -s -Wl,--gc-sections work/gpon/check-reset.o -o work/gpon/check-reset-mips
file work/gpon/check-reset-mips
