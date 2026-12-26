# Sourced in the kernel tree of a virtual board. Give it the flow table of the
# images: OpenWrt's changes to it and the faster paths, except for the code of
# the switch, which these boards lack. The original 6.18 also takes a connection
# whose way back is unknown, and then drops every answer: a device that slept
# until the router forgot its MAC address would stay without internet. Start
# again from the original files when a patch has changed.
rev=$(sed -n 's/^rev=//p' "$root/openwrt/build.sh")
wrt="../../openwrt-$rev/target/linux/generic"
fast=("$wrt"/backport-6.18/706-0[123]-*.patch "$wrt"/pending-6.18/700-netfilter-nft_flow_offload-*.patch
      "$wrt"/pending-6.18/708-netfilter-flowtable-{carry,tear}-*.patch)
for name in memcmp memmove conntrack flowtable fastpath passing cache-lines; do fast+=("$root/openwrt/gpon/$name.patch"); done
fast+=("${more[@]}")		# What one board alone needs
stamp=$(cat "${fast[@]}" | sha256sum)
if [[ $(cat ../fast-paths.stamp 2>/dev/null) != "$stamp" ]]; then
    rm -f ../fast-paths.stamp
    touched() { sed -n 's|^+++ b/\([^[:space:]]*\).*|linux-6.18.68/\1|p' "${fast[@]}" | sort -u; }
    created() { sed -n '/^--- \/dev\/null/{n;s|^+++ b/\([^[:space:]]*\).*|linux-6.18.68/\1|p}' "${fast[@]}" | sort -u; }
    touched | sed 's|^|../|' | xargs rm -f
    comm -23 <(touched) <(created) | xargs tar xmf ../../linux-6.18.68.tar.xz -C ..
    for file in "${fast[@]}"; do patch --batch --fuzz=0 -p1 < "$file"; done
    echo "$stamp" > ../fast-paths.stamp
fi
