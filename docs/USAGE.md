# Use the running board

These commands assume a verified RAM boot. See [build and run](../openwrt/README.md) to get there. Keep the fiber disconnected.

## LuCI on the device

Connect a single computer directly to the LAN using DHCP. Open [LuCI](https://192.168.58.1/) with the local account in `private/UF-WIFI-LuCI.txt`. The [bench guide](bench/BENCH-GUIDE.md) covers session edits, USB persistence and the temporary SLID field. The test network serves DHCP without a default route or DNS. Keep it isolated from existing DHCP servers.

## Local diagnostics

Under **Rede / GPON → VLANs da WAN**, add up to eight extra customer IDs in 1–4083. The kernel keeps PON VLANs outside the LAN bridge and closes them when the service ends. Automatic mode also creates separate VLAN interfaces for up to eight tags received from a live data service. The fixed VLAN 600 returns at boot. Extra manual IDs last until reboot.

The [passive VLAN detector](../openwrt/gpon/README.md#gpon-wan-vlan-and-passive-detection) reports received service tags separately from the configured WAN VLAN 600. The [registration request handler](../openwrt/gpon/README.md#registration-request-handling) has a simulated credential source and scheduler only in the test guest. The real board remains offline.

The [OLT selector](../openwrt/gpon/README.md#olt-mode) starts in **Auto**. The [common profile](../openwrt/gpon/README.md#common-baseline-profile) handles OMCI discovery, snapshots, reset and one bridged service. The virtual scheduler also enables [extended messages and bounded recovery](../openwrt/gpon/README.md#extended-messages-and-recovery). Use **Somente bancada** to block GPON session entry while retaining offline tests. Use the [USB save command](bench/BENCH-GUIDE.md) to persist the mode on this bench device. No OLT brand has been verified on fiber.

For [RX/TX loopback](../openwrt/gpon/README.md#test-rx-and-tx), run `python3 -B openwrt/gpon/native_id.py rx-tx` on the PC with the matching RAM image running and fiber disconnected. This checks three frames inside the driver. It does not measure optical power or test delivery through an OLT.

After a verified RAM boot, run `uf-check` for Ethernet carrier, speed, duplex, packet and error counts, memory and Wi-Fi status. With the fiber disconnected and the radio off, run `uf-gpon diagnose` for the controller revision, port 5 flags and MAC reset state. For structured data, use `uf-gpon snapshot`. The [GPON guide](../openwrt/gpon/README.md) explains what each reading can establish.

Use [`uf-gpon activation-check`](../openwrt/gpon/README.md#check-the-controller-and-test-the-serial) to check the profile, lane, reset, clock and burst settings without changing the controller. The separate `uf-gpon identity test` simulates serial assignment and ranging in RAM. A simulated O5 leaves the real link down.

The [clock and transmitter checks](../openwrt/gpon/README.md#clock-and-transmitter-checks) expose pin routing, GPIO data, clock configuration, burst override, TX disable timing and loss-input settings. The host checks for clock and pin changes during the transmitter read. These observations cannot verify optical power or clock lock.

Run `uf-gpon test-reset` to exercise the [initialization code](../openwrt/gpon/reset_writer.c) against a register model in RAM. It checks lane selection, the poll, independent clock conditions, 125 MHz override release, MAC reset and the downstream decoder. Hardware initialization still needs a verified clock, transmitter inhibition and board-specific lane preparation. See the [test plan](../openwrt/gpon/README.md#testing-the-reset-writer).

## Local identity

Run **`uf-gpon identity set`** on the OpenWrt RAM console to enter the technician-assigned GPON serial and `pon0` MAC. The [native driver](../openwrt/gpon/README.md#native-onu-identity) stages console edits in RAM and can test the serial against synthetic messages. On this board, use `python3 -B openwrt/gpon/native_id.py salvar` on the PC to save the active profile and verify it after restart. It leaves the link down. Only the separate [stock editor](../openwrt/gpon/README.md#stock-firmware-identity-editor) needs firmware 4.0.4.

Use `uf-id set serial` and `uf-id set label` at the board console to tag a test unit. Run `uf-id status` to see which fields are set without displaying their values. These inventory fields have no effect on the factory serial or GPON registration.

The [local profile](../openwrt/README.md#local-identity) also controls the Linux bridge MAC, the access point MAC and its network name. All changes disappear on reboot.

## Wi-Fi options

The radio starts disabled. Stop the bench DHCP and HTTPS services with `/etc/init.d/uf-luci stop` before bridging to any other network. Disconnect that network before restarting the unit. The same [console controller](../openwrt/wifi/uf-ap) supports two ways to connect the access point to an upstream router.

- **Ethernet** — `uf-ap on` starts the AP on channel 1. The default name is `UFiber-AP`. Use one LAN uplink to a router that provides DHCP.
- **Experimental wireless repeater** — `uf-ap repeat` adds a four-address station to the same bridge. It requires a compatible 2.4 GHz WDS access point. Keep all Ethernet ports disconnected in this mode.

Use `uf-ap status` to inspect the link and `uf-ap off` to restore the disabled profile. Read the [bench setup and test procedure](../openwrt/README.md#5-test-wi-fi-separately) before enabling the radio. Client forwarding over WDS remains unverified.
