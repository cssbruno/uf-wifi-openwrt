# Install

The router has two flash banks. This image goes to bank 1. **Bank 0 is never written**, so you can always go back.

The [installer](../openwrt/bank.py) knows only the one board of this project: its boot loader, boot options and bank 0. It refuses any other unit before it writes.

## First installation

1. Disconnect the fiber, cap the optical connectors and use the original power supply. The firmware automatically requests laser startup. Never look into the fiber or port. See the [UF-WIFI safety instructions](https://dl.ui.com/qsg/UF-WIFI/UF-WIFI_EN.html).
2. Connect the serial console: 115200 baud, 8N1, no flow control. Never power the board from the adapter.
3. Install `fuser` and `sb` (from lrzsz). Set `UF_SERIAL` to the adapter's path below `/dev/serial/by-id/`, and close other terminals that use it.
4. Connect an active Ethernet device to LAN1. Leave it connected through the restart so the router can [confirm reception](bench/READINGS.md#shared-gmac-rings) before GPON startup.
5. Run the command, and turn the router on when it asks.

```sh
python3 -B openwrt/fiber_bank.py --install
```

It takes some minutes. It accepts only a blank bank 1 or an image of this project there, reads everything back and selects bank 1 last. If the transfer fails, the old image still starts.

Next: [use the router](USAGE.md).

## Later

| Task | How |
| --- | --- |
| Install a new version | **System → Update** on the [panel](features/UPDATE.md) |
| Replace a version that does not start | The same `--install` command. The saved data stay |
| Go back to bank 0, with the serial cable | `python3 -B openwrt/fiber_bank.py --remove` |
| Go back to bank 0, without it | [Send its image on the panel](#back-to-bank-0-without-the-cable) |

`--remove` erases bank 1 and the settings, but not the [programs and files](features/STORAGE.md) that you added. To erase those too, use **Erase everything** on the panel first.

If the router does not start, see [recovery](bench/RECOVERY.md). For a plain terminal, install pySerial and run `python3 scripts/console.py`. Leave it with Ctrl+] before you start the installer.

## Back to bank 0 without the cable

The page **System → Update** also takes the exact image that is in bank 0: 4,110,823 bytes, checksum `9c457380`. It writes that image to bank 1 in place of this one, and the router then works as before the installation.

**There is no way back without the serial cable.** That image has no update page. Your settings stay in flash, but it does not use them.

## What Linux can write

Only the settings, the space for programs and files, and bank 1 during an update. The boot loader, bank 0 and the unit's own records are out of reach. The flash driver starts only after the switch driver, which reads those records first. This order was tested on the virtual board, not on the real one.
