# Names, ads and encrypted DNS

**Network → Names and ads**. Everything here is off at first. With any of it on, the devices ask the router for names, and it keeps the answers for a while.

| Choice | What it does |
| --- | --- |
| **Names for the devices at home** | `printer.lan` in place of an address, with the names of the Devices page |
| **Block ads and trackers** | Blocks the names of the list [oisd small](https://oisd.nl) for every device |
| **Encrypted questions** | Asks Cloudflare, Quad9, Google or AdGuard over TLS, and checks their certificate. The provider does not see the questions, the chosen company does |
| **Always block**, **Never block** | Up to 40 names each. They count for everything under them too |

- The list comes once a day over HTTPS and stays only in RAM. If it cannot be fetched, the last one goes on until the restart.
- Ads inside YouTube and similar stay, because they come from the same place as the video.
- A device with its own DNS over HTTPS goes around all of this.
- Guests ask the provider's servers themselves.

## Inside

A second dnsmasq answers, so a fault there never costs a device its address. [uf-dot](../../openwrt/more/uf-dot.c) speaks TLS and runs without rights.
