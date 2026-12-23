# Project status

This page describes what each image does and what has been tested. The [README](../README.md#current-status) lists the images. Keep the fiber disconnected from the UF-WIFI.

## Service profiles

The candidate can obtain a DHCPv4 lease on the UF-WIFI itself. In LuCI, **Internet na ONU** lists authorized services and shows whether DHCP is requesting an address, retrying, configured or waiting for a new grant. The optional [watch mode](../openwrt/README.md#dhcpv4-on-the-gpon-interface) retries when DHCP starts late and reconnects after a newer grant. The CLI can select a service automatically when there is only one. The ONU checks the kernel routes to the gateway and up to two DNS servers.

The candidate keeps client forwarding disabled. In the separate RAM router profile, starting DHCP also shares the ONU's leased IPv4 address through NAT with the LAN and the AP bridge. The router advertises a gateway and upstream DNS only during a configured session. Clients may need to renew their own DHCP leases.

The lab uses simulated O5 and private upstream networks. Real service still requires the board's transceiver wiring and calibration, a working hardware controller and DMA path, OLT registration and confirmation of the provider's handoff.

## Hardware results

The [latest UF-WIFI bench test](bench/RESULTS.md#factory-profile-tests) booted `fc70664e` from RAM. The driver read both optical profiles from the board and confirmed they matched. LuCI and the USB helper agreed. The saved profile, VLAN 600, switch interrupt, local frame handling and LAN3 connectivity passed their checks. The GPON lane remained off. The table includes earlier Wi-Fi measurements.

| Component | Observed on hardware | Still unverified |
| --- | --- | --- |
| Boot | U-Boot verified the RAM transfer over YMODEM. Linux booted with the expected device tree. | Other board revisions |
| Ethernet | Logical port `lan3` negotiated 1 Gb/s full duplex. The bridge answered three local IPv6 pings. | Socket numbering, throughput and internet access |
| 2.4 GHz Wi-Fi | The PC detected a WPA2 access point. In a separate test, the driver accepted simultaneous AP and station interfaces while both were down. | Client association, DHCP and traffic through a repeater |
| GPON | The native driver restored the saved serial and Linux `pon0` MAC after an automatic boot. The hardware reported lane 0 mode `0x1f` (off), MAC version `0x11110320`, `RST_DONE=0` and `SOFT_RST=0`. | Physical lane and MAC initialization, optical activation, OMCI and GEM forwarding |
| Factory profile | Both 1,600-byte `europa.data` copies passed integrity checks on the board. LuCI displayed the same result as the driver. | Applying the profile to the transceiver and measuring optical performance |
| Clock and transmitter | The 125 MHz override and burst override were selected. The burst value was 0. TX disable delay code was 4. | GPON clock lock, pin polarity and physical transmitter inhibition |

## Optical startup and DMA

The [current RAM image](bench/RESULTS.md#current-build) (`21d1b9a1`) passed a byte-for-byte rebuild. The controller requires a quiet interval after independent power feedback and two power-off readings within an owner-supplied deadline. It supervises the supply and TX inhibit between attachment and start, requires startup and supervision deadlines from the board owner, rechecks the optical profile before and after lane reset and monitors TX inhibition through the automatic serial slot and phase updates.

The [DMA code](../openwrt/gpon/rtl9607c_dma.h) handles Ethernet buffers and includes a dedicated receive ring and a NAPI poller for OMCI. PON RX checks the shared descriptor ring at cutover. Only fresh frames for the current service reach `pon0`. Copper frames retain the DSA path. LuCI and `uf-gpon ingress` report PON RX admission and drops. PON TX checks the service generation and VLAN under the GMAC lock, enforces a scheduler-supplied completion deadline and holds off replacement while descriptors are outstanding. LuCI and `uf-gpon data` report these counters. The controller links to the GMAC driver for RX buffers, shared interrupt dispatch, TX reservations, posting and cleanup.

The board has no verified management interrupt register binding. Only the virtual kernel test binds a management stream. This build has yet to run on hardware. It compares the two [factory optical profiles](../openwrt/gpon/README.md#factory-optical-profile) at boot and exposes the result in LuCI. The installed image remains `9c457380`. The [protection monitor](../openwrt/gpon/README.md#supervising-optical-startup) reports its state, last trip, phase and count through LuCI and `uf-gpon guard`.

## VLANs and IP service

LuCI and `uf-gpon wan` show authorization, link state, IPv4 count and the block on reopening VLAN 600 with leftover addresses after a change of service. The [guest DHCP test](../openwrt/gpon/vm/guest_dhcp.h) exercises the image's MIPS client across eight grants and a [timed renewal](../openwrt/gpon/vm/guest_lease_timer.h) within a single grant. The WAN stays disabled on boot. The [offline checker](bench/BENCH-GUIDE.md#wan-on-vlan-600) can correlate a local WAN capture with the active grant and the OLT record.

The [DSA integration](../openwrt/gpon/vlan.patch) tracks the active Ethernet grant while the switch updates LAN membership. The controller checks the grant before publishing the data stream and removes only entries it can verify on withdrawal. The guest models the switch table and tests recovery after an unexpected PON membership on a bridge-reserved VLAN.

## Supervision and management queues

If a full supervision pass is overdue, the controller rejects new PON data and management requests even while teardown is waiting for RTNL. The controller keeps the activation deadline in force through the final O5 checks. The GTC watchdog verifies the interrupt masks and handles pending GPON events when the switch still reports the source. LuCI and `uf-gpon gtc` report confirmed automatic O5 entries, timeouts, events handled by polling and interrupt route failures.

The controller verifies the management route before and after enqueueing the Configure_Port-ID acknowledgement. The checks include the GMAC reservation, the masked RX source and all descriptors on the gated ring. The OMCC watchdog reschedules completed RX descriptors after a missed interrupt and retires a session on an expired RX deadline. When provisioning changes, the controller discards completed descriptors from the previous revision. LuCI and `uf-gpon dma` report cumulative counters.

The RAM build checks the switch's DSA conduit and keeps learned VLANs inactive across service changes. It includes the [native RX/TX handler](../openwrt/gpon/README.md#native-rx-and-tx) and the [switch interrupt binding](../openwrt/gpon/README.md#switch-interrupt-on-the-uf-wifi). The [virtual kernel test](../openwrt/README.md#optional-virtual-kernel-test) exercises the GPON interrupt gate, automatic serial response, ONU-ID updates, OMCI and bidirectional UDP and TCP. The guest supplies the register bus, [management queues](../openwrt/gpon/README.md#management-gem-and-omci) and line controls.

## Offline checks

Run `python3 -B openwrt/offline.py` in this repository or `sh onu-id offline` inside the extracted kit. The [local checker](../openwrt/offline.py) verifies the image without USB access. Use `--comparar openwrt/gpon/exemplo-servico.json` to compare two synthetic service records. The option `--olt openwrt/gpon/exemplo-olt.json --onu openwrt/gpon/exemplo-onu.txt` compares an OLT example with a single `uf-gpon binding` line from the guest. The comparison reports unknown encryption separately and returns a nonzero status until both readings are complete. Use `--recuperacao openwrt/gpon/exemplo-recuperacao.json` to check three snapshots spanning an outage and a new activation. The [roadmap](planning/ROADMAP.md) maps the offline tests to all 29 open bench items.

The [RAM validation report](reports/REPORT-21d1b9a1.md) covers three checks during management RX preparation, five lane and reset phase deadlines, three updates with no confirmed change, 192 startup GMAC read faults, optical shutdown before the NAPI drain, TX completion checks on PON data and OMCI, reconciliation of the controller and GMAC reply queues, independent management RX gate, mask and idle feedback, RX storage identity and two layout reads per check, pre-power I²C checks, calibration transfer lengths, scheduler route selection, six queue readbacks with separate gate and idle states, 121 queue faults and 39 faults before data publication, shared GMAC ring checks, 60 virtual GEM readback faults, IPv4 isolation across grants, 20 bridge paths and four recoveries. The RAM image includes the read-only `uf-gpon gmac` diagnostic. These checks use local inputs only.

```sh
python3 -B openwrt/offline.py --amostras openwrt/gpon/exemplo-amostras.json
python3 -B openwrt/offline.py --retorno openwrt/gpon/exemplo-retorno.json
python3 -B openwrt/offline.py --perfil-omci openwrt/gpon/exemplo-perfil-omci.json
python3 -B openwrt/offline.py --sequencia-omci openwrt/gpon/exemplo-sequencia-omci.json
python3 -B openwrt/offline.py --protecao openwrt/gpon/exemplo-protecao.json
python3 -B openwrt/offline.py --matriz-lan openwrt/gpon/exemplo-lan.json
python3 -B openwrt/offline.py --medicoes openwrt/gpon/exemplo-medicoes.json
python3 -B openwrt/offline.py --olt openwrt/gpon/exemplo-olt.json --onu openwrt/gpon/exemplo-onu.txt --filas openwrt/gpon/exemplo-filas.json --descritores-omci openwrt/gpon/exemplo-descritores.json
python3 -B openwrt/offline.py --trafego openwrt/gpon/exemplo-trafego.json
python3 -B openwrt/offline.py --trafego openwrt/gpon/exemplo-trafego.json --serie-qemu openwrt/QEMU-21d1b9a1.zip
```

The last command needs the separate archive from the [QEMU run](../openwrt/README.md). With both archives available, run `python3 -B scripts/check_backlog.py --artefatos` to verify the release against its report, package sources and recovery records. The board still lacks a confirmed physical source of negotiated encryption state.
