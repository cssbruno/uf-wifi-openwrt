#!/usr/bin/env bash
# Diskless QEMU Malta guest for the big-endian userspace and netfilter ABI.
set -euo pipefail
here=$(cd "$(dirname "$0")/../openwrt" && pwd)
base="$here/../work/uf-wifi-build"
cd "$base"
grep '  linux-6.18.68.tar.xz$' "$here/sources.sha256" | sha256sum -c -
sdk=openwrt-toolchain-25.12.6-realtek-rtl838x_gcc-14.3.0_musl.Linux-x86_64
export STAGING_DIR="$PWD/$sdk/toolchain-mips_24kc_gcc-14.3.0_musl"
export PATH="$STAGING_DIR/bin:$PATH" ARCH=mips CROSS_COMPILE=mips-openwrt-linux-musl-
export KBUILD_BUILD_USER=openwrt KBUILD_BUILD_HOST=uf-wifi KBUILD_BUILD_VERSION=1
export KBUILD_BUILD_TIMESTAMP='2026-12-18 18:50:15 +0000'
mkdir -p router-vm
cd router-vm
if [[ ! -d linux-6.18.68 ]]; then
    tar xf ../linux-6.18.68.tar.xz
fi
cd linux-6.18.68
cat > ../malta.config <<'EOF'
CONFIG_MIPS_MALTA=y
CONFIG_POWER_RESET=y
CONFIG_POWER_RESET_SYSCON=y
CONFIG_CPU_BIG_ENDIAN=y
CONFIG_CPU_MIPS32_R2=y
CONFIG_32BIT=y
CONFIG_BLK_DEV_INITRD=y
CONFIG_RD_GZIP=y
CONFIG_PRINTK=y
CONFIG_TTY=y
CONFIG_SERIAL_8250=y
CONFIG_SERIAL_8250_CONSOLE=y
CONFIG_DEVTMPFS=y
CONFIG_BINFMT_ELF=y
CONFIG_BINFMT_SCRIPT=y
CONFIG_FUTEX=y
CONFIG_EPOLL=y
CONFIG_SIGNALFD=y
CONFIG_TIMERFD=y
CONFIG_EVENTFD=y
CONFIG_POSIX_TIMERS=y
CONFIG_FILE_LOCKING=y
CONFIG_SYSCTL=y
CONFIG_PROC_FS=y
CONFIG_PROC_SYSCTL=y
CONFIG_SYSFS=y
CONFIG_SHMEM=y
CONFIG_TMPFS=y
CONFIG_INOTIFY_USER=y
CONFIG_NET=y
CONFIG_INET=y
CONFIG_PACKET=y
CONFIG_UNIX=y
CONFIG_NETDEVICES=y
CONFIG_NET_CORE=y
CONFIG_DUMMY=y
CONFIG_BRIDGE=y
CONFIG_VLAN_8021Q=y
CONFIG_NETFILTER=y
CONFIG_NETFILTER_ADVANCED=y
CONFIG_NF_TABLES=y
CONFIG_NF_TABLES_IPV4=y
CONFIG_NF_CONNTRACK=y
CONFIG_NF_NAT=y
CONFIG_NFT_CT=y
CONFIG_NFT_NAT=y
CONFIG_NFT_MASQ=y
CONFIG_CC_OPTIMIZE_FOR_SIZE=y
EOF
make -s KCONFIG_ALLCONFIG=../malta.config allnoconfig
while read -r option; do grep -Fqx "$option" .config || { echo "Missing $option"; exit 1; }; done < ../malta.config
nice -n 12 make -s -j"${JOBS:-6}" vmlinux
python3 -B "$here/test_router_vm.py"
