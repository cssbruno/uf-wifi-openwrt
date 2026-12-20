#!/usr/bin/env bash
# Start with the exact v2 tree and initramfs; never modify its binaries.
set -euo pipefail
case ${1:-} in
    "") action=build ;;
    --recheck) action=recheck ;;
    *) exit 2 ;;
esac
here=$(cd -P "$(dirname "$0")" && pwd)
cd -P "$here/../../../work/uf-wifi-build"
export SRC="$PWD/openwrt-571bfe73483f99db2f062eea13222155ab0ee35c"
export STAGING_DIR="$PWD/openwrt-toolchain-25.12.6-realtek-rtl838x_gcc-14.3.0_musl.Linux-x86_64/toolchain-mips_24kc_gcc-14.3.0_musl"
export ARCH=mips CROSS_COMPILE=mips-openwrt-linux-musl-
export KBUILD_BUILD_USER=openwrt KBUILD_BUILD_HOST=uf-wifi KBUILD_BUILD_VERSION=1
export KBUILD_BUILD_TIMESTAMP='2026-12-18 18:50:15 +0000'
export PATH="$STAGING_DIR/bin:/usr/bin:/bin" LC_ALL=C
base="$PWD"
out="$PWD/../gpon/v3"
mkdir -p "$out"
sha256sum -c "$here/../../sources.sha256"
python3 -B "$here/../monitor.py" verify
test -f linux-gpon/arch/mips/boot/vmlinuz.bin
test -f ../gpon/gpon.cpio.xz
if [[ ! -d linux-guarded ]]; then cp -a --reflink=auto linux-gpon linux-guarded; fi
cd linux-guarded
for f in drivers/base/regmap/regmap-debugfs.c drivers/pinctrl/pinmux.c drivers/gpio/gpio-realtek-otto.c; do
    cmp "../linux-ap/$f" "../linux-gpon/$f"
    cp "../linux-gpon/$f" "$f"
done
patch --batch --fuzz=0 -p1 < "$here/linux.patch"
for f in rtl9607c_gpon.c rtl9607c_gpon.h; do
    cmp "$here/../$f" "drivers/net/dsa/rtl960x/$f"
done
cp ../linux-gpon/.config .config
scripts/config --disable GPIO_SYSFS --disable GPIO_SYSFS_LEGACY --disable GPIO_CDEV --disable I2C_CHARDEV
make olddefconfig
for feature in GPIO_SYSFS GPIO_CDEV I2C_CHARDEV; do grep -qx "# CONFIG_$feature is not set" .config; done
for feature in RTL9607C_GPON_MONITOR GPIO_REALTEK_OTTO PINCTRL_RTL9607C; do grep -qx "CONFIG_$feature=y" .config; done
nice -n 12 make -j"${JOBS:-6}" vmlinuz.bin
"${CROSS_COMPILE}nm" -u drivers/net/dsa/rtl960x/rtl9607c_gpon.o | tee "$out/imports.txt"
cmp "$out/imports.txt" "$base/../gpon/imports.txt"
cmp drivers/net/dsa/rtl960x/rtl9607c_gpon.o ../linux-gpon/drivers/net/dsa/rtl960x/rtl9607c_gpon.o
"${CROSS_COMPILE}nm" -u drivers/gpio/gpio-realtek-otto.o | grep -w gpiochip_line_is_valid
# For this pinned MIPS32 build the generic debugfs registration function must
# consist solely of a return and its empty delay slot.
"${CROSS_COMPILE}objcopy" -O binary --only-section=.text.regmap_debugfs_init \
    drivers/base/regmap/regmap-debugfs.o "$out/regmap-init.bin"
test "$(od -An -tx1 -v "$out/regmap-init.bin" | tr -d ' \n')" = 03e0000800000000
cpp -nostdinc -undef -x assembler-with-cpp -D__DTS__ -I "$SRC/target/linux/realtek/dts" \
    -I include "$here/uf-wifi-lab.dts" > "$out/guarded.dts"
scripts/dtc/dtc -I dts -O dtb -o "$out/guarded.dtb" "$out/guarded.dts"
python3 -B "$here/../guarded.py" "$action"
