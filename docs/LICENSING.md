# Licensing

This project is distributed under the **GNU General Public License, version 2 only** (`GPL-2.0-only`). The full text is in [LICENSE](../LICENSE).

An SPDX identifier in a file takes precedence. Files without one, including scripts, documentation and test data, use `GPL-2.0-only`.

| Files | License |
| --- | --- |
| Everything not listed below | `GPL-2.0-only` |
| [uf-wifi.dts](../openwrt/uf-wifi.dts) | `GPL-2.0-or-later OR MIT` |
| [phy-status.c](../openwrt/wifi/phy-status.c) | `MIT`, see [LICENSES/MIT.txt](../LICENSES/MIT.txt) |
| [LICENSE.mt7603](../openwrt/wifi/LICENSE.mt7603) | MediaTek's notice for the radio firmware used in the build |

## Third-party components

The build downloads the Linux kernel, OpenWrt packages, LuCI and other sources. Each keeps its own license. The MediaTek firmware is proprietary and may only be redistributed in binary form under its notice. This repository does not include it.

A built image contains all of these components. Before giving an image to someone else, check the terms of each one. For the GPL parts, that includes providing the corresponding source.

This is an independent project, not affiliated with Ubiquiti, Realtek, MediaTek or OpenWrt. Product names belong to their owners.
