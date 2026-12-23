# OpenWrt in RAM for the Ubiquiti UF-WIFI

This experimental port targets the **UFiber WiFi rev. 1.0 with a Realtek RTL9607C rev. A**. One RAM image combines Linux 6.18.68, OpenWrt 25.12.6 userspace, a four-port Ethernet bridge, MediaTek MT7603 Wi-Fi, a read-only GPON monitor and a native ONU identity driver.

> **Bench use only. Keep the fiber disconnected from the UF-WIFI.** The image does not register an ONU or carry GPON traffic. The verified bench device starts from bank 0 with a single bootable image. Do not use this initramfs with sysupgrade, web updates or TFTP recovery.

[Build and run](openwrt/README.md) · [Roteiro e checklist](ROADMAP.md) · [Bench results](openwrt/BENCH.md) · [GPON driver](openwrt/gpon/README.md) · [Device tree](openwrt/uf-wifi.dts)

[Backlog das 29 pendências GPON](BACKLOG.md) · [CSV para acompanhamento](BACKLOG.csv) · [Modelo de tentativas](TENTATIVAS.csv)

## Find a build or test

| Goal | Start here |
| --- | --- |
| Test without a board | [Host tests](#try-it-without-a-board) and [MIPS emulation](openwrt/README.md#optional-mips-emulation) |
| Try the IPv4 certificate fix and Wi-Fi recovery | [Separate RAM candidate](openwrt/README.md#ram-candidate) |
| Test DHCP/IPoE on the GPON WAN | [Isolated provider and virtual ONU tests](openwrt/README.md#dhcpv4-on-the-gpon-interface) |
| Test IPv4 sharing from the ONU to LAN and AP clients | [Separate RAM router](openwrt/README.md#ram-router) |
| Check the recorded RAM build `21d1b9a1` | [Validation report](openwrt/RELATORIO-21d1b9a1.md) and [attempt matrix](openwrt/MATRIZ-21d1b9a1.csv) |
| Look up an older image by CRC32 | [Build history](openwrt/history/README.md) |
| Check what ran on the device | [Hardware observations](openwrt/BENCH.md#hardware-observations) and [bench preparation](PREPARO.md) |

## LuCI on the device

Connect a single computer directly to the LAN using DHCP. Open [LuCI](https://192.168.58.1/) with the local account in `private/UF-WIFI-LuCI.txt`. The [bench guide](openwrt/gpon/BANCADA.md) covers session edits, USB persistence and the temporary SLID field. The test network serves DHCP without a default route or DNS. Keep it isolated from existing DHCP servers.

## Current status

| Image | Evidence |
| --- | --- |
| Installed `9c457380` | Bank 0 on the bench unit. See [hardware observations](openwrt/BENCH.md#hardware-observations). |
| Recorded RAM build `21d1b9a1` | [Reproducible local build](openwrt/BENCH.md#current-build) with [virtual GPON tests](openwrt/RELATORIO-21d1b9a1.md). |
| RAM candidate `ef7f7114` | [Wait for O5, start DHCP and check DNS routes](openwrt/BENCH.md#ram-candidate). Tested locally under MIPS emulation. |
| RAM router `bf5ef86f` | [LAN and AP client tests](openwrt/BENCH.md#ram-router). This 4,548,423-byte image exceeds the 4 MiB bank size. Keep it in the emulator. |

The candidate can obtain a DHCPv4 lease on the UF-WIFI itself. In LuCI, **Internet na ONU** lists authorized services and shows whether DHCP is requesting an address, retrying, configured or waiting for a new grant. The optional [watch mode](openwrt/README.md#dhcpv4-on-the-gpon-interface) retries when DHCP starts late and reconnects after a newer grant. The CLI can select a service automatically when there is only one. The ONU checks the kernel routes to the gateway and up to two DNS servers.

The candidate keeps client forwarding disabled. In the separate RAM router profile, starting DHCP also shares the ONU's leased IPv4 address through NAT with the LAN and the AP bridge. The router advertises a gateway and upstream DNS only during a configured session. Clients may need to renew their own DHCP leases.

The lab uses simulated O5 and private upstream networks. Real service still requires the board's transceiver wiring and calibration, a working hardware controller and DMA path, OLT registration and confirmation of the provider's handoff.

### Hardware results

The [latest UF-WIFI bench test](openwrt/BENCH.md#factory-profile-tests) booted `fc70664e` from RAM. The driver read both optical profiles from the board and confirmed they matched. LuCI and the USB helper agreed. The saved profile, VLAN 600, switch interrupt, local frame handling and LAN3 connectivity passed their checks. The GPON lane remained off. The table includes earlier Wi-Fi measurements.

| Component | Observed on hardware | Still unverified |
| --- | --- | --- |
| Boot | U-Boot verified the RAM transfer over YMODEM. Linux booted with the expected device tree. | Other board revisions |
| Ethernet | Logical port `lan3` negotiated 1 Gb/s full duplex. The bridge answered three local IPv6 pings. | Socket numbering, throughput and internet access |
| 2.4 GHz Wi-Fi | The PC detected a WPA2 access point. In a separate test, the driver accepted simultaneous AP and station interfaces while both were down. | Client association, DHCP and traffic through a repeater |
| GPON | The native driver restored the saved serial and Linux `pon0` MAC after an automatic boot. The hardware reported lane 0 mode `0x1f` (off), MAC version `0x11110320`, `RST_DONE=0` and `SOFT_RST=0`. | Physical lane and MAC initialization, optical activation, OMCI and GEM forwarding |
| Factory profile | Both 1,600-byte `europa.data` copies passed integrity checks on the board. LuCI displayed the same result as the driver. | Applying the profile to the transceiver and measuring optical performance |
| Clock and transmitter | The 125 MHz override and burst override were selected. The burst value was 0. TX disable delay code was 4. | GPON clock lock, pin polarity and physical transmitter inhibition |

### Offline checks

Run `python3 -B openwrt/offline.py` in this repository or `sh onu-id offline` inside the extracted kit. The [local checker](openwrt/offline.py) verifies the image without USB access. Use `--comparar openwrt/gpon/exemplo-servico.json` to compare two synthetic service records. The option `--olt openwrt/gpon/exemplo-olt.json --onu openwrt/gpon/exemplo-onu.txt` compares an OLT example with a single `uf-gpon binding` line from the guest. The comparison reports unknown encryption separately and returns a nonzero status until both readings are complete. Use `--recuperacao openwrt/gpon/exemplo-recuperacao.json` to check three snapshots spanning an outage and a new activation. The [roadmap](ROADMAP.md) maps the offline tests to all 29 open bench items.

The [RAM validation report](openwrt/RELATORIO-21d1b9a1.md) covers three checks during management RX preparation, five lane and reset phase deadlines, three updates with no confirmed change, 192 startup GMAC read faults, optical shutdown before the NAPI drain, TX completion checks on PON data and OMCI, reconciliation of the controller and GMAC reply queues, independent management RX gate, mask and idle feedback, RX storage identity and two layout reads per check, pre-power I²C checks, calibration transfer lengths, scheduler route selection, six queue readbacks with separate gate and idle states, 121 queue faults and 39 faults before data publication, shared GMAC ring checks, 60 virtual GEM readback faults, IPv4 isolation across grants, 20 bridge paths and four recoveries. The RAM image includes the read-only `uf-gpon gmac` diagnostic. These checks use local inputs only.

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

The last command needs the separate archive from the [QEMU run](openwrt/README.md). With both archives available, run `python3 -B scripts/check_backlog.py --artefatos` to verify the release against its report, package sources and recovery records. The board still lacks a confirmed physical source of negotiated encryption state.

### Optical startup and DMA

The [current RAM image](openwrt/BENCH.md#current-build) (`21d1b9a1`) passed a byte-for-byte rebuild. The controller requires a quiet interval after independent power feedback and two power-off readings within an owner-supplied deadline. It supervises the supply and TX inhibit between attachment and start, requires startup and supervision deadlines from the board owner, rechecks the optical profile before and after lane reset and monitors TX inhibition through the automatic serial slot and phase updates.

The [DMA code](openwrt/gpon/rtl9607c_dma.h) handles Ethernet buffers and includes a dedicated receive ring and a NAPI poller for OMCI. PON RX checks the shared descriptor ring at cutover. Only fresh frames for the current service reach `pon0`. Copper frames retain the DSA path. LuCI and `uf-gpon ingress` report PON RX admission and drops. PON TX checks the service generation and VLAN under the GMAC lock, enforces a scheduler-supplied completion deadline and holds off replacement while descriptors are outstanding. LuCI and `uf-gpon data` report these counters. The controller links to the GMAC driver for RX buffers, shared interrupt dispatch, TX reservations, posting and cleanup.

The board has no verified management interrupt register binding. Only the virtual kernel test binds a management stream. This build has yet to run on hardware. It compares the two [factory optical profiles](openwrt/gpon/README.md#factory-optical-profile) at boot and exposes the result in LuCI. The installed image remains `9c457380`. The [protection monitor](openwrt/gpon/README.md#supervising-optical-startup) reports its state, last trip, phase and count through LuCI and `uf-gpon guard`.

### VLANs and IP service

LuCI and `uf-gpon wan` show authorization, link state, IPv4 count and the block on reopening VLAN 600 with leftover addresses after a change of service. The [guest DHCP test](openwrt/gpon/vm/guest_dhcp.h) exercises the image's MIPS client across eight grants and a [timed renewal](openwrt/gpon/vm/guest_lease_timer.h) within a single grant. The WAN stays disabled on boot. The [offline checker](openwrt/gpon/BANCADA.md#wan-na-vlan-600) can correlate a local WAN capture with the active grant and the OLT record.

The [DSA integration](openwrt/gpon/vlan.patch) tracks the active Ethernet grant while the switch updates LAN membership. The controller checks the grant before publishing the data stream and removes only entries it can verify on withdrawal. The guest models the switch table and tests recovery after an unexpected PON membership on a bridge-reserved VLAN.

### Supervision and management queues

If a full supervision pass is overdue, the controller rejects new PON data and management requests even while teardown is waiting for RTNL. The controller keeps the activation deadline in force through the final O5 checks. The GTC watchdog verifies the interrupt masks and handles pending GPON events when the switch still reports the source. LuCI and `uf-gpon gtc` report confirmed automatic O5 entries, timeouts, events handled by polling and interrupt route failures.

The controller verifies the management route before and after enqueueing the Configure_Port-ID acknowledgement. The checks include the GMAC reservation, the masked RX source and all descriptors on the gated ring. The OMCC watchdog reschedules completed RX descriptors after a missed interrupt and retires a session on an expired RX deadline. When provisioning changes, the controller discards completed descriptors from the previous revision. LuCI and `uf-gpon dma` report cumulative counters.

The RAM build checks the switch's DSA conduit and keeps learned VLANs inactive across service changes. It includes the [native RX/TX handler](openwrt/gpon/README.md#native-rx-and-tx) and the [switch interrupt binding](openwrt/gpon/README.md#switch-interrupt-on-the-uf-wifi). The [virtual kernel test](openwrt/README.md#optional-virtual-kernel-test) exercises the GPON interrupt gate, automatic serial response, ONU-ID updates, OMCI and bidirectional UDP and TCP. The guest supplies the register bus, [management queues](openwrt/gpon/README.md#management-gem-and-omci) and line controls.

## Local diagnostics

Under **Rede / GPON → VLANs da WAN**, add up to eight extra customer IDs in 1–4083. The kernel keeps PON VLANs outside the LAN bridge and closes them when the service ends. Automatic mode also creates separate VLAN interfaces for up to eight tags received from a live data service. The fixed VLAN 600 returns at boot. Extra manual IDs last until reboot.

The [passive VLAN detector](openwrt/gpon/README.md#gpon-wan-vlan-and-passive-detection) reports received service tags separately from the configured WAN VLAN 600. The [registration request handler](openwrt/gpon/README.md#registration-request-handling) has a simulated credential source and scheduler only in the test guest. The real board remains offline.

The [OLT selector](openwrt/gpon/README.md#olt-mode) starts in **Auto**. The [common profile](openwrt/gpon/README.md#common-baseline-profile) handles OMCI discovery, snapshots, reset and one bridged service. The virtual scheduler also enables [extended messages and bounded recovery](openwrt/gpon/README.md#extended-messages-and-recovery). Use **Somente bancada** to block GPON session entry while retaining offline tests. Use the [USB save command](openwrt/gpon/BANCADA.md) to persist the mode on this bench device. No OLT brand has been verified on fiber.

For [RX/TX loopback](openwrt/gpon/README.md#test-rx-and-tx), run `python3 -B openwrt/gpon/native_id.py rx-tx` on the PC with the matching RAM image running and fiber disconnected. This checks three frames inside the driver. It does not measure optical power or test delivery through an OLT.

After a verified RAM boot, run `uf-check` for Ethernet carrier, speed, duplex, packet and error counts, memory and Wi-Fi status. With the fiber disconnected and the radio off, run `uf-gpon diagnose` for the controller revision, port 5 flags and MAC reset state. For structured data, use `uf-gpon snapshot`. The [GPON guide](openwrt/gpon/README.md) explains what each reading can establish.

Use [`uf-gpon activation-check`](openwrt/gpon/README.md#check-the-controller-and-test-the-serial) to check the profile, lane, reset, clock and burst settings without changing the controller. The separate `uf-gpon identity test` simulates serial assignment and ranging in RAM. A simulated O5 leaves the real link down.

The [clock and transmitter checks](openwrt/gpon/README.md#clock-and-transmitter-checks) expose pin routing, GPIO data, clock configuration, burst override, TX disable timing and loss-input settings. The host checks for clock and pin changes during the transmitter read. These observations cannot verify optical power or clock lock.

Run `uf-gpon test-reset` to exercise the [initialization code](openwrt/gpon/reset_writer.c) against a register model in RAM. It checks lane selection, the poll, independent clock conditions, 125 MHz override release, MAC reset and the downstream decoder. Hardware initialization still needs a verified clock, transmitter inhibition and board-specific lane preparation. See the [test plan](openwrt/gpon/README.md#testing-the-reset-writer).

## Local identity

Run **`uf-gpon identity set`** on the OpenWrt RAM console to enter the technician-assigned GPON serial and `pon0` MAC. The [native driver](openwrt/gpon/README.md#native-onu-identity) stages console edits in RAM and can test the serial against synthetic messages. On this board, use `python3 -B openwrt/gpon/native_id.py salvar` on the PC to save the active profile and verify it after restart. It leaves the link down. Only the separate [stock editor](openwrt/gpon/README.md#stock-firmware-identity-editor) needs firmware 4.0.4.

Use `uf-id set serial` and `uf-id set label` at the board console to tag a test unit. Run `uf-id status` to see which fields are set without displaying their values. These inventory fields have no effect on the factory serial or GPON registration.

The [local profile](openwrt/README.md#local-identity) also controls the Linux bridge MAC, the access point MAC and its network name. All changes disappear on reboot.

## Wi-Fi options

The radio starts disabled. Stop the bench DHCP and HTTPS services with `/etc/init.d/uf-luci stop` before bridging to any other network. Disconnect that network before restarting the unit. The same [console controller](openwrt/wifi/uf-ap) supports two ways to connect the access point to an upstream router.

- **Ethernet** — `uf-ap on` starts the AP on channel 1. The default name is `UFiber-AP`. Use one LAN uplink to a router that provides DHCP.
- **Experimental wireless repeater** — `uf-ap repeat` adds a four-address station to the same bridge. It requires a compatible 2.4 GHz WDS access point. Keep all Ethernet ports disconnected in this mode.

Use `uf-ap status` to inspect the link and `uf-ap off` to restore the disabled profile. Read the [bench setup and test procedure](openwrt/README.md#5-test-wi-fi-separately) before enabling the radio. Client forwarding over WDS remains unverified.

## Try it without a board

On Linux, run the source tests from the repository root with Bash, Python 3.10+, GCC and `hexdump`. These tests use synthetic data and pseudoterminals. They require no downloads, credentials or hardware.

```sh
bash scripts/test.sh
```

To build the image, check the [host dependencies and radio database](openwrt/README.md) first. Run these commands from the repository root.

```sh
bash openwrt/build.sh --download
bash scripts/test.sh --full
```

The build produces `openwrt/UF-WIFI-RAM.uImage` and its device tree. The repository contains [reference hashes](openwrt/SHA256SUMS). Generated binaries stay local.

## Project layout

| Path | Purpose |
| --- | --- |
| [build.sh](openwrt/build.sh) | Prepare pinned upstream sources and build the recorded image or a separate RAM candidate |
| [ramfs.py](openwrt/ramfs.py) | Assemble the temporary filesystem and network configuration |
| [uf-id](openwrt/uf-id) | Edit inventory fields and local network settings for one boot |
| [uf-ap](openwrt/wifi/uf-ap) | Radio checks, access point and WDS controls |
| [recover.sh](openwrt/wifi/recover.sh) | Recover an existing AP or WDS session in the candidate image |
| [uf-ipoe](openwrt/gpon/uf-ipoe) | Wait for the first GPON grant, manage DHCPv4, routing and DNS on the ONU and reconnect after a newer grant |
| [rtl9607c_gpon.c](openwrt/gpon/rtl9607c_gpon.c) | Add read-only GPON and switch diagnostics to the Linux DSA driver |
| [rtl9607c_controller.c](openwrt/gpon/rtl9607c_controller.c) | Bind the switch register map, consume downstream messages, queue O5 replies and track provisioning changes |
| [rtl9607c_onu.c](openwrt/gpon/rtl9607c_onu.c) | Manage the GPON serial and Linux `pon0` MAC and handle Ethernet RX/TX for a provisioned service |
| [rtl9607c_channel.h](openwrt/gpon/rtl9607c_channel.h) | Inspect GTC status, decode downstream messages and validate replies against a controller's grant window |
| [rtl9607c_data.h](openwrt/gpon/rtl9607c_data.h) | Encode and decode switch tags and define the controller interface |
| [onu_activation.c](openwrt/gpon/onu_activation.c) | Process synthetic activation messages, grants, signal loss and timeouts |
| [guarded.py](openwrt/gpon/guarded.py) | Verify the image, boot it in RAM or query an existing session |

## Contributing

Include the board revision, image hash, expected behavior and observed result. Keep raw logs, private keys, passwords, MAC addresses, serial numbers, calibration data and flash dumps out of issues and commits. The directories `private/` and `work/` are ignored by Git.

This is an independent project. Files with SPDX identifiers retain their stated licenses. The kernel monitor uses GPL-2.0-only. See the [MediaTek firmware notice](openwrt/wifi/LICENSE.mt7603) for the radio firmware used during the build.
