# UF-WIFI rev. A · Recovery

For a router that does not start or that nobody can open. **Keep the fiber disconnected.**

The flash has two banks. Bank 1 holds the router image. Bank 0 holds the earlier OpenWrt of this unit, `9c457380`, which no tool of this project writes. The boot loader and the unit's own records are out of reach for Linux.

## Accessing LuCI

Connect a cable to the LAN with automatic IPv4 and open [LuCI](https://192.168.58.1/). If the router gives no address, set `192.168.58.2/24` by hand, without a gateway. The password is on the PC that built the image, in `private/installed/UF-WIFI-LuCI.txt`, unless you changed it on the panel.

The certificate is self-signed. To check it, compare its SHA-256 fingerprint in the browser with `sha256sum /tmp/uf-luci/cert` on the serial console.

If the panel opens but the password is lost, run `uf-settings erase` and `reboot` on the serial console. This erases everything saved.

## If the router does not start

Use the serial console at 115200 8N1, without flow control, and the original power supply. Do not power the unit through the serial adapter.

1. **Install the image again.** From the repository root, with the terminal closed:

   ```sh
   python3 -B openwrt/fiber_bank.py --install
   ```

   It can resume an interrupted installation or update. The saved settings stay.
2. **Or go back to bank 0.** This also erases bank 1 and the saved settings:

   ```sh
   python3 -B openwrt/fiber_bank.py --remove
   ```

Both read the boot loader, its options and bank 0 first, and stop without writing if something differs. Then the unit needs a diagnosis before any write.

LuCI now writes and verifies a second marker in the last 64 KiB of bank 1 before erasing the first sector. The installer recognizes either complete marker, including its erased padding. If power fails while the last sector is being prepared, the original header is still present. For an image that extends into that sector, the installer requires U-Boot to validate the header and checks the image length, addresses, type and exact fiber name before accepting a failed data check.

At the end of a restoration the installer can compare the remaining copy directly with bank 0. An older LuCI writer has only the first marker. If power failed before that marker was complete, recovery may still need the previous build in `work/uf-wifi-build/older/` or the installer's saved block list. Unrecognized contents stop the operation.

The installer saves the boot choice before writing, even if the U-Boot prompt already shows that choice. A failed save can leave the prompt showing a value that will disappear at the next power cycle.

To look without writing, stop the U-Boot countdown and compare:

```text
printenv sw_active sw_commit sw_tryactive img0_kernel img1_kernel
iminfo 94080000
iminfo 95030000
```

`94080000` is bank 0 and `95030000` is bank 1. `sw_commit` is the bank that starts: 1 with the router image, 0 after `--remove`. `sw_tryactive` is 2.

After three starts that did not finish, the router leaves the [programs and files](../features/STORAGE.md) of the owner out once, and every page says so. This needs no console.

Do not use sysupgrade, the TFTP recovery of the original firmware or files from another revision.

## PC backups

The private directory next to the project contains two 32 MiB copies, each with its own `SHA256SUMS`.

- `stock-v4.0.4` contains the unit's NOR with the original software.
- `antes-do-LuCI` contains the NOR immediately before the LuCI installation. The copy was rebuilt from the unchanged blocks of the backup, the image from that stage, the profile and the board's updated pages. The 128 blocks of 256 KiB were checked against the NOR.

Use `sha256sum -c SHA256SUMS` in the corresponding folder to check the files. They contain private data from this unit. Do not distribute them or use them on another board. A full restore with an external programmer has not been tested.
