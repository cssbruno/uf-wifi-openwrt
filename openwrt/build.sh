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
tls=mbedtls-3.6.7
export SRC="$ROOT/openwrt-$rev"
export STAGING_DIR="$ROOT/$sdk/toolchain-mips_24kc_gcc-14.3.0_musl"
export PATH="$STAGING_DIR/bin:/usr/bin:/bin" LC_ALL=C
export ARCH=mips CROSS_COMPILE=mips-openwrt-linux-musl-
export KBUILD_BUILD_USER=openwrt KBUILD_BUILD_HOST=uf-wifi KBUILD_BUILD_VERSION=1
export KBUILD_BUILD_TIMESTAMP='2026-12-18 18:50:15 +0000'
unset PYTHONOPTIMIZE
# Kconfig records the host rustc version. Prefer the local pinned copy so a
# system update cannot change the configuration. An explicit RUSTC wins.
rust="$here/../work/emulation/rust-pinned/usr"
if [[ " ${MAKEFLAGS:-}" != *" RUSTC="* && -x $rust/bin/rustc ]]; then
    rust=$(cd "$rust" && pwd)
    mkdir -p "$ROOT/host-tools"
    # Limit the library path to rustc. No other tool should inherit it.
    printf '#!/bin/sh\nLD_LIBRARY_PATH="%s" exec "%s" "$@"\n' "$rust/lib64" "$rust/bin/rustc" > "$ROOT/host-tools/rustc"
    chmod 755 "$ROOT/host-tools/rustc"
    export MAKEFLAGS="${MAKEFLAGS:+$MAKEFLAGS }RUSTC=$ROOT/host-tools/rustc"
fi
fetch() {
    if [[ ! -f $1 ]]; then
        curl --fail --location --proto '=https' --retry 2 -o "$1.part" "$2"
        mv "$1.part" "$1"
    fi
}
profile=${1:-}
case "$#:${1:-}:${2:-}" in
    0::|1:--recheck:|1:--candidate:|1:--router:|1:--wake:|1:--pins:|1:--chip:|1:--txdis:|1:--reserved:) ;;
    2:--wake:--recheck|2:--pins:--recheck|2:--chip:--recheck|2:--txdis:--recheck|2:--reserved:--recheck)
        python3 -B "$here/wake.py" --profile "${1#--}"
        ;;
    2:--router:--recheck)
        python3 -B "$here/router.py"
        ;;
    2:--candidate:--recheck)
        python3 -B "$here/candidate.py"
        ;;
    1:--download:|2:--candidate:--download|2:--router:--download|2:--wake:--download|2:--pins:--download|2:--chip:--download|2:--txdis:--download|2:--reserved:--download)
        if [[ $1 == --candidate || $1 == --router ]]; then
            fetch "$tls.tar.bz2" "https://github.com/Mbed-TLS/mbedtls/releases/download/$tls/$tls.tar.bz2"
        fi
        fetch mt76.tar.zst "https://sources.openwrt.org/mt76-2026.12.17~8ff5a5a1.tar.zst"
        fetch openwrt-source.tar.gz "https://codeload.github.com/openwrt/openwrt/tar.gz/$rev"
        fetch "$kernel.tar.xz" "https://cdn.kernel.org/pub/linux/kernel/v6.x/$kernel.tar.xz"
        fetch toolchain.tar.zst "$base/realtek/rtl838x/$sdk.tar.zst"
        fetch userspace.tar.gz "$base/malta/be/openwrt-25.12.6-malta-be-default-rootfs.tar.gz"
        ;;
    *) echo 'Usage: bash openwrt/build.sh [--download|--recheck|{--candidate|--router|--wake|--pins|--chip|--txdis|--reserved} [--download|--recheck]]' >&2; exit 2 ;;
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
# Build the read-only bench utility separately. Do not add it to the RAM kit.
"${CROSS_COMPILE}gcc" -std=c11 -Os -Wall -Wextra -Werror -static -s -o uf-route "$here/gpon/uf-route.c"
bash "$here/gpon/build_reset.sh"
cc -std=c11 -pedantic -O2 -Wall -Wextra -Werror "$here"/gpon/{test_activation,onu_activation}.c -o check-activation
./check-activation
cc -std=c11 -pedantic -O2 -Wall -Wextra -Werror "$here"/gpon/{test_channel,onu_activation}.c -o check-channel
./check-channel
cc -O2 -o gen_init_cpio "$tree/usr/gen_init_cpio.c"
if [[ $profile == --candidate || $profile == --router ]]; then
    "${CROSS_COMPILE}gcc" -std=c11 -Os -Wall -Wextra -Werror -s -o uf-lease "$here/gpon/uf-lease.c"
    # The Malta rootfs has an older px5g that pads IPv4 SANs to 16 bytes.
    # Build the pinned OpenWrt source against the rootfs ABI. The unstripped
    # libraries are for the linker only. Keep the original runtime libraries.
    echo "a7e8bcbec0e6f761b4af24f25677626b35f762f68eef79c08677a363212d11f6  $tls.tar.bz2" | sha256sum -c -
    tlsbuild=$(mktemp -d "$ROOT/tls.XXXXXXXX")
    trap 'rm -rf -- "$tlsbuild"' EXIT
    tar xf "$tls.tar.bz2" -C "$tlsbuild"
    make -s -j"${JOBS:-6}" -C "$tlsbuild/$tls/library" CC="${CROSS_COMPILE}gcc" SHARED=1 libmbedx509.so
    "${CROSS_COMPILE}gcc" -Os -s -Wall -I"$tlsbuild/$tls/include" \
        "$SRC/package/utils/px5g-mbedtls/px5g-mbedtls.c" -L"$tlsbuild/$tls/library" -lmbedx509 -lmbedcrypto -o px5g-ip
    python3 -B "$here/ramfs.py" "$profile"
