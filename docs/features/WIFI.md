# Wi-Fi

**Network → Wi-Fi** has the usual choices. **Wireless (advanced)** is LuCI's page with all options.

| Part | What it does |
| --- | --- |
| **Your network** | Name, password, on and off. The password and its QR code only show when you ask |
| **Guest network** | A second name that only reaches the internet. Off at first |
| **Hours without Wi-Fi** | Turns the radio off every day or on some days |
| **Channel** | Scans on request and suggests 1, 6 or 11. It changes nothing by itself |

## Password type

WPA2, WPA2 with WPA3, or WPA3 only. With WPA2 someone can record a device joining and try passwords at home, so use a long one. WPA3 was tested only with simulated radios.

## Guests

- Guests use `192.168.59.0/24` and reach no LAN device, no panel and no other guest. They have no forwarded ports and no IPv6.
- The network can end after some hours. A restart also ends a network with a time limit.
- It stays off if the provider itself uses `192.168.59.0/24`.
- It opens only with its firewall rules in place, see [uf-wifi](../../openwrt/fiber/uf-wifi).

## Hours

They need the time from the internet. During them the panel needs a LAN cable. **Turn on now** or a manual restart brings the Wi-Fi back until the next time, even if you restart at the scheduled minute.

After a planned restart, the radio goes off again once the clock synchronizes. The scheduler saves the plan and the time it requested the restart in a small file in flash. The next start consumes that file. If the request cannot be confirmed, Wi-Fi stays available for the rest of those hours and the history shows an ordinary start.

If a saved Wi-Fi does not start, the original network comes back.

## Before an older image

An older version shows the guest network without its protection. Turn it off before you go back to one.
