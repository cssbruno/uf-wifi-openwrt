# Image sources

Everything that goes into the router image. See [build](../docs/BUILD.md), [install](../docs/INSTALL.md) and [the three images](../docs/develop/IMAGES.md).

| Path | Contents |
| --- | --- |
| [build.sh](build.sh) | Builds and checks an image |
| [fiber_bank.py](fiber_bank.py), [wan.py](wan.py), [router.py](router.py) | One checker per image |
| [bank.py](bank.py), [boot.py](boot.py) | Installer over the serial console |
| [rootfs.py](rootfs.py), [shared.py](shared.py), [packages.py](packages.py) | Files and programs of the image |
| [offline.py](offline.py), [examples/](examples) | Compare saved records on the PC |
| [gpon/](gpon/README.md) | GPON driver, kernel patches and internet client |
| [fiber/](fiber) | Services: laser, devices, firewall, guests, IPv6, updates |
| [panel/](panel), [luci/](luci) | Pages, theme and translation |
| [wan/](wan) | Settings in flash, and the image behind another modem |
| [wifi/](wifi) | Radio files and access point |
| [stack/](stack) | Compiler and OpenWrt programs from source |

[publish.py](publish.py) replaces an image, its device tree and its checksums together, and restores the old set after an interruption.
