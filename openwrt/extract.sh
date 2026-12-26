# SPDX-License-Identifier: GPL-2.0-only
# Source from a build directory. Only a completely extracted tree is reusable.
extract_tree() (
    set -e
    [[ ! -d $2 ]] || exit 0
    stage=$(mktemp -d .unpack.XXXXXXXX)
    trap 'rm -rf -- "$stage"' EXIT
    tar -xf "$1" -C "$stage"
    mv -T -- "$stage/$2" "$2"
)
