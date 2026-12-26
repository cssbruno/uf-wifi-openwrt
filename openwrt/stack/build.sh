#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-only
# Build the compiler and every program of the router images from source, with
# OpenWrt's own build system. Never opens a device. Only --download uses the
# network. The result goes to work/openwrt/out.
set -euo pipefail
umask 022
here=$(cd "$(dirname "$0")" && pwd)
work="$here/../../work/openwrt"
[[ $# == 0 || ( $# == 1 && $1 == --download ) ]] || { echo 'Usage: bash openwrt/stack/build.sh [--download]' >&2; exit 2; }
mkdir -p "$work/dl" "$work/feeds"
work=$(cd "$work" && pwd)
[[ $work != *[[:space:]]* ]] || { echo 'Use a directory without spaces.' >&2; exit 1; }
# OpenWrt 25.12.6 and the feeds of that release. build.sh takes the kernel from
# a newer commit, so the two sources are separate.
rev=64900e756efa667774214f9c6b17c113222e01f7
sum=c80b17d67a75b3a647d82187329bfdbf83b237f895d45b2beae3aad8a73f813a
feeds=('luci https://git.openwrt.org/project/luci.git 75a306df84a020c57a631ef5b4c02ace56d93387'
       'packages https://git.openwrt.org/feed/packages.git 093d551675b1119a06ef224d419905e8d6b2af1a')
# A clean environment. Nothing of the caller's may reach the compilers.
if [[ ${UF_STACK_ENV:-} != 1 ]]; then
    exec env -i UF_STACK_ENV=1 HOME="$HOME" JOBS="${JOBS:-$(nproc)}" LC_ALL=C PATH=/usr/bin:/bin bash "$here/build.sh" "$@"
fi
# Fedora splits these modules from perl. Unpacked copies also do.
if [[ -d $work/host/perl/usr ]]; then
    for dir in "$work"/host/perl/usr/{share,lib64}/perl5{/vendor_perl,}; do PERL5LIB="${PERL5LIB:+$PERL5LIB:}$dir"; done
    export PERL5LIB
fi
for module in FindBin IPC::Cmd File::Compare File::Copy Thread::Queue Time::Piece JSON::PP; do
    perl "-M$module" -e 1 2>/dev/null || {
        echo "Missing the Perl module $module. On Fedora: sudo dnf install perl-FindBin perl-IPC-Cmd perl-File-Compare perl-File-Copy perl-Thread-Queue perl-Time-Piece perl-JSON-PP" >&2
        exit 1
    }
done
if [[ ${1:-} == --download ]]; then
    if [[ ! -f $work/release.tar.gz ]]; then
        curl --fail --location --proto '=https' --retry 2 -o "$work/source.part" "https://codeload.github.com/openwrt/openwrt/tar.gz/$rev"
        mv "$work/source.part" "$work/release.tar.gz"
    fi
    for feed in "${feeds[@]}"; do
        read -r name url commit <<< "$feed"
        if [[ ! -d $work/feeds/$name/.git ]]; then git init -q "$work/feeds/$name"; fi
        git -C "$work/feeds/$name" cat-file -e "$commit^{commit}" 2>/dev/null ||
            git -C "$work/feeds/$name" fetch -q --depth 1 "$url" "$commit"
    done
fi
echo "$sum  $work/release.tar.gz" | sha256sum --check --quiet
# Start again from the original sources when the pins change.
stamp=$(cat "$here/tree.patch" "$here/seed.config" <(printf '%s\n' "$rev" "${feeds[@]}") | sha256sum | cut -c1-16)
if [[ $(cat "$work/tree/.uf-stack" 2>/dev/null) != "$stamp" ]]; then
    if [[ -e $work/tree ]]; then
        echo "The sources changed. Move $work/tree away to build them again." >&2
        exit 1
    fi
    stage=$(mktemp -d "$work/stage.XXXXXXXX")
    trap 'rm -rf -- "$stage"' EXIT
    tar -xf "$work/release.tar.gz" -C "$stage" --strip-components=1
    patch -d "$stage" --batch --fuzz=0 -p1 < "$here/tree.patch"
    # The name that the official build of this release has.
    echo r33311-981c978eff > "$stage/version"
    ln -s "$work/dl" "$stage/dl"
    for feed in "${feeds[@]}"; do
        read -r name url commit <<< "$feed"
        git -C "$work/feeds/$name" checkout -q --detach "$commit"
        echo "src-link $name $work/feeds/$name"
    done > "$stage/feeds.conf"
    echo "$stamp" > "$stage/.uf-stack"
    mv -T "$stage" "$work/tree"
    trap - EXIT
fi
cd "$work/tree"
packages=(luci luci-ssl luci-app-firewall luci-app-attendedsysupgrade luci-app-package-manager owut px5g-mbedtls)
installed="$stamp ${packages[*]}"
if [[ ! -e package/feeds/luci/luci-base || $(cat .uf-feeds 2>/dev/null) != "$installed" ]]; then
    rm -f .uf-feeds
    ./scripts/feeds update -a
    ./scripts/feeds install "${packages[@]}"
    echo "$installed" > .uf-feeds
fi
cp "$here/seed.config" .config
make defconfig
while read -r line; do
    if [[ $line ]]; then grep -Fxq -- "$line" .config || { echo "OpenWrt did not accept: $line" >&2; exit 1; }; fi
done < "$here/seed.config"
if [[ ${1:-} == --download ]]; then make -j8 download; exit 0; fi
nice -n 12 make -j"$JOBS"
# Hand over only what the images take: the root filesystem and the compiler.
mkdir -p "$work/out"
cp bin/targets/malta/be/openwrt-*-malta-be-default-rootfs.tar.gz "$work/out/userspace.tar.gz"
compiler=$(echo staging_dir/toolchain-mips_24kc_gcc-*_musl)
[[ -x $compiler/bin/mips-openwrt-linux-musl-gcc ]]
ln -sfn "../tree/$compiler" "$work/out/toolchain"
echo "Built from source: $work/out"