else
    python3 -B "$here/ramfs.py"
fi
./gen_init_cpio -t 1797619815 initramfs.list | xz --check=crc32 --lzma2=dict=1MiB -c > ram.cpio.xz

cd "$tree"
# MIPS vDSO debug paths feed the linker build ID, even in the stripped image.
export KCFLAGS="-ffile-prefix-map=$tree=."
export KAFLAGS="$KCFLAGS"
# Reapply the TX overlay from the pinned driver on every incremental build.
gmac=drivers/net/ethernet/realtek/rtl960x_gmac.c
cp "$SRC/target/linux/realtek/files-6.18/$gmac" "$tree/$gmac"
cp "$here"/gpon/rtl9607c_{data,dma}.h "${gmac%/*}/"
cp "$here"/gpon/{rtl9607c_rx_irq.h,test_rx_irq.c} "${gmac%/*}/"
patch --batch --fuzz=0 "$tree/$gmac" < "$here/gpon/gmac.patch"
# Compile the optional RX2 owner with the actual GMAC open/stop paths.
# The passive monitor keeps the original conduit and no owner symbol.
owner_driver="${gmac%/*}/test_gmac_owner.c"
cp "$here"/gpon/rtl9607c_gmac_{irq,rx}.h "${gmac%/*}/"
cp "$here"/gpon/rtl9607c_gmac_{irq,rx}.h "$dsa/"
cp "$gmac" "$owner_driver"
patch --batch --fuzz=0 "$owner_driver" < "$here/gpon/gmac-owner.patch"
cp "$SRC/target/linux/realtek/files-6.18/$dsa/rtl960x_vlan.c" "$tree/$dsa/"
patch --batch --fuzz=0 "$tree/$dsa/rtl960x_vlan.c" < "$here/gpon/vlan.patch"
cp "$here"/gpon/{rtl9607c_gpon.c,rtl9607c_gpon.h,rtl9607c_onu.c,rtl9607c_data.h,rtl9607c_ploam.h,rtl9607c_channel.h,onu_identity.h,onu_activation.c,onu_activation.h,reset_flow.h,reset_writer.c,reset_writer.h} "$dsa/"
# Link each board test only into its own RAM image. Every build starts
# from the unpatched monitor and removes the object left by a test build.
sed -i '/rtl9607c_\(wake\|pins\|chip\|txdis\)\.o/d' "$dsa/Makefile"
lab='' lab_object=()
if [[ $profile == --wake || $profile == --pins || $profile == --chip || $profile == --txdis ]]; then
    lab=${profile#--}
    cp "$here/gpon/rtl9607c_$lab.c" "$here/gpon/rtl9607c_$lab.h" "$dsa/"
    # The chip test shares the pin checks, and the TX_DIS test shares both.
    cp "$here"/gpon/rtl9607c_{pins,chip}.h "$dsa/"
    patch --batch --fuzz=0 "$dsa/rtl9607c_gpon.c" < "$here/gpon/$lab.patch"
    echo "rtl960x-\$(CONFIG_RTL9607C_GPON_MONITOR) += rtl9607c_$lab.o" >> "$dsa/Makefile"
    lab_object=("$dsa/rtl9607c_$lab.o")
fi
# The --reserved image also keeps GPIO 30, the RTL8290 enable, out of gpiolib.
# Set the expected mask on every build, since the kernel tree is shared.
gpio_driver=drivers/gpio/gpio-realtek-otto.c
extra_line='' dts_flags=()
if [[ $profile == --reserved ]]; then
    extra_line=' | BIT(30)' dts_flags=(-DUF_RESERVE_GPIO30)
fi
mask_line="reserved != (GENMASK(4, 0) | GENMASK(9, 8)$extra_line))"
if ! grep -Fq "$mask_line" "$gpio_driver"; then
    sed -i "s/reserved != (GENMASK(4, 0) | GENMASK(9, 8)\( | BIT(30)\)\?))/$mask_line/" "$gpio_driver"
fi
[[ $(grep -Fc "$mask_line" "$gpio_driver") == 1 ]]
cp "$here"/gpon/rtl9607c_{service,dma}.h "$dsa/"
cp "$here"/gpon/rtl9607c_mib.h "$dsa/"
cp "$here"/gpon/{onu_storage,rtl8290_profile}.h "$dsa/"
cp "$here"/gpon/rtl8290_status.{c,h} "$dsa/"
cp "$here"/gpon/{rtl8290_calibration.h,test_calibration.c,rtl8290_transceiver.h,test_transceiver.c} "$dsa/"
cp "$here"/gpon/rtl9607c_lane.{c,h} "$dsa/"
cp "$here"/gpon/rtl9607c_receiver.{c,h} "$dsa/"
# Pin the assumptions used by the optional I2C0 route check to the
# actual bus and pinctrl drivers in this target, including the divider.
i2c_driver=drivers/i2c/busses/i2c-rtl9300.c
pin_driver=drivers/pinctrl/realtek/pinctrl-rtl9607c.c
grep -Fq 'chan->clk_div = clk_get_rate(i2c->clk) / clock_freq - 1;' "$i2c_driver"
grep -Eq '\[F_CLK_DIV\][[:space:]]*=[[:space:]]*MST_REG_FIELD\(RTL9607_I2C_CONFIG, 0, 9\)' "$i2c_driver"
grep -Eq '^#define RTL9607_I2C_MUX_NCHAN[[:space:]]+1$' "$i2c_driver"
grep -Fq 'i2c0_pins[] = { 0, 1 };' "$pin_driver"
grep -Fq 'i2c1_pins[] = { 8, 9 };' "$pin_driver"
cp "$here"/gpon/rtl9607c_tables.c "$dsa/"
cp "$here"/gpon/rtl9607c_controller.{c,h} "$dsa/"
cp "$here"/gpon/rtl9607c_rxtx.c "$dsa/"
cp "$here"/gpon/{rtl9607c_supply_gpio.h,test_supply_gpio.c} "$dsa/"
cp "$here"/gpon/{rtl9607c_rx_irq.h,rtl9607c_rx_ring.h,rtl9607c_rx_gate.h,rtl9607c_tx_feedback.h,rtl9607c_omcc_gate.h,rtl9607c_rx2.h,test_rx_ring.c} "$dsa/"
cp "$here"/gpon/rtl9607c_rx2.c "$dsa/"
cp "$here"/gpon/rtl9607c_board.{c,h} "$dsa/"
# The optional board has a dedicated wired management subnet. Compile
# its admission policy separately from the archived passive ONU.
cp "$here/gpon/rtl9607c_management.h" "$dsa/"
cp "$dsa/rtl9607c_onu.c" "$dsa/test_onu_management.c"
patch --batch --fuzz=0 "$dsa/test_onu_management.c" < "$here/gpon/onu-management.patch"
if [[ $profile == --candidate || $profile == --router ]]; then
    # The IPoE candidate uses the same IPv4/ARP management isolation as
    # the diskless guest. The reference build keeps its original object.
    cp "$dsa/test_onu_management.c" "$dsa/rtl9607c_onu.c"
    patch --batch --fuzz=0 "$dsa/rtl9607c_onu.c" < "$here/gpon/onu-ipoe.patch"
fi
cp "$here"/gpon/{rtl9607c_qmap.h,test_qmap.c,test_qmap_bus.h,rtl9607c_gem.h,test_gem.c,rtl9607c_data_feedback.h} "$dsa/"
cp "$here"/gpon/rtl9607c_irq.c "$dsa/"
# Keep the isolation lease and service VID range aligned with this DSA target.
grep -Eq '^#define RTL960X_PORT_ISOLATION_REG\(_port\)[[:space:]]+\(0x27000 \+ \(_port\) \* 4\)$' "$dsa/rtl960x_dsa.c"
grep -Eq '^#define RTL960X_DEFAULT_CPU_PORT[[:space:]]+9$' "$dsa/rtl960x_dsa.c"
grep -Eq '^#define RTL960X_NUM_PORTS[[:space:]]+11$' "$dsa/rtl960x_dsa.h"
grep -Fq 'RTL960X_BRIDGE_VID(RTL960X_NUM_BRIDGE_VIDS)' "$dsa/rtl960x_dsa.h"
cp "$here/kernel.config" .config
if [[ $profile == --router ]]; then
    scripts/config -e NETFILTER -e NETFILTER_ADVANCED -e NF_TABLES -e NF_TABLES_IPV4 \
        -e NF_CONNTRACK -e NF_NAT -e NFT_CT -e NFT_NAT -e NFT_MASQ \
        -d NETFILTER_XTABLES -d BRIDGE_NETFILTER
fi
make olddefconfig
if [[ $profile == --router ]]; then
    python3 -B "$here/router.py" --config .config
else
    cmp .config "$here/kernel.config" || {
        diff "$here/kernel.config" .config >&2 || true
        echo 'Kernel configuration differs. For CONFIG_RUSTC lines, see the pinned Rust note in openwrt/README.md.' >&2
        exit 1
    }
fi
nice -n 12 make -j"${JOBS:-6}" vmlinuz.bin
if [[ $profile == --candidate || $profile == --router ]]; then
    cp "$here/gpon/rtl9607c_onu.c" "$dsa/"
fi
# Type-check the writer against this kernel without adding it to Kbuild's
# driver list. Only the RAM-backed userspace test goes into the image.
make -j"${JOBS:-6}" "$dsa/reset_writer.o" "$dsa/test_supply_gpio.o" "${gmac%/*}/test_rx_irq.o" \
    "${owner_driver%.c}.o" "$dsa/test_rx_ring.o" "$dsa/rtl9607c_rx2.o" "$dsa/test_qmap.o" "$dsa/rtl8290_status.o" \
    "$dsa/rtl9607c_lane.o" "$dsa/rtl9607c_receiver.o" "$dsa/test_gem.o" "$dsa/test_calibration.o" \
    "$dsa/test_onu_management.o" "$dsa/test_transceiver.o" "$dsa/rtl9607c_board.o"
# Only the optional, owner-supplied volatile callbacks may move calibration data.
"${CROSS_COMPILE}nm" -u "$dsa/test_calibration.o" > "$ROOT/calibration-imports.txt"
if grep -Eq 'i2c_|gpiod_|regmap_|ioremap|writel|mtd_|spi_' "$ROOT/calibration-imports.txt" ||
   grep -Eq ' (keep_)?uf_cal_(setup|bind|begin|transfer|retire)($|\.)' System.map; then
    echo 'Unexpected calibration adapter imports or linkage' >&2
    exit 1
fi
# The service status reader may only read direct data and queue words.
# It must never issue an indirect CAM operation or write a register.
"${CROSS_COMPILE}nm" -u "$dsa/test_gem.o" > "$ROOT/gem-imports.txt"
if [[ $(awk '$NF ~ /regmap_/ {print $NF}' "$ROOT/gem-imports.txt") != regmap_read ]] ||
   grep -Eq 'uf_tables_|ioremap|writel|i2c_|gpiod_' "$ROOT/gem-imports.txt" ||
   grep -Eq ' (keep_)?uf_gem_(current|observe|word|read)($|\.)' System.map; then
    echo 'Unexpected GEM status imports or linkage' >&2
    exit 1
fi
# The optional qualification hook only uses the controller's fixed reader
# and owner feedback. It must never access the bus directly or clear IRQs.
"${CROSS_COMPILE}nm" -u "$dsa/rtl9607c_receiver.o" > "$ROOT/receiver-imports.txt"
grep -w uf_guard_trip "$ROOT/receiver-imports.txt"
if grep -Eq 'regmap_|gpiod_|i2c_|ioremap|writel|uf_irq_|clk_set_' "$ROOT/receiver-imports.txt" ||
   grep -Eq ' uf_receiver_qualify$' System.map; then
    echo 'Unexpected GPON receiver imports or linkage' >&2
    exit 1
fi
# Only the separate reset writer may access the lane regmap. The adapter
# joins its interlocks to the controller without registering a board.
"${CROSS_COMPILE}nm" -u "$dsa/rtl9607c_lane.o" > "$ROOT/lane-imports.txt"
for entry in uf_init_mac uf_optics_supply uf_guard_trip; do
    grep -w "$entry" "$ROOT/lane-imports.txt"
done
if grep -Eq 'regmap_|gpiod_|i2c_|ioremap|writel|clk_set_' "$ROOT/lane-imports.txt" ||
   grep -Eq ' uf_lane_prepare$' System.map; then
    echo 'Unexpected lane adapter imports or linkage' >&2
    exit 1
fi
# The optional status owner can reserve one client, never transfer data
# or select pins. Only the existing controller performs the byte reads.
"${CROSS_COMPILE}nm" -u "$dsa/rtl8290_status.o" > "$ROOT/status-imports.txt"
status_i2c=$(awk '$NF ~ /(^|_)i2c_/ {print $NF}' "$ROOT/status-imports.txt" | sort -u)
if [[ $status_i2c != $'i2c_get_adapter_by_fwnode\ni2c_new_dummy_device\ni2c_put_adapter\ni2c_unregister_device' ]] ||
   grep -Eq 'gpiod_|pinctrl_|regmap_|clk_set_|clk_prepare|clk_enable|ioremap|writel' "$ROOT/status-imports.txt" ||
   grep -Eq ' uf_status_(reserve|bind|attach|unbind|release)$' System.map; then
    echo 'Unexpected optical status owner imports or linkage' >&2
    exit 1
fi
# fwnode_handle_put is inline in this kernel.
for entry in clk_get clk_get_rate clk_put fwnode_get_parent fwnode_property_read_u32_array \
             of_property_match_string get_device put_device; do
    grep -w "$entry" "$ROOT/status-imports.txt"
done
# Exercise the scheduler regmap API without linking a physical queue profile.
"${CROSS_COMPILE}nm" -u "$dsa/test_qmap.o" > "$ROOT/qmap-imports.txt"
for entry in regmap_read regmap_update_bits_base; do
    grep -w "$entry" "$ROOT/qmap-imports.txt"
done
if grep -Eq ' (keep_)?uf_qmap_' System.map; then
    echo 'Unexpected GPON scheduler adapter linked into the monitor' >&2
    exit 1
fi
# Check publication against the GMAC register definitions without
# registering a queue owner or linking the adapter into the RAM image.
"${CROSS_COMPILE}nm" -u "$dsa/rtl9607c_rx2.o" > "$ROOT/rx-ring-imports.txt"
"${CROSS_COMPILE}nm" -u "${owner_driver%.c}.o" | grep -w uf_rx2_before_stop
for entry in uf_rx2_acquire uf_rx2_management uf_rx2_attach uf_rx2_attach_queues uf_rx2_retire_irq uf_rx2_halt uf_rx2_before_stop; do
    "${CROSS_COMPILE}nm" -u "$dsa/test_rx_ring.o" | grep -w "$entry"
    "${CROSS_COMPILE}nm" --defined-only "$dsa/rtl9607c_rx2.o" | grep -w "$entry"
done
for entry in regmap_read regmap_update_bits_base regmap_write regmap_get_device platform_get_irq \
             irq_has_action irq_get_irq_data synchronize_irq rtl9607c_gmac_data_port \
             rtl9607c_gmac_irq_owner rtl9607c_gmac_rx_owned rtl9607c_gmac_prepare_rx rtl9607c_gmac_rx_poller \
             uf_omcc_rx_bound uf_supervision_current uf_status_attach \
             xa_load xa_erase synchronize_rcu uf_omcc_health; do
    grep -w "$entry" "$ROOT/rx-ring-imports.txt"
done
for entry in rtl9607c_gmac_irq_owner rtl9607c_gmac_rx_owned rtl9607c_gmac_prepare_rx; do
    "${CROSS_COMPILE}nm" --defined-only "${owner_driver%.c}.o" | grep -w "$entry"
done
# Resolve the optional GMAC's stop path against RX2 and the rest of
# the board adapters. A relocatable link leaves kernel imports intact.
# Keep this object outside Kbuild and out of the passive image.
board="$ROOT/board-check.o"
"${CROSS_COMPILE}ld" -r -o "$board" "${owner_driver%.c}.o" \
    "$dsa"/{rtl8290_status,reset_writer,onu_activation,rtl960x_dsa,rtl960x_l2,rtl960x_vlan}.o \
    "$dsa/test_onu_management.o" "$dsa"/rtl9607c_{board,controller,gpon,irq,lane,receiver,rx2,rxtx,tables}.o "${lab_object[@]}"
"${CROSS_COMPILE}nm" -u "$board" > "$ROOT/board-imports.txt"
if grep -E ' (uf_|rtl960[7x]|rtl8290|onu_)' "$ROOT/board-imports.txt"; then
    echo 'Unresolved GPON or GMAC board dependency' >&2
    exit 1
fi
"${CROSS_COMPILE}nm" --defined-only "$board" > "$ROOT/board-symbols.txt"
for entry in uf_management_skb rtl960x_gmac_stop uf_rx2_before_stop uf_rx2_unbind uf_rx2_attach_queues \
             uf_status_attach uf_lane_prepare uf_receiver_qualify rtl9607c_controller_register \
             uf_board_bind uf_board_attach uf_board_unbind; do
    grep -w "$entry" "$ROOT/board-symbols.txt"
done
# The join only calls the adapters. It must not reach a bus on its own or
# enter the passive image.
"${CROSS_COMPILE}nm" -u "$dsa/rtl9607c_board.o" > "$ROOT/board-owner-imports.txt"
for entry in uf_rx2_attach_queues uf_rx2_bound uf_rx2_halt; do
    grep -w "$entry" "$ROOT/board-owner-imports.txt"
done
if grep -Eq 'i2c_|regmap_|ioremap|writel|mtd_|spi_|clk_' "$ROOT/board-owner-imports.txt" ||
   grep -Eq ' uf_board_' System.map; then
    echo 'Unexpected board owner imports or linkage' >&2
    exit 1
fi
echo 'GMAC, RX2, controller, switch and optional board adapters linked separately.'
if [[ $profile == --candidate || $profile == --router ]]; then
    grep -Eq ' uf_management_skb($|\.)' System.map
elif grep -Eq ' uf_management_skb($|\.)' System.map; then
    echo 'Unexpected management filter in recorded image' >&2
    exit 1
fi
if grep -Eq ' (keep_)?uf_(ring2_|gate_|rx2_)| rtl9607c_gmac_(irq_owner|rx_owned)$' System.map; then
    echo 'Unexpected GMAC ring 2 adapter linked into the monitor' >&2
    exit 1
fi
# Check the optional GMAC backend against the real driver and kernel API.
"${CROSS_COMPILE}nm" -u "${gmac%/*}/test_rx_irq.o" > "$ROOT/rx-irq-imports.txt"
for entry in regmap_read regmap_update_bits_base regmap_write regmap_might_sleep dev_get_regmap irq_get_irq_data synchronize_irq; do
    grep -w "$entry" "$ROOT/rx-irq-imports.txt"
done
if grep -Eq ' (keep_)?uf_rx_source_' System.map; then
    echo 'Unexpected GMAC IRQ backend linked into the monitor' >&2
    exit 1
fi
# Compile the optional board backend against the actual MIPS gpiolib.
# Do not bind any lines or include the object in this monitor kernel.
"${CROSS_COMPILE}nm" -u "$dsa/test_transceiver.o" > "$ROOT/transceiver-imports.txt"
if grep -Eq 'i2c_|regmap_|ioremap|writel|mtd_|spi_' "$ROOT/transceiver-imports.txt" ||
   grep -Eq ' (keep_)?uf_trx_' System.map; then
    echo 'Unexpected transceiver imports or linkage' >&2
    exit 1
fi
"${CROSS_COMPILE}nm" -u "$dsa/test_supply_gpio.o" > "$ROOT/supply-gpio-imports.txt"
for entry in gpiod_get_value gpiod_set_value gpiod_get_direction gpiod_cansleep gpiod_is_active_low; do
    grep -w "$entry" "$ROOT/supply-gpio-imports.txt"
    grep -w "$entry" "$ROOT/transceiver-imports.txt"
done
if grep -Eq ' (keep_)?uf_gpio_(bind|power|powered|inhibited|assert_inhibit|calibration_check)($|\.)' System.map; then
    echo 'Unexpected optical GPIO backend linked into the monitor' >&2
    exit 1
fi
"${CROSS_COMPILE}nm" -u "$dsa/reset_writer.o" > "$ROOT/reset-writer-imports.txt"
grep -w regmap_update_bits_base "$ROOT/reset-writer-imports.txt"
grep -w regmap_read "$ROOT/reset-writer-imports.txt"
if grep -Ew 'uf_reset_mac|uf_init_mac|uf_clock_handoff' System.map; then echo 'Unexpected hardware writer in kernel' >&2; exit 1; fi
if [[ -n $lab ]]; then
    grep -w "rtl9607c_${lab}_debugfs" System.map
    # Two callbacks reach the bus: one read and one masked update.
    "${CROSS_COMPILE}nm" -u "${lab_object[0]}" > "$ROOT/$lab-imports.txt"
    if [[ $(awk '$NF ~ /regmap_/ {print $NF}' "$ROOT/$lab-imports.txt" | sort) != $'regmap_read\nregmap_update_bits_base' ]] ||
       grep -Eq 'gpiod_|i2c_|writel|clk_|mtd_|spi_' "$ROOT/$lab-imports.txt" ||
       [[ $lab != chip && $lab != txdis && $(grep -c iowrite "$ROOT/$lab-imports.txt") != 0 ]] ||
       [[ $lab == wake && $(grep -c ioremap "$ROOT/$lab-imports.txt") != 0 ]]; then
        echo 'Unexpected board test imports' >&2
        exit 1
    fi
fi
for other in wake pins chip txdis; do
    if [[ $other != "$lab" ]] && grep -Eq " (rtl9607c_${other}_|uf_${other}_(fops|write|board)\\b)" System.map; then
        echo "Unexpected $other test in kernel" >&2
        exit 1
    fi
done
grep -w uf_startup_show System.map
for reader in uf_tx_gpio_show uf_clock_show uf_tx_show uf_mux_show; do
    grep -w "$reader" System.map
done
grep -w uf_gtc_show System.map
grep -w rtl9607c_onu_register System.map
grep -w rtl9607c_controller_register System.map
grep -w uf_optics_recheck System.map
for entry in uf_rxtx_start uf_rxtx_irq uf_rxtx_prepare uf_rxtx_word uf_irq_bind uf_irq_copper; do
    grep -w "$entry" System.map
done
grep -w uf_ctl_drain System.map
grep -w uf_ctl_offer System.map
grep -w uf_ctl_clear_session System.map
grep -w uf_ctl_dequeue System.map
grep -w uf_ctl_configure System.map
grep -w rtl960x_gmac_read_ring System.map
grep -w uf_gmac_rings_show System.map
grep -w uf_service_queues System.map
grep -w uf_confirm_grant System.map
for entry in rtl9607c_gmac_rx_poller rtl9607c_gmac_prepare_rx rtl9607c_gmac_reserve rtl9607c_gmac_submit rtl9607c_gmac_release; do
    grep -w "$entry" System.map
    "${CROSS_COMPILE}nm" -u "$dsa/rtl9607c_controller.o" | grep -w "$entry"
    "${CROSS_COMPILE}nm" "${gmac%.c}.o" | grep -w "T $entry"
done
for entry in check_start_dma uf_omcc_start_irq uf_omcc_mask_irq uf_omcc_drain_irq uf_omcc_irq_locked uf_omcc_rx uf_omcc_poll uf_omcc_napi uf_omcc_enqueue uf_omcc_drain_one uf_omcc_complete uf_omcc_flush uf_omcc_worker; do
    grep -w "$entry" System.map
done
grep -w uf_tables_management System.map
grep -w uf_omcc_preopen System.map
grep -w uf_omcc_tx_check System.map
grep -w uf_tables_data System.map
grep -w uf_tables_gated System.map
grep -w uf_omcc_rx_bound System.map
for entry in uf_vlan_preflight uf_vlan_preflight_guarded uf_vlan_audit uf_vlan_install uf_vlan_verify uf_vlan_remove uf_vlan_claimed rtl9607c_vlan_bind; do
    grep -w "$entry" System.map
done
"${CROSS_COMPILE}nm" -u "$dsa/rtl9607c_controller.o" | grep -w rtl9607c_vlan_bind
"${CROSS_COMPILE}nm" -u "$dsa/rtl960x_vlan.o" | grep -w uf_vlan_claimed
grep -w uf_onu_check_service System.map
for entry in uf_switch_check uf_switch_open uf_switch_close uf_optics_shutdown uf_omcc_arm_rx uf_omcc_confirm_rx uf_omcc_retire_rx; do
    grep -w "$entry" System.map
done
grep -w uf_onu_refresh System.map
grep -w uf_onu_begin System.map
grep -w uf_channel_grant System.map
grep -w uf_channel_rx System.map
grep -w uf_channel_omci System.map
grep -w uf_tables_install System.map
grep -w uf_tables_remove System.map
grep -w onu_channel_show System.map
grep -w onu_service_show System.map
grep -w onu_binding_show System.map
grep -w onu_guard_show System.map
grep -w onu_dma_show System.map
grep -w onu_data_show System.map
grep -w onu_ingress_show System.map
grep -w onu_wan_show System.map
grep -w uf_onu_address_event System.map
grep -w uf_supervision_current System.map
grep -w uf_onu_rx_guard System.map
grep -w uf_onu_receive System.map
"${CROSS_COMPILE}nm" -u "${gmac%.c}.o" | grep -w netif_receive_skb_core
grep -w onu_gtc_show System.map
grep -w uf_optics_watch System.map
grep -w uf_optics_supply System.map
grep -w uf_optics_settle System.map
grep -w onu_profile_store System.map
grep -w onu_storage_show System.map
grep -w onu_optics_show System.map
"${CROSS_COMPILE}nm" -u "$dsa/rtl9607c_controller.o" | grep -w zlib_inflate
# Only a registered client and a fixed read-only SMBus transfer under
# segment lock. No probing, client creation or additional bus operations.
controller_i2c=$("${CROSS_COMPILE}nm" -u "$dsa/rtl9607c_controller.o" "$dsa/rtl9607c_rxtx.o" |
    awk '$NF ~ /(^|_)i2c_/ {print $NF}' | sort -u)
if [[ $controller_i2c != $'__i2c_smbus_xfer\ni2c_get_adapter\ni2c_put_adapter\ni2c_verify_client' ]]; then
    echo 'Unexpected RTL8290 bus dependency' >&2
    exit 1
fi
# The locked API is generic. Check the direction, address and command
# sequence as well as the import list, independently of line wrapping.
python3 -B - "$dsa" <<'PY'
from pathlib import Path
import sys

base = Path(sys.argv[1])
profile = ''.join((base/'rtl8290_profile.h').read_text().split())
call = '__i2c_smbus_xfer(bus,0x55,0,I2C_SMBUS_READ,regs[i],I2C_SMBUS_BYTE_DATA,&data);'
if (profile.count('__i2c_smbus_xfer') != 1 or call not in profile
        or 'staticconstunsignedcharregs[]={0x83,0x01,0x01,0x83};' not in profile
        or any('__i2c_smbus_xfer' in (base/name).read_text()
               for name in ('rtl9607c_controller.c', 'rtl9607c_rxtx.c'))):
    raise SystemExit('Unexpected RTL8290 SMBus command')
PY
grep -w uf_activation_ploam System.map
grep -w uf_activation_grant System.map
"${CROSS_COMPILE}nm" -u "$dsa/rtl9607c_onu.o" "$dsa/onu_activation.o" > "$ROOT/onu-imports.txt"
grep -w devm_register_netdev "$ROOT/onu-imports.txt"
for entry in rtl9607c_gmac_data_port rtl9607c_gmac_data_submit; do
    grep -w "$entry" "$ROOT/onu-imports.txt"
    "${CROSS_COMPILE}nm" "${gmac%.c}.o" | grep -w "T $entry"
done
if grep -w __dev_queue_xmit "$ROOT/onu-imports.txt"; then
    echo 'Unexpected unversioned PON path to the lower qdisc' >&2
    exit 1
fi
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
cpp -nostdinc -undef -x assembler-with-cpp -D__DTS__ "${dts_flags[@]}" -I "$SRC/target/linux/realtek/dts" \
    -I include "$here/uf-wifi.dts" > "$ROOT/uf.dts"
scripts/dtc/dtc -I dts -O dtb -o "$ROOT/uf.dtb" "$ROOT/uf.dts"
if [[ $profile == --candidate || $profile == --router ]]; then
    # Keep both variants and the recorded 4 MiB image separate.
    out=next checker=candidate.py artifact=UF-WIFI-RAM.uImage
    if [[ $profile == --router ]]; then
        out=router checker=router.py artifact=UF-WIFI-ROUTER-RAM.uImage
    fi
    python3 -B "$here/$checker" --build "$tree" "$ROOT/uf.dtb" "$tlsbuild/$out"
    if [[ ${2:-} == --recheck ]]; then
        for file in "$artifact" UF-WIFI.dtb SHA256SUMS; do
            cmp "$tlsbuild/$out/$file" "$ROOT/$out/$file"
        done
        echo "RAM ${profile#--} matches the rebuild byte for byte."
        exit 0
    fi
    mkdir -p "$ROOT/$out"
    for file in "$artifact" UF-WIFI.dtb SHA256SUMS; do
        mv -fT "$tlsbuild/$out/$file" "$ROOT/$out/$file"
    done
    python3 -B "$here/$checker"
    exit 0
fi
if [[ -n $lab || $profile == --reserved ]]; then
    ram=${profile#--}
    ram_image="UF-WIFI-${ram^^}-RAM.uImage"
    stage=$(mktemp -d "$ROOT/$ram.XXXXXXXX")
    trap 'rm -rf -- "$stage"' EXIT
    python3 -B "$here/wake.py" --profile "$ram" --build "$tree" "$ROOT/uf.dtb" -- "$stage/out"
    if [[ ${2:-} == --recheck ]]; then
        for file in "$ram_image" UF-WIFI.dtb SHA256SUMS; do
            cmp "$stage/out/$file" "$ROOT/$ram/$file"
        done
        echo "RAM $ram image matches the rebuild byte for byte."
        exit 0
    fi
    mkdir -p "$ROOT/$ram"
    for file in "$ram_image" UF-WIFI.dtb SHA256SUMS; do
        mv -fT "$stage/out/$file" "$ROOT/$ram/$file"
    done
    python3 -B "$here/wake.py" --profile "$ram"
    exit 0
fi
python3 -B "$here/image.py" "$tree" "$ROOT/uf.dtb" "$ROOT/candidate"
for file in UF-WIFI-RAM.uImage UF-WIFI.dtb SHA256SUMS; do
    if [[ ${1:-} == --recheck ]]; then
        cmp "$ROOT/candidate/$file" "$here/$file"
    else
        cp "$ROOT/candidate/$file" "$here/$file"
    fi
done
python3 -B "$here/gpon/guarded.py" verify
