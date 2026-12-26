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
if [[ ! -f ../fast-paths.restore || $(cat ../fast-paths.stamp 2>/dev/null) != "$stamp" ]]; then
    rm -f ../fast-paths.stamp
    touched() { sed -n 's|^+++ b/\([^[:space:]]*\).*|linux-6.18.68/\1|p' "${fast[@]}" | sort -u; }
    created() { sed -n '/^--- \/dev\/null/{n;s|^+++ b/\([^[:space:]]*\).*|linux-6.18.68/\1|p}' "${fast[@]}" | sort -u; }
    # Keep the previous paths until the tree has been restored. Record this
    # pass before patching, so a failed patch can also be undone on retry.
    comm -23 <(touched) <(created) > ../fast-paths.restore.new
    created > ../fast-paths.created.new
    for kind in restore created; do
        file=../fast-paths.$kind
        [[ -f $file ]] || : > "$file"
        sort -u "$file" "$file.new" > "$file.all"
        if grep -Ev '^linux-6\.18\.68/([a-zA-Z0-9_.+-]+/)*[a-zA-Z0-9_.+-]+$' "$file.all" ||
           grep -F '/..' "$file.all"; then exit 1; fi
        sed 's|^|../|' "$file.all" | xargs -r rm -f --
    done
    tar xmf ../../linux-6.18.68.tar.xz -C .. -T ../fast-paths.restore.all
    mv ../fast-paths.restore.new ../fast-paths.restore
    mv ../fast-paths.created.new ../fast-paths.created
    for file in "${fast[@]}"; do patch --batch --fuzz=0 -p1 < "$file"; done
    echo "$stamp" > ../fast-paths.stamp
fi
