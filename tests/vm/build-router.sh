#!/usr/bin/env bash
# Diskless QEMU Malta guest for the big-endian userspace and netfilter ABI.
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
root=$(cd "$here/../.." && pwd)
base="$root/work/uf-wifi-build"
cd "$base"
grep '  linux-6.18.68.tar.xz$' "$root/openwrt/sources.sha256" | sha256sum -c -
# The compiler that stack/build.sh built from source, as in the images.
STAGING_DIR=$(cd ../openwrt/out/toolchain && pwd -P)
export STAGING_DIR
export PATH="$STAGING_DIR/bin:$PATH" ARCH=mips CROSS_COMPILE=mips-openwrt-linux-musl-
export KBUILD_BUILD_USER=openwrt KBUILD_BUILD_HOST=uf-wifi KBUILD_BUILD_VERSION=1
export KBUILD_BUILD_TIMESTAMP='2026-12-18 18:50:15 +0000'
mkdir -p router-vm
cd router-vm
. "$root/openwrt/extract.sh"
extract_tree ../linux-6.18.68.tar.xz linux-6.18.68
cd linux-6.18.68
. "$here/fast-paths.sh"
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
CONFIG_COMPAT_32BIT_TIME=y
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
CONFIG_NETFILTER_INGRESS=y
CONFIG_NF_TABLES=y
CONFIG_NF_TABLES_IPV4=y
CONFIG_NF_CONNTRACK=y
CONFIG_NF_NAT=y
CONFIG_NFT_CT=y
CONFIG_NFT_NAT=y
CONFIG_NFT_MASQ=y
CONFIG_NF_FLOW_TABLE=y
CONFIG_NF_FLOW_TABLE_INET=y
CONFIG_NFT_FLOW_OFFLOAD=y
CONFIG_VETH=y
CONFIG_PPP=y
CONFIG_PPPOE=y
CONFIG_CC_OPTIMIZE_FOR_SIZE=y
EOF
# Four logical CPUs like the board, for the placement of the packet work.
cat >> ../malta.config <<'EOF'
CONFIG_SMP=y
CONFIG_MIPS_MT_SMP=y
CONFIG_NR_CPUS=4
CONFIG_SCHED_SMT=y
CONFIG_RPS=y
EOF
make -s KCONFIG_ALLCONFIG=../malta.config allnoconfig
while read -r option; do grep -Fqx "$option" .config || { echo "Missing $option"; exit 1; }; done < ../malta.config
nice -n 12 make -s -j"${JOBS:-6}" vmlinux
"${CROSS_COMPILE}gcc" -std=c11 -Os -Wall -Wextra -Werror -static -s -o ../pppoe-peer "$here/test_pppoe_peer.c"
"${CROSS_COMPILE}gcc" -std=c11 -Os -Wall -Wextra -Werror -static -s -o ../flow-peer "$here/test_flow_peer.c"
if [[ ${1:-} == --kernel ]]; then exit 0; fi
python3 -B "$here/test_router_vm.py"
python3 -B "$here/test_pppoe_vm.py"
python3 -B "$here/test_flows_vm.py"
python3 -B "$here/test_pppoe_faults_vm.py"
