# UF-WIFI rev. A · Recovery of the bench unit

The board has a single bootable image. U-Boot loads OpenWrt with LuCI from bank 0. Bank 1 contains no rescue firmware. The reserved area at the end of R1 still holds the identity records. Do not change the selectors to bank 1.

## Accessing LuCI

Connect a direct cable to the LAN, with automatic IPv4, and open [LuCI](https://192.168.58.1/). If DHCP fails, try `192.168.58.2/24` with no gateway. The password is on the PC that generated the image, in `private/UF-WIFI-LuCI.txt`, inside the project. The certificate is self-signed and changes on every reboot. Check the SHA-256 fingerprint with `sha256sum /tmp/uf-luci/cert` on the UART.

## If the system does not boot

Keep the fiber disconnected. Use the bench UART at 115200 8N1, without flow control, and the UF-WIFI's original power supply. Do not power the unit through the UART. During startup, interrupt the U-Boot countdown. Check the following values without writing to flash.

```text
printenv sw_active sw_commit sw_tryactive img0_kernel img1_kernel
iminfo 94080000
```

In the installed configuration, the three selectors are 0, 0 and 2. The addresses are `94080000` and `95030000`. An invalid checksum or a different layout requires diagnosis before any write.

If U-Boot is still available, the [RAM procedure](../../openwrt/README.md) lets you load the verified local image over YMODEM. It does not reinstall the firmware to flash. Do not use sysupgrade, an update through the web panel or files from another revision.

## PC backups

The private directory next to the project contains two 32 MiB copies, each with its own `SHA256SUMS`.

- `stock-v4.0.4` contains the unit's NOR with the original software.
- `antes-do-LuCI` contains the NOR immediately before the LuCI installation. The copy was rebuilt from the unchanged blocks of the backup, the image from that stage, the profile and the board's updated pages. The 128 blocks of 256 KiB were checked against the NOR.

Use `sha256sum -c SHA256SUMS` in the corresponding folder to check the files. They contain private data from this unit. Do not distribute them or use them on another board. A full restore with an external programmer has not been tested.
