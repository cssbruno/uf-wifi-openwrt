#!/usr/bin/env bash
set -euo pipefail
here=$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)
cd -P "$here/../../work/uf-wifi-build"
export ROOT="$PWD"
export SRC="$ROOT/openwrt-571bfe73483f99db2f062eea13222155ab0ee35c"
export STAGING_DIR="$ROOT/openwrt-toolchain-25.12.6-realtek-rtl838x_gcc-14.3.0_musl.Linux-x86_64/toolchain-mips_24kc_gcc-14.3.0_musl"
export PATH="$STAGING_DIR/bin:/usr/bin:/bin" LC_ALL=C
export ARCH=mips CROSS_COMPILE=mips-openwrt-linux-musl-
export KBUILD_BUILD_USER=openwrt KBUILD_BUILD_HOST=uf-wifi KBUILD_BUILD_VERSION=1
export KBUILD_BUILD_TIMESTAMP='2026-12-18 18:50:15 +0000'
unset PYTHONOPTIMIZE
if [[ ! -d linux-ap ]]; then
    cp -a --reflink=auto linux-6.18.68 linux-ap
fi
cd linux-ap
# Use the original OpenWrt PCIe reset sequence, including on incremental builds.
cp "$ROOT/linux-6.18.68/drivers/pci/controller/pcie-realtek.c" drivers/pci/controller/
cp "$here/../kernel.config" .config
scripts/config --enable CFG80211 --enable MAC80211 --enable MAC80211_DEBUGFS \
  --enable CFG80211_DEBUGFS --enable WLAN_VENDOR_MEDIATEK --enable MT7603E \
  --disable FW_LOADER_USER_HELPER_FALLBACK --enable CFG80211_REQUIRE_SIGNED_REGDB \
  --set-val ZBOOT_LOAD_ADDRESS 0x81000000 --set-str INITRAMFS_SOURCE ../ap.cpio.xz
make olddefconfig
for flag in CFG80211 MAC80211 MT7603E MT76_CORE MAC80211_DEBUGFS PCIE_REALTEK PHY_RTK_PCIEPHY; do
    grep -qx "CONFIG_$flag=y" .config || { echo "Kernel configuration missing $flag" >&2; exit 1; }
done
nice -n 14 make -j"${JOBS:-4}" vmlinuz.bin
