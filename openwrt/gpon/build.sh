#!/usr/bin/env bash
# Build in an isolated copy of the patched AP tree. No network or serial.
set -euo pipefail
case ${1:-} in
    "") action=build ;;
    --recheck) action=recheck ;;
    *) echo 'Usage: bash openwrt/gpon/build.sh [--recheck]' >&2; exit 2 ;;
esac
here=$(cd -P "$(dirname "$0")" && pwd)
cd -P "$here/../../work/uf-wifi-build"
base="$PWD"
export ROOT="$(cd .. && pwd)/gpon"
export SRC="$base/openwrt-571bfe73483f99db2f062eea13222155ab0ee35c"
export STAGING_DIR="$base/openwrt-toolchain-25.12.6-realtek-rtl838x_gcc-14.3.0_musl.Linux-x86_64/toolchain-mips_24kc_gcc-14.3.0_musl"
export PATH="$STAGING_DIR/bin:/usr/bin:/bin" LC_ALL=C
export ARCH=mips CROSS_COMPILE=mips-openwrt-linux-musl-
export KBUILD_BUILD_USER=openwrt KBUILD_BUILD_HOST=uf-wifi KBUILD_BUILD_VERSION=1
export KBUILD_BUILD_TIMESTAMP='2026-12-18 18:50:15 +0000'
export UF_VARIANT=ap UF_COMPACT=1 UF_GPON_MONITOR=1
unset PYTHONOPTIMIZE
test -e linux-ap/arch/mips/boot/vmlinuz.bin || { echo 'First build openwrt/ap/build.sh --compact'; exit 1; }
sha256sum -c "$here/../sources.sha256"
sha256sum -c "$here/../ap/radio.sha256"
mkdir -p "$ROOT"
cp -a radio "$ROOT/"
cp userspace.tar.gz "$ROOT/"
"${CROSS_COMPILE}gcc" -Os -Wall -Wextra -s -o "$ROOT/phy-status" "$here/../ap/phy-status.c"
python3 -B "$here/../ramfs.py"
./gen_init_cpio -t 1797619815 "$ROOT/ap.list" | xz --check=crc32 --lzma2=dict=1MiB -c > "$ROOT/gpon.cpio.xz"
if [[ ! -d linux-gpon ]]; then cp -a --reflink=auto linux-ap linux-gpon; fi
dsa=drivers/net/dsa/rtl960x
for f in Makefile Kconfig rtl960x_dsa.c; do
    cmp "linux-ap/$dsa/$f" "$SRC/target/linux/realtek/files-6.18/$dsa/$f"
    cp "linux-ap/$dsa/$f" "linux-gpon/$dsa/"
done
patch --batch --fuzz=0 -d "linux-gpon/$dsa" -p1 < "$here/dsa.patch"
cp "$here"/rtl9607c_gpon.{c,h} "linux-gpon/$dsa/"
cd linux-gpon
cp ../linux-ap/.config .config
scripts/config --enable RTL9607C_GPON_MONITOR --set-str INITRAMFS_SOURCE ../../gpon/gpon.cpio.xz
make olddefconfig
grep -qx CONFIG_RTL9607C_GPON_MONITOR=y .config
nice -n 12 make -j"${JOBS:-6}" vmlinuz.bin
grep -w uf_gtc_show System.map
"${CROSS_COMPILE}nm" -u "$dsa/rtl9607c_gpon.o" | tee "$ROOT/imports.txt"
if grep -Eq 'regmap_(write|update|set|clear)|iowrite|writel' "$ROOT/imports.txt"; then exit 1; fi
cpp -nostdinc -undef -x assembler-with-cpp -D__DTS__ -I "$SRC/target/linux/realtek/dts" \
    -I include "$here/uf-wifi-gpon.dts" > "$ROOT/gpon.dts"
scripts/dtc/dtc -I dts -O dtb -o "$ROOT/gpon.dtb" "$ROOT/gpon.dts"
python3 -B "$here/monitor.py" "$action"
