# VPN and a name on the internet

**Network → VPN**. Everything here is off at first.

## Your home from outside

A phone or computer with [WireGuard](https://www.wireguard.com/) reaches the home, the smart home network and the panel from any place.

- Up to eight devices. The page shows each one's QR code and file **once**, because the router does not keep that key.
- It needs a public IPv4 address. If the provider shares the address, the page says so and nobody can connect.
- To everyone without a key the port looks closed.
- The devices outside use `192.168.57.0/24`.

## Chosen devices through a VPN

Paste the WireGuard file of a VPN service, and choose up to 16 devices. Their internet and their questions for names go through it. If the tunnel stops, they have no internet, so nothing goes around it. They have no IPv6. On the guest and smart home networks they have no internet at all.

A device is known by its MAC address. Turn the random MAC off for this Wi-Fi on a phone.

## Name on the internet

DuckDNS, No-IP and Dynu are told when the address changes. Make the name on their site first. The token stays in flash and never shows again.

## Inside

[uf-extra](../../openwrt/more/uf-extra) makes the links and the rules, and [uf-link](../../openwrt/more/uf-link.c) sets the keys, which it reads from a pipe. The session's own firewall stays the only way to the fiber.
