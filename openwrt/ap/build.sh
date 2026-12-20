#!/usr/bin/env bash
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
cd -P "$here/../../work/uf-wifi-build"
export ROOT="$PWD" UF_VARIANT=ap LC_ALL=C
unset PYTHONOPTIMIZE
export UF_COMPACT=0
variant=()
if [[ ${1:-} == --compact ]]; then
    export UF_COMPACT=1
    variant=(--compact)
    shift
fi
sha256sum -c "$here/../sources.sha256"
if [[ ! -f mt76.tar.zst && ${1:-} == --download ]]; then
    curl -fSL --proto '=https' --retry 2 https://sources.openwrt.org/mt76-2026.12.17~8ff5a5a1.tar.zst -o mt76.tar.zst.part
    mv mt76.tar.zst.part mt76.tar.zst
fi
echo '0d3830403a1e03c10671eedf0cce4ad17f71132f69377de5bc839f2c2fea5e21  mt76.tar.zst' | sha256sum -c -
mkdir -p radio
tar xf mt76.tar.zst -C radio --strip-components=2 mt76-2026.12.17~8ff5a5a1/firmware/mt7603_e{1,2}.bin
for f in regulatory.db regulatory.db.p7s; do
    if [[ ! -f radio/$f ]]; then cp "/lib/firmware/$f" radio/; fi
done
sha256sum -c "$here/radio.sha256"
export STAGING_DIR="$ROOT/openwrt-toolchain-25.12.6-realtek-rtl838x_gcc-14.3.0_musl.Linux-x86_64/toolchain-mips_24kc_gcc-14.3.0_musl"
"$STAGING_DIR/bin/mips-openwrt-linux-musl-gcc" -Os -Wall -Wextra -s -o phy-status "$here/phy-status.c"
python3 "$here/../ramfs.py"
./gen_init_cpio -t 1797619815 ap.list | xz --check=crc32 --lzma2=dict=1MiB -c > ap.cpio.xz
source "$here/kernel.sh"
cd "$ROOT"
cpp -nostdinc -undef -x assembler-with-cpp -D__DTS__ -I "$SRC/target/linux/realtek/dts" \
    -I linux-ap/include "$here/uf-wifi-ap.dts" > ap.dts
linux-ap/scripts/dtc/dtc -I dts -O dtb -o ap.dtb ap.dts
python3 -B "$here/image.py" build "${variant[@]}"
