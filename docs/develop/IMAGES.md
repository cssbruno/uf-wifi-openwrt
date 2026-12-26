# Images

[build.sh](../../openwrt/build.sh) makes three. They share the kernel sources, the driver and the programs.

| Option | Folder below `work/uf-wifi-build/` | Use |
| --- | --- | --- |
| none, or `--fiber-bank` | `fiber-bank` | **The router.** The only one with the laser |
| `--wan` | `wan` | A router behind another modem |
| `--router` | `router` | The base of both, only for [tests on the PC](EMULATION.md). It cannot be installed |

Every checker proves its image: header, kernel options, device tree, files and programs. The `--wan` and `--router` builds fail if any part of the laser is in them.

## Router behind another modem

PPPoE runs on **LAN4**, behind a modem in bridge mode. The fiber side only receives and never registers.

```sh
bash openwrt/build.sh --wan
python3 -B openwrt/wan.py --install
```

- **LAN4** leaves the LAN and carries only the PPPoE session, untagged or on one VLAN.
- **Flash** — Linux sees 64 KiB of bank 1, read only, and two blocks for the settings. [uf-settings](../../openwrt/wan/uf-settings.c) writes them in turn, so a power cut keeps the last values.
- **Settings** apply at once if the driver is idle, otherwise at the next power-on. They are not encrypted.
- **Private data** — The image contains the Wi-Fi password. Never publish it.

`python3 -B openwrt/wan.py --remove` selects bank 0 and erases bank 1 and the settings. [test_wan_vm.py](../../tests/vm/test_wan_vm.py) starts the image on a virtual board, without the real switch, radio or flash controller.
