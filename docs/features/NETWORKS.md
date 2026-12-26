# Sockets and extra networks

**Network → Networks** gives each LAN socket to one network. At least one stays in your own. A change counts after a restart.

If you changed `/etc/config/network` yourself, your version stays. Only the sockets you move here change in it.

| Socket | What is on it |
| --- | --- |
| **Home** | Your own network, as before |
| **Guests** | The guest network by cable |
| **Smart home** | Internet, but no way to your computers |
| **Television** | The provider's set-top box, straight to its VLAN |
| **Another internet connection** | A second modem or a 4G router |

## Smart home

Lamps, plugs and cameras use `192.168.56.0/24`. They reach the internet, but not your devices and not the panel. You reach them. An app that searches the network may not find them. This network can also have a Wi-Fi of its own, with WPA2.

## Another internet connection

It takes over after 20 seconds without the fiber and goes back when the fiber returns. Paused devices stay paused. Nobody comes in through it. Port forwarding, the VPN from outside and the smart queue work only on the fiber, and there is no IPv6. The other router must not use the addresses `192.168.56.0` to `192.168.63.255`.

## Television

You need the VLAN from the provider, and it must be another one than the internet's. **Channels by multicast do not pass**, because the driver has no multicast service yet. A set-top box that works like an ordinary internet device does, if the provider sends its VLAN in the same connection (GEM port) as the internet and names it there. The page says under the sockets whether the VLAN is open.

## Codes for guests

With codes on, a guest joins the guest network and a page asks for a code. Each code works for one device, from 3 hours to 30 days. After a restart of the router the same device types it again. After many wrong codes nobody can try for ten minutes. A device is known by its MAC address, which someone nearby can copy.

## Inside

[uf-extra](../../openwrt/more/uf-extra) writes the networks before the start and keeps rules of their own for each. The [firewall of the session](SECURITY.md) still decides what reaches the fiber.
