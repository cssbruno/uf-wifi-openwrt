# IPv6

Off until you choose it on **Network → Internet**. It starts after IPv4 works, and a fault in it never costs IPv4. Turn it off before you go back to an older image.

| Part | How it works |
| --- | --- |
| Prefix | `odhcp6c` asks the provider by DHCPv6. The LAN gets the first /64 |
| LAN | Router advertisements only. Name servers still come over IPv4 |
| Firewall | Always there, also with IPv6 off. Only answers come in. No forwarded ports and no guests |
| Paused devices | Blocked here too, within seconds |
| Old prefixes | At most an hour on a device. Taken back after a new connection or a power cut |

[uf-six](../../openwrt/fiber/uf-six) opens forwarding only between the LAN and the session. If it hangs, the permission ends after 30 seconds. A connection that is already in the fast path goes on until the link closes.

Without PPPoE, the provider's router advertisements do not arrive, because they are multicast. The default route then leads to the DHCPv6 server.
