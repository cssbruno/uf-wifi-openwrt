# Use the router

For a router with the [image installed](INSTALL.md). Read the [status](STATUS.md) first.

## Open the panel

1. Join the router's Wi-Fi, or connect a cable to any LAN port. The router gives your device an address.
2. Open `https://192.168.58.1`. The certificate is made by the router itself, so the browser warns once.
3. Sign in as `admin`. The password is in `private/installed/UF-WIFI-LuCI.txt` on the PC that built the image. Change it under **System → Password and reset**.

The panel is in English. **System → System → Language and Style** also has Brazilian Portuguese.

## Connect to the provider

1. Open **Network → Internet**. Type what the provider gave you: the VLAN, the GPON password (SLID) and the PPPoE login. Leave the rest empty.
2. If the provider registered the serial number of another modem, set that number and its MAC on **Network → GPON**.
3. Save, and connect the fiber.

The laser is on from power-on. It sends no light until the provider answers. If a step fails, **Internet** says which one and what to do. The router tries again by itself, as often as it takes.

**Status → Connection** has the history of interruptions, a test of each step, and **Download diagnostics** for a report. Read that file before you send it to someone.

## Everyday tasks

| Task | Page |
| --- | --- |
| Name and password of the Wi-Fi, QR code, guests, hours without Wi-Fi, channel | **Network → Wi-Fi** |
| See who is connected, give a fixed address, pause a device or set its hours | **Network → Devices** |
| Open a port to a device at home | **Network → Port forwarding** |
| Floods, scans, UPnP, block lists, approval of new devices | **Network → Security** |
| Name servers | **Network → Devices** |
| Names at home, ads, encrypted DNS | **Network → Names and ads** |
| Smart home, television, second internet, codes for guests | **Network → Networks** |
| Reach the home from outside, or send a device through a VPN | **Network → VPN** |
| Who uses how much, and the monthly limit | **Status → Usage** |
| Measure the speed, or keep calls smooth | **Network → Speed** |
| Turn the front lights off, or choose what each one shows | **System → Lights** |
| Turn on IPv6 | **Network → Internet** |
| Install a program | **System → Software** |
| Save, restore or undo the settings | **System → Backup** |
| Install a new version | **System → Update** |
| Restart now or on some days | **System → Restart** |

The [feature pages](README.md#features) explain what each choice does and where it stops.

## If something goes wrong

- **Forgot the panel password** — Run `uf-settings erase` and `reboot` on the serial console. This erases everything saved.
- **No Wi-Fi** — Use a LAN cable. **Hours without Wi-Fi** may have turned it off.
- **The router does not start** — See [recovery](bench/RECOVERY.md).
- **What is happening right now** — The [console commands](develop/CONSOLE.md) read the state of the router. The [GPON guide](driver/READINGS.md) explains the fields.
