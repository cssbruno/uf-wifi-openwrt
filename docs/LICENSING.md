# Licensing

This project is distributed under the **GNU General Public License, version 2 only** (`GPL-2.0-only`). The full text is in [LICENSE](../LICENSE).

Every file in this repository uses that license, including scripts, documentation and test data. The only exception is [LICENSE.mt7603](../openwrt/wifi/LICENSE.mt7603), MediaTek's own notice for the radio firmware used in the build.

One file adapts code from [odi-oss](https://github.com/AndreZiviani/odi-oss), copyright 2026 Andre Ziviani, offered under `GPL-2.0-or-later`. This project uses it under version 2. The [AES key exchange](../openwrt/gpon/rtl9607c_keys.h) keeps the notice in its header, and [Related projects](RELATED-PROJECTS.md) lists what came from it.

The board device tree includes OpenWrt's `rtl960x.dtsi`, which is offered under `GPL-2.0-or-later OR MIT`. This project uses it under the GPL.

## Third-party components

The build downloads the Linux kernel, OpenWrt packages, LuCI and other sources. Each keeps its own license. The MediaTek firmware is proprietary and may only be redistributed in binary form under its notice. This repository does not include it.

A built image contains all of these components. Before giving an image to someone else, check the terms of each one. For the GPL parts, that includes providing the corresponding source.

This is an independent project, not affiliated with Ubiquiti, Realtek, MediaTek or OpenWrt. Product names belong to their owners.
