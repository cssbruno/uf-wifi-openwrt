# Panel

| Menu | Pages |
| --- | --- |
| **Status** | Overview, connection, usage, routing, firewall, logs, processes, channel analysis, graphs |
| **Network** | Internet, GPON, devices, Wi-Fi, wireless (advanced), networks, port forwarding, names and ads, security, VPN, speed, interfaces (read only), diagnostics |
| **System** | System, password and reset, backup, update, startup (read only), scheduled tasks, software, lights, restart |

The field above the menu finds a page by words like "password" or "DMZ". Press `/` to go there.

**Internet** and **GPON** show the serial number, the MAC and the GPON password in clear after you sign in. They never show the PPPoE login.

## History, test and diagnostics

**Status → Connection** has:

- **History** — The last 200 events with their likely cause, and how often the connection was lost. A restart erases it.
- **Test connection** — Light, registration, VLAN, address, DNS and web, up to the first that fails. It uses `example.com`.
- **Reconnect** — Starts only the internet client again, not the laser.
- **Download diagnostics** — One text file. Known secrets, addresses and long numbers are taken out, but **read it before you send it**.

The driver cannot measure the optical power and has no BIP or FEC count. The panel shows alarms and frames with a wrong checksum.

## Restart and scheduled tasks

- When a change needs a restart, every page says so, with a button.
- **Restart** can also plan one for some days and an hour. It needs the time from the internet and two hours of running.
- **Scheduled Tasks** is cron, as root. The settings store has room for about 2,900 characters. Longer tables are not in a backup.

## Front lights

**System → Lights** decides what the six lights on the front show. Until you choose something, they stay as the boot loader set them.

- **What they show** — One choice by day and another at night, such as all off. The hours need the time from the internet.
- **Profiles** — Up to six of your own. Each light can be off, on or blinking, or follow the internet, the Wi-Fi, the guest network, a VPN or the second connection. **Try it** shows a profile for some seconds.
- **Which is which** — Nobody has checked on the board which light is which. **Show** lets one blink alone, and then you give it a name.

The hardware has one brightness, one color per light and one blinking speed. The lights of the sockets do not change.

## Languages

English at first. **System → System → Language and Style** has "Português do Brasil". Logs and exported files stay in English.

To translate a text, add it to [pt_BR.po](../../openwrt/panel/pt_BR.po). In the sources every text is English and goes through `_()`. `python3 tests/image/test_translation.py` finds missing and left-over ones. [translation.py](../../openwrt/translation.py) builds the catalogues, with LuCI's own texts from the pinned source.

## Inside

- [panel.py](../../openwrt/panel.py) takes LuCI's standard pages unchanged. The router's own are in [panel](../../openwrt/panel). Pages for DHCP, DNS, firewall, flashing, LEDs and mounts are left out, because the image sets those itself.
- [uf-compile](../../openwrt/panel/uf-compile) turns the scripts into bytecode at the start. The Internet page takes 30 million instructions instead of 104 million.
- The overview asks [uf-panel.uc](../../openwrt/panel/uf-panel.uc) every five seconds, which takes 8 million instead of 96 million.
- HTTPS uses ChaCha20, because the CPU has no AES instructions. A client that offers TLS 1.3 only with AES is refused.
- Without a session, `/ubus` answers only a permission check and the list of features.
- An order goes on if the browser leaves. A second one waits up to ten seconds and is then refused.
