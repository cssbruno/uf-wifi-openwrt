# Security

## Always on

- Only answers come in from outside, and what a forwarded port expects (SPI firewall).
- The router does not answer pings, and its pages are closed to the internet.
- A TCP connection to a forwarded port must begin with a SYN.

## Choices on the Security page

[uf-guard](../../openwrt/fiber/uf-guard) keeps them. The letters are those in the settings. Its rules only refuse, and they are there from the start-up on.

| Choice | At first | What it does |
| --- | --- | --- |
| **Nobody can pretend to be the router** (`l`) | on | Drops false ARP, DHCP and IPv6 router messages on the LAN |
| **Close the ways out that viruses use** (`p`) | on | Blocks TCP 23, 25, 135-139, 445, 2323 and UDP 135-139, 445 towards the internet |
| **Limit floods** (`f`) | on | Limits SYN, UDP and ping floods, see [below](#flood-limits) |
| **Shut out port scanners** (`s`) | on | Ten closed ports in about two minutes: no forwarded ports for an hour |
| **Stop a device that attacks others** (`i`) | on | Over 100 addresses at one port in a minute (1000 at 80 and 443): the device loses that port until ten minutes after its last try |
| **PPTP VPN** (`g`) | on | Lets several devices use PPTP. Other VPNs need no help |
| **FTP in active mode** (`x`), **TFTP** (`t`) | off | Helpers for old protocols |
| **UPnP** (`u`) | off | Devices open their own ports, see [below](#upnp) |
| **Block dangerous networks** (`b`) | off | Blocks the networks of the [DROP list](https://www.spamhaus.org/drop/), fetched once a day |
| **Ask before a new device gets internet** (`a`) | off | A new device waits for your approval on the Devices page |
| **Only the chosen name servers** (`d`) | off | Sends all DNS questions to the server that you chose, and closes DNS over TLS |

**Caught now** lists who is shut out, why and for how long. **Release** forgets it.

**The last 7 days** counts what was stopped, wrong passwords and new devices. It stays on the page and is sent nowhere.

### Flood limits

| From | Limit |
| --- | --- |
| A device, to the internet | 100 new connections a second, after 500 at once |
| A device, to the router | 50 new connections and 20 pings a second |
| One outside address, to a forwarded port | 1 a second, after 60 |
| All outside addresses together | 50 a second, after 300 |

Unanswered connections end after 30 seconds. The router uses SYN cookies when its queue is full.

### UPnP

[uf-upnp](../../openwrt/fiber/uf-upnp.c) runs without rights. A device opens ports from 1024 on, only for itself, up to 16, and 32 for all. Remote desktop, databases and similar services stay closed. Each port ends after a week, after a restart or when the address changes hands. Your own rules come first.

## Panel password

[ufgate.uc](../../openwrt/panel/ufgate.uc) slows down guesses. An address has 5 attempts, then waits 5 seconds, and twice as long each time, up to 15 minutes. All addresses together have 20. A browser that signed in before has its own count, so nobody can lock you out.

A new password signs out every other browser. So does turning on two-step sign-in.

### Two-step sign-in

**System → Password and reset** can also ask for a code from an app on the phone. Write the key down, because it shows only once. A restored or undone copy of the settings does not turn it off.

Without the phone: unplug the fiber and restart. **Until the router has the time from the internet, the password is enough**, so whoever can touch the router needs only that.

Forgot the password? Run `uf-settings erase` and `reboot` on the serial console. This erases everything saved.

## Limits

- Only the provider can stop a flood that fills the fiber.
- A scanner can use someone else's address and shut that one out.
- Two devices on the same Wi-Fi talk without passing these rules.
- DNS over HTTPS goes around the chosen name servers.
- A device is known by its MAC address, which it can change.
- There is no helper for SIP, because it often breaks calls.
- A new image is checked for its origin only with [a key of your own](UPDATE.md#only-your-own-images).
- Nothing in flash is encrypted.

Before you install an older image, bring the choices back to the first ones and turn IPv6 off. It may not know them.
