#!/usr/bin/env bash
# Build a legacy uImage locally. Never opens a network interface or serial port
# for the device. Downloads are opt-in and all archives are checked before use.
set -euo pipefail
umask 022
here=$(cd "$(dirname "$0")" && pwd)
export ROOT="$here/../work/uf-wifi-build"
mkdir -p "$ROOT"
cd "$ROOT"
export ROOT="$PWD"
[[ $ROOT != *[[:space:]]* ]] || { echo "Use a directory without spaces for kbuild." >&2; exit 1; }
rev=571bfe73483f99db2f062eea13222155ab0ee35c
sdk=openwrt-toolchain-25.12.6-realtek-rtl838x_gcc-14.3.0_musl.Linux-x86_64
base=https://downloads.openwrt.org/releases/25.12.6/targets
kernel=linux-6.18.68
export SRC="$ROOT/openwrt-$rev"
export STAGING_DIR="$ROOT/$sdk/toolchain-mips_24kc_gcc-14.3.0_musl"
export PATH="$STAGING_DIR/bin:/usr/bin:/bin" LC_ALL=C
export ARCH=mips CROSS_COMPILE=mips-openwrt-linux-musl-
export KBUILD_BUILD_USER=openwrt KBUILD_BUILD_HOST=uf-wifi KBUILD_BUILD_VERSION=1
export KBUILD_BUILD_TIMESTAMP='2026-12-18 18:50:15 +0000'
unset PYTHONOPTIMIZE
fetch() {
    if [[ ! -f $1 ]]; then
        curl --fail --location --proto '=https' --retry 2 -o "$1.part" "$2"
        mv "$1.part" "$1"
    fi
}
[[ $# -le 1 ]] || exit 2
case ${1:-} in
    --download)
        fetch mt76.tar.zst "https://sources.openwrt.org/mt76-2026.12.17~8ff5a5a1.tar.zst"
        fetch openwrt-source.tar.gz "https://codeload.github.com/openwrt/openwrt/tar.gz/$rev"
        fetch "$kernel.tar.xz" "https://cdn.kernel.org/pub/linux/kernel/v6.x/$kernel.tar.xz"
        fetch toolchain.tar.zst "$base/realtek/rtl838x/$sdk.tar.zst"
        fetch userspace.tar.gz "$base/malta/be/openwrt-25.12.6-malta-be-default-rootfs.tar.gz"
        ;;
    ''|--recheck) ;;
    *) echo 'Usage: bash openwrt/build.sh [--download|--recheck]' >&2; exit 2 ;;
esac
sha256sum --check "$here/sources.sha256"
if [[ ! -d $SRC ]]; then tar -xf openwrt-source.tar.gz; fi
if [[ ! -d $sdk ]]; then tar -xf toolchain.tar.zst; fi
# Reapply the pinned patches from pristine sources when the patch set changes.
stamp=$(cat "$here/sources.sha256" "$here/gpon/dsa.patch" "$here/gpon/linux.patch" | sha256sum | cut -c1-16)
tree="$ROOT/uf-wifi-$stamp"
dsa=drivers/net/dsa/rtl960x
if [[ ! -d $tree ]]; then
    stage=$(mktemp -d "$ROOT/kernel.XXXXXXXX")
    tar -xf "$kernel.tar.xz" -C "$stage"
    for layer in generic/files realtek/files realtek/files-6.18; do
        dir="$SRC/target/linux/$layer"
        if [[ -d $dir ]]; then cp -a "$dir/." "$stage/$kernel/"; fi
    done
    for layer in generic/backport-6.18 generic/pending-6.18 generic/hack-6.18 realtek/patches-6.18; do
        "$SRC/scripts/patch-kernel.sh" "$stage/$kernel" "$SRC/target/linux/$layer"
    done > patch.log
    patch -d "$stage/$kernel/$dsa" --batch --fuzz=0 -p1 < "$here/gpon/dsa.patch"
    patch -d "$stage/$kernel" --batch --fuzz=0 -p1 < "$here/gpon/linux.patch"
    mv "$stage/$kernel" "$tree"
    rmdir "$stage"
fi
mkdir -p radio candidate
tar xf mt76.tar.zst -C radio --strip-components=2 mt76-2026.12.17~8ff5a5a1/firmware/mt7603_e{1,2}.bin
for f in regulatory.db regulatory.db.p7s; do
    if [[ ! -f radio/$f ]]; then cp "/lib/firmware/$f" radio/; fi
done
sha256sum -c "$here/wifi/radio.sha256"
"${CROSS_COMPILE}gcc" -Os -Wall -Wextra -s -o phy-status "$here/wifi/phy-status.c"
bash "$here/gpon/build_reset.sh"
cc -std=c11 -pedantic -O2 -Wall -Wextra -Werror "$here"/gpon/{test_activation,onu_activation}.c -o check-activation
./check-activation
cc -std=c11 -pedantic -O2 -Wall -Wextra -Werror "$here"/gpon/{test_channel,onu_activation}.c -o check-channel
./check-channel
cc -O2 -o gen_init_cpio "$tree/usr/gen_init_cpio.c"
python3 -B "$here/ramfs.py"
./gen_init_cpio -t 1797619815 initramfs.list | xz --check=crc32 --lzma2=dict=1MiB -c > ram.cpio.xz

