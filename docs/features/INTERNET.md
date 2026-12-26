# Internet and laser

## Laser

- The laser chip starts at every power-on, but the driver **sends no light until the provider authorizes the router**.
- The panel has no button to turn it off. Unplug the fiber or the power.
- Serial number, MAC and laser calibration come from the unit's own flash. The calibration is checked twice at every start.

The first version refused every laser order with error 67, because the chip's bus had no pins. The corrected version has not run on the board yet.

## Reconnection

The router always tries again by itself. After a fault, [uf-laser](../../openwrt/fiber/uf-laser) turns the laser off, checks that it is off and starts again. It waits 10 seconds at first and up to a minute later. If the chip does not confirm that it is off, no new attempt starts.

**Internet** names what does not end by itself: no light, a blocked router, a refused login or a laser that did not start. [The internet client](../develop/INTERNET-CLIENT.md) explains DHCP, PPPoE and sharing.

## VLAN

- If the saved VLAN gets no service, the page lists the VLANs that the provider configured. Only the provider's grant opens one.
- A VLAN can have a name, which is only for you, and an 802.1p priority. Leave the priority at 0 unless the provider asks. The provider's own rules count first.
- **GPON → Advanced options** takes up to eight more VLANs. They stay out of the home network.

## Address

**Internet** shows the address from the provider. If it is shared (`100.64.0.0/10`) or private, nobody can connect from outside, and the page says so.

A second connection on a LAN socket can take over when the fiber fails, see [networks](NETWORKS.md#another-internet-connection).

## MAC addresses and clock

LAN, WAN and Wi-Fi keep their MAC addresses after every start. A WAN MAC saved on **GPON** counts first.

The board has no clock. It gets the time from ntp.br once the internet works. Daily hours only count after that.
