#!/usr/bin/env bash
# Build ubusd from the exact OpenWrt 25.12.6 sources with pre-5.6 kernel support.
set -euo pipefail
cd "$(dirname "$0")/../.."
sdk=( "$PWD"/work/uf-wifi-build/openwrt-toolchain-25.12.6-realtek-rtl838x*/toolchain-mips_24kc_gcc-14.3.0_musl )
export STAGING_DIR="${sdk[0]}"
cd work/hybrid
if [[ ${1:-} == --download ]]; then
    curl --proto '=https' -fsSL 'https://sources.openwrt.org/json-c-0.18-nodoc.tar.gz' -o json-c-0.18-nodoc.tar.gz
    curl --proto '=https' -fsSL 'https://sources.openwrt.org/ubus-2026.06.28~24864e78.tar.zst' -o ubus.tar.zst
    curl --proto '=https' -fsSL 'https://sources.openwrt.org/libubox-2026.06.19~7dd12784.tar.zst' -o libubox.tar.zst
fi
sha256sum --check <<'HASH'
602cdefc1d2aab8318fc0814b7ce7d59e72514d4276ca3eff92f35f86cf1c160  json-c-0.18-nodoc.tar.gz
82f1a83069c0636722fc1c57d567a21f8b14d14904c8bf10059d2a467edd2a10  libubox.tar.zst
33072c12e6d9a1fd59e3774f029575df61393b5a465486726609ff59314b8a84  ubus.tar.zst
75a54f56931936fafe0763f653f014a57ff49cefb47b5be1258e0cf9fae88ff9  ../uf-wifi-build/userspace.tar.gz
HASH
mkdir -p src/ubus src/libubox libs
for p in ubus libubox; do
    tar xf "$p.tar.zst" --strip-components=1 -C "src/$p"
done
mkdir -p src/json-c
tar xf json-c-0.18-nodoc.tar.gz --strip-components=1 -C src/json-c
cc="$STAGING_DIR/bin/mips-openwrt-linux-musl-gcc"
cmake -S src/json-c -B json-build -G Ninja -DCMAKE_POLICY_VERSION_MINIMUM=3.5 -DCMAKE_SYSTEM_NAME=Linux -DCMAKE_SYSTEM_PROCESSOR=mips \
    -DCMAKE_C_COMPILER="$cc" -DBUILD_SHARED_LIBS=OFF -DBUILD_STATIC_LIBS=ON -DBUILD_TESTING=OFF \
    -DCMAKE_C_FLAGS='-Os -fPIC -ffunction-sections -fdata-sections' -DCMAKE_BUILD_TYPE=MinSizeRel
cmake --build json-build --target json-c --parallel 3
# Use the standard blocking getrandom interface for IDs on Linux 3.18.
# No PRNG substitutions and no modifications to the ACL or peer checks.
python3 - <<'PY'
from pathlib import Path
p=Path("src/ubus/ubusd_id.c")
s=p.read_text()
first=s.index('/*',s.index('static ssize_t read_random'))
last=s.index('#else',first)
assert 'return getrandom(buf, len, GRND_INSECURE);' in s[first:last]
p.write_text(s[:first]+'/* Linux 3.18: wait for the kernel RNG. */\n\treturn getrandom(buf, len, 0);\n'+s[last:])
PY
"$STAGING_DIR/bin/mips-openwrt-linux-musl-gcc" -s -Os -Wall -Wextra -Wno-unused-parameter \
    -fstack-protector-strong -fPIE -pie -Wl,-z,relro,-z,now -Isrc -Isrc/json-c -Ijson-build -ffunction-sections -fdata-sections -Wl,--gc-sections \
    -DUBUS_UNIX_SOCKET='"/run/bus"' -DUBUS_MAX_MSGLEN=1048576 \
    src/ubus/ubusd{,_proto,_id,_obj,_event,_acl,_monitor,_main}.c \
    src/libubox/{avl,avl-cmp,blob,blobmsg,blobmsg_json,uloop,usock,ustream,ustream-fd,vlist,utils,safe_list,kvlist,ulog,udebug,udebug-remote}.c json-build/libjson-c.a -lm -o ubusd