cd "$tree"
# MIPS vDSO debug paths feed the linker build ID, even in the stripped image.
export KCFLAGS="-ffile-prefix-map=$tree=."
export KAFLAGS="$KCFLAGS"
cp "$here"/gpon/{rtl9607c_gpon.c,rtl9607c_gpon.h,rtl9607c_onu.c,rtl9607c_data.h,rtl9607c_ploam.h,rtl9607c_channel.h,onu_identity.h,onu_activation.c,onu_activation.h,reset_flow.h,reset_writer.c,reset_writer.h} "$dsa/"
cp "$here"/gpon/rtl9607c_service.h "$dsa/"
cp "$here"/gpon/rtl9607c_mib.h "$dsa/"
cp "$here"/gpon/onu_storage.h "$dsa/"
cp "$here"/gpon/rtl9607c_tables.c "$dsa/"
cp "$here"/gpon/rtl9607c_controller.{c,h} "$dsa/"
cp "$here"/gpon/rtl9607c_rxtx.c "$dsa/"
cp "$here"/gpon/rtl9607c_irq.c "$dsa/"
cp "$here/kernel.config" .config
make olddefconfig
cmp .config "$here/kernel.config"
nice -n 12 make -j"${JOBS:-6}" vmlinuz.bin
# Type-check the writer against this kernel without adding it to Kbuild's
# driver list. Only the RAM-backed userspace test goes into the image.
make -j"${JOBS:-6}" "$dsa/reset_writer.o"
"${CROSS_COMPILE}nm" -u "$dsa/reset_writer.o" > "$ROOT/reset-writer-imports.txt"
grep -w regmap_update_bits_base "$ROOT/reset-writer-imports.txt"
grep -w regmap_read "$ROOT/reset-writer-imports.txt"
if grep -Ew 'uf_reset_mac|uf_init_mac|uf_clock_handoff' System.map; then echo 'Unexpected hardware writer in kernel' >&2; exit 1; fi
grep -w uf_startup_show System.map
for reader in uf_tx_gpio_show uf_clock_show uf_tx_show uf_mux_show; do
    grep -w "$reader" System.map
done
grep -w uf_gtc_show System.map
grep -w rtl9607c_onu_register System.map
grep -w rtl9607c_controller_register System.map
for entry in uf_rxtx_start uf_rxtx_irq uf_rxtx_prepare uf_rxtx_word uf_irq_bind uf_irq_copper; do
    grep -w "$entry" System.map
done
grep -w uf_ctl_drain System.map
grep -w uf_ctl_offer System.map
grep -w uf_ctl_dequeue System.map
grep -w uf_ctl_configure System.map
grep -w uf_omcc_rx System.map
grep -w uf_tables_management System.map
grep -w uf_onu_refresh System.map
grep -w uf_onu_begin System.map
grep -w uf_channel_grant System.map
grep -w uf_channel_rx System.map
grep -w uf_channel_omci System.map
grep -w uf_tables_install System.map
grep -w uf_tables_remove System.map
grep -w onu_channel_show System.map
grep -w onu_profile_store System.map
grep -w onu_storage_show System.map
grep -w uf_activation_ploam System.map
grep -w uf_activation_grant System.map
"${CROSS_COMPILE}nm" -u "$dsa/rtl9607c_onu.o" "$dsa/onu_activation.o" > "$ROOT/onu-imports.txt"
grep -w devm_register_netdev "$ROOT/onu-imports.txt"
grep -w __dev_queue_xmit "$ROOT/onu-imports.txt"
grep -w netdev_rx_handler_register "$ROOT/onu-imports.txt"
grep -w dev_open "$ROOT/onu-imports.txt"
grep -w dev_close "$ROOT/onu-imports.txt"
if grep -Eq 'regmap_|iowrite|writel|ioremap|gpiod_|i2c_' "$ROOT/onu-imports.txt"; then
    echo 'Unexpected raw hardware dependency in ONU driver' >&2
    exit 1
fi
"${CROSS_COMPILE}nm" -u "$dsa/rtl9607c_gpon.o" | tee "$ROOT/imports.txt"
grep -w regmap_read "$ROOT/imports.txt"
if grep -Eq 'regmap_(write|update|set|clear)|iowrite|writel' "$ROOT/imports.txt"; then exit 1; fi
"${CROSS_COMPILE}nm" -u drivers/gpio/gpio-realtek-otto.o | grep -w gpiochip_line_is_valid
# The generic debugfs registration must return immediately on this MIPS build.
"${CROSS_COMPILE}objcopy" -O binary --only-section=.text.regmap_debugfs_init \
    drivers/base/regmap/regmap-debugfs.o "$ROOT/regmap-init.bin"
test "$(od -An -tx1 -v "$ROOT/regmap-init.bin" | tr -d ' \n')" = 03e0000800000000
cpp -nostdinc -undef -x assembler-with-cpp -D__DTS__ -I "$SRC/target/linux/realtek/dts" \
    -I include "$here/uf-wifi.dts" > "$ROOT/uf.dts"
scripts/dtc/dtc -I dts -O dtb -o "$ROOT/uf.dtb" "$ROOT/uf.dts"
python3 -B "$here/image.py" "$tree" "$ROOT/uf.dtb" "$ROOT/candidate"
for file in UF-WIFI-RAM.uImage UF-WIFI.dtb SHA256SUMS; do
    if [[ ${1:-} == --recheck ]]; then
        cmp "$ROOT/candidate/$file" "$here/$file"
    else
        cp "$ROOT/candidate/$file" "$here/$file"
    fi
done
python3 -B "$here/gpon/guarded.py" verify
