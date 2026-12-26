#!/usr/bin/env bash
# Start the packaged WAN image, or with --fiber the fiber image for bank 1, on a QEMU Malta board with a small flash file.
# The image, its start-up, panel, settings tool and PPPoE client are the real
# ones. Only the kernel, the radio, the GPON files and the provider are simulated.
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
root=$(cd "$here/../.." && pwd)
base="$root/work/uf-wifi-build"
export UF_QEMU_SYSTEM_MIPS="${UF_QEMU_SYSTEM_MIPS:-$(cd "$root/work/emulation" && pwd)/usr/bin/qemu-system-mips}"
cd "$base"
grep '  linux-6.18.68.tar.xz$' "$root/openwrt/sources.sha256" | sha256sum -c -
# The compiler that stack/build.sh built from source, as in the images.
STAGING_DIR=$(cd ../openwrt/out/toolchain && pwd -P)
export STAGING_DIR
export PATH="$STAGING_DIR/bin:$PATH" ARCH=mips CROSS_COMPILE=mips-openwrt-linux-musl-
export KBUILD_BUILD_USER=openwrt KBUILD_BUILD_HOST=uf-wifi KBUILD_BUILD_VERSION=1
export KBUILD_BUILD_TIMESTAMP='2026-12-18 18:50:15 +0000'
mkdir -p wan-vm
cd wan-vm
. "$root/openwrt/extract.sh"
extract_tree ../linux-6.18.68.tar.xz linux-6.18.68
sed -n "/^cat > ..\/malta.config/,/^EOF/p" "$here/build-router.sh" | sed '1d;$d' > malta.config
cat >> malta.config <<'EOF'
CONFIG_PCI=y
CONFIG_ETHERNET=y
CONFIG_NET_VENDOR_AMD=y
CONFIG_PCNET32=y
CONFIG_MTD=y
CONFIG_MTD_CMDLINE_PARTS=y
CONFIG_MTD_CFI=y
CONFIG_MTD_CFI_INTELEXT=y
CONFIG_MTD_PHYSMAP=y
CONFIG_MTD_PHYSMAP_OF=y
CONFIG_DEBUG_FS=y
CONFIG_IPV6=y
CONFIG_NF_TABLES_IPV6=y
CONFIG_NF_TABLES_BRIDGE=y
CONFIG_NFT_LIMIT=y
CONFIG_WIREGUARD=y
CONFIG_NAMESPACES=y
CONFIG_NET_NS=y
CONFIG_IP_ADVANCED_ROUTER=y
CONFIG_IP_MULTIPLE_TABLES=y
CONFIG_NETFILTER_INGRESS=y
CONFIG_NETFILTER_EGRESS=y
CONFIG_NF_TABLES_NETDEV=y
CONFIG_NF_DUP_NETDEV=y
CONFIG_NFT_FWD_NETDEV=y
CONFIG_NFT_BRIDGE_META=y
CONFIG_NET_SCHED=y
CONFIG_NET_SCH_CAKE=y
CONFIG_IFB=y
CONFIG_SYN_COOKIES=y
CONFIG_NF_CONNTRACK_FTP=y
CONFIG_NF_CONNTRACK_TFTP=y
CONFIG_NF_CONNTRACK_PPTP=y
CONFIG_MULTIUSER=y
CONFIG_BRIDGE_IGMP_SNOOPING=y
CONFIG_BRIDGE_VLAN_FILTERING=y
CONFIG_ETHTOOL_NETLINK=y
CONFIG_NET_SWITCHDEV=y
CONFIG_WIRELESS=y
CONFIG_CFG80211=y
CONFIG_MAC80211=y
CONFIG_WLAN=y
CONFIG_MAC80211_HWSIM=y
CONFIG_FW_LOADER=y
CONFIG_MISC_FILESYSTEMS=y
CONFIG_OVERLAY_FS=y
CONFIG_JFFS2_FS=y
CONFIG_JFFS2_SUMMARY=y
CONFIG_JFFS2_FS_XATTR=y
CONFIG_JFFS2_COMPRESSION_OPTIONS=y
CONFIG_JFFS2_LZMA=y
CONFIG_JFFS2_RTIME=y
CONFIG_JFFS2_CMODE_PRIORITY=y
EOF
cd linux-6.18.68
# The file system in flash with OpenWrt's changes, as in the images.
wrt=$(echo ../../openwrt-"$(sed -n 's/^rev=//p' "$root/openwrt/build.sh")"/target/linux/generic/pending-6.18)
more=("$wrt"/{140,141,142,530,532}-*jffs2*.patch)
. "$here/fast-paths.sh"
# QEMU's flash refuses a buffer of one single word. Write all of them alone.
sed -i 's|^#define FORCE_WORD_WRITE 0$|#define FORCE_WORD_WRITE 1|' drivers/mtd/chips/cfi_cmdset_0001.c
grep -q '^#define FORCE_WORD_WRITE 1$' drivers/mtd/chips/cfi_cmdset_0001.c
make -s KCONFIG_ALLCONFIG=../malta.config allnoconfig
while read -r option; do grep -Fqx "$option" .config || { echo "Missing $option"; exit 1; }; done < ../malta.config
nice -n 12 make -s -j"${JOBS:-6}" vmlinux
"${CROSS_COMPILE}gcc" -std=c11 -Os -Wall -Wextra -Werror -static -s -o ../pppoe-peer "$here/test_pppoe_peer.c"
"${CROSS_COMPILE}gcc" -std=c11 -D_GNU_SOURCE -Os -Wall -Wextra -Werror -static -s -o ../station "$here/test_station_peer.c"
"${CROSS_COMPILE}gcc" -std=c11 -D_GNU_SOURCE -Os -Wall -Wextra -Werror -static -s -o ../apart "$here/test_apart.c"
if [[ ${1:-} == --kernel ]]; then exit 0; fi
if [[ ${1:-} == --fiber ]]; then exec python3 -B "$here/test_fiber_bank_vm.py"; fi
python3 -B "$here/test_wan_vm.py"
