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

The router requests laser startup automatically. Keep unused optical connectors capped and never look into them. See the [UF-WIFI safety instructions](https://dl.ui.com/qsg/UF-WIFI/UF-WIFI_EN.html).

If **Internet** says it is waiting for an Ethernet frame, connect a computer to a LAN port and open the panel over that cable. On the [tested board](bench/RESULTS.md#gmac-ring-1-reception-6c38ae90), the driver needs to receive one valid wired frame after each Ethernet start. A Wi-Fi connection alone cannot complete this check. The router retries automatically.

**Status → Connection** shows where setup stopped. The **Diagnostics** shortcut opens the connection test and **Download diagnostics**. Read that file before you send it to someone.

For a fiber test, use **Network → GPON → Download fiber logs**. Save `uf-wifi-gpon.txt` before restarting. It includes the GPON readings, recent fiber events and selected messages from the driver. The history stays in RAM and repeated events share one line with a count. A download leaves the connection and settings alone. See [how to interpret the report](features/INTERNET.md#fiber-logs).

## Everyday tasks

| Task | Page |
| --- | --- |
| Name and password of the Wi-Fi, QR code, guests, hours without Wi-Fi, channel | **Network → Wi-Fi** |
| Find a device by name, IP or MAC address, give it a fixed address, pause it or set its hours | **Network → Devices** |
| Open a port to a device at home | **Network → Port forwarding** |
| Floods, scans, UPnP, block lists, approval of new devices | **Network → Security** |
| Name servers | **Network → Devices** |
| Names at home, ads, encrypted DNS | **Network → Names and ads** |
| Assign LAN ports to the home network, smart devices, provider TV or backup internet | **Network → Networks** |
| Create guest access codes | **Network → Networks** |
| Reach the home from outside, or send a device through a VPN | **Network → VPN** |
| Who uses how much, and the monthly limit | **Status → Usage** |
| Measure the speed, or keep calls smooth | **Network → Speed** |
| Preview the blink speed, turn the front lights off or choose what each one shows | **System → Lights** |
| Turn on IPv6 | **Network → Internet** |
| Install a program | **System → Software** |
| Save, restore or undo the settings | **System → Backup** |
| Install a new version | **System → Update** |
| Restart now or on some days | **System → Restart** |

In **Devices**, press Escape in the search box to clear the search and show all devices. In **Usage**, tap a bar or focus the chart and use the arrow keys to read the download and upload totals for a day.

The preview in **Lights** runs in your browser. Choosing a blink speed leaves the lights on the router unchanged until you save.

The [feature pages](README.md#features) explain what each choice does and where it stops.

## If something goes wrong

- **Forgot the panel password** — Run `uf-settings erase` and `reboot` on the serial console. This erases everything saved.
- **No Wi-Fi** — Use a LAN cable. **Hours without Wi-Fi** may have turned it off.
- **The router does not start** — See [recovery](bench/RECOVERY.md).
- **What is happening right now** — The [console commands](develop/CONSOLE.md) read the state of the router. The [GPON guide](driver/READINGS.md) explains the fields.
