# Home network

## Devices

**Network → Devices** lists who is connected, by cable or Wi-Fi.

- **Name and address** — Up to 16 devices can have a name and a fixed address from `192.168.58.2` to `.254`. It counts from the device's next connection.
- **New** — Marks a device that the router never saw. This memory starts again at every power-on.
- **Type** — Guessed from the device's name, unless you choose one.
- **Pause** — Stops the internet of up to 16 devices by hand, and of up to eight at daily hours. They still reach the others at home. A phone with a random MAC can get around it.
- **Speed limit** — For up to 16 devices, in each direction. It only counts on the internet, not between devices at home.
- **Wake up** — Turns on a computer that has Wake-on-LAN set up and a cable.
- **Signal** — Excellent from -55 dBm, good from -67, weak from -75, very weak below.
- **Name servers** — The provider's or two of your own. The router only announces them.

## Port forwarding

Up to 16 ports or ranges, each to one device. They are open only during the internet session and need a public IPv4 address. Test them from outside, because the public address does not answer at home.

## Backup and undo

- **Backup** is one text file with all settings. **It holds passwords in clear.** The page asks for the panel password first.
- **Restore** replaces everything or nothing, after a restart. It refuses changed, cut or other versions' files.
- **Undo the last save** returns to the settings before it, and a second undo comes back. After you erase private data there is nothing to undo.
- After an undo, a restore or an erase, the router refuses other saves until the restart.

## Inside

[uf-lan](../../openwrt/fiber/uf-lan) gives the choices to dnsmasq, and [uf-lists](../../openwrt/fiber/uf-lists) puts the rules in the firewall in one transaction. A damaged list leaves the ports closed and the internet working. An older image does not read settings with fields that it does not know, and treats them as empty.
