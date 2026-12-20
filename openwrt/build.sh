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
case ${1:-} in
    --download)
        fetch openwrt-source.tar.gz "https://codeload.github.com/openwrt/openwrt/tar.gz/$rev"
        fetch "$kernel.tar.xz" "https://cdn.kernel.org/pub/linux/kernel/v6.x/$kernel.tar.xz"
        fetch toolchain.tar.zst "$base/realtek/rtl838x/$sdk.tar.zst"
        fetch userspace.tar.gz "$base/malta/be/openwrt-25.12.6-malta-be-default-rootfs.tar.gz"
        ;;
    '') ;;
    *) echo 'Usage: bash openwrt/build.sh [--download]' >&2; exit 2 ;;
esac
sha256sum --check "$here/sources.sha256"
if [[ ! -d $SRC ]]; then tar -xf openwrt-source.tar.gz; fi
if [[ ! -d $sdk ]]; then tar -xf toolchain.tar.zst; fi
if [[ ! -d $kernel ]]; then
    stage=$(mktemp -d "$ROOT/kernel.XXXXXXXX")
    tar -xf "$kernel.tar.xz" -C "$stage"
    for layer in generic/files realtek/files realtek/files-6.18; do
        dir="$SRC/target/linux/$layer"
        if [[ -d $dir ]]; then cp -a "$dir/." "$stage/$kernel/"; fi
    done
    for layer in generic/backport-6.18 generic/pending-6.18 generic/hack-6.18 realtek/patches-6.18; do
        "$SRC/scripts/patch-kernel.sh" "$stage/$kernel" "$SRC/target/linux/$layer"
    done > patch.log
    mv "$stage/$kernel" "$kernel"
    rmdir "$stage"
fi

cc -O2 -o gen_init_cpio "$kernel/usr/gen_init_cpio.c"
python3 "$here/ramfs.py"
./gen_init_cpio -t 1797619815 initramfs.list | xz --check=crc32 --lzma2=dict=1MiB -c > ram.cpio.xz
cp "$here/kernel.config" "$kernel/.config"
make -C "$kernel" olddefconfig
nice -n 12 make -C "$kernel" -j"${JOBS:-3}" vmlinux
cpp -nostdinc -undef -x assembler-with-cpp -D__DTS__ \
    -I "$SRC/target/linux/realtek/dts" -I "$kernel/include" \
    "$here/rtl9607_ubnt_uf-wifi.dts" > uf.dts
mkdir -p candidate
"$kernel/scripts/dtc/dtc" -I dts -O dtb -o candidate/UF-WIFI.dtb uf.dts
export UF_OUTPUT="$ROOT/candidate"
python3 "$here/pack.py"
python3 "$here/verify.py" "$UF_OUTPUT"
cp candidate/{UF-WIFI-RAM-ONLY.uImage,UF-WIFI.dtb,SHA256SUMS} "$here/"
