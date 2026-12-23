# UF-WIFI rev. A · Service and recovery verification

**RAM 5ea9a3a5 · 22 December 2026** · [Backlog of the 29 open items](../../planning/BACKLOG.md) · [Roadmap](../../planning/ROADMAP.md)

The new image passed the rebuild and the software tests. The virtual controller resumed service after four failures. The physical GPON connection remains unproven. There was no access to the serial, the flash or a real OLT. The last known installed version is `9c457380`. In the last RAM test documented on the board, with `fc70664e`, the optical path was off. **Keep the fiber disconnected.**

## GPON service state

The [ONU driver](../../../openwrt/gpon/rtl9607c_onu.c) receives from the provider an observation of the GEM encryption state, separate from the declaration made by the scheduler. The reading must match the session, revision, generation, ONU-ID, Alloc-ID, GEM and the RX and TX flow identifiers. The controller checks the validity of the generation before and after the reading. A withdrawn generation cannot be accepted in a new attempt.

The [virtual device](../../../openwrt/gpon/vm/tables.h) supplies the observation used in the tests. The code checks the sample after programming the tables, after publishing the service before releasing the link and when revalidating the service. The test repeated the 15 failures below at the three moments, totaling **45 rejection cases**.

| What changed | Cases per moment |
| --- | ---: |
| Session, revision or generation | 3 |
| ONU-ID, Alloc-ID, GEM, RX SID or TX SID | 5 |
| Unknown, mismatched or out-of-domain state | 3 |
| Read error, generation expired during the query, partial reading or invalid positive return | 4 |

Without a reader, a known state is rejected. The unknown state remains available for diagnostics as `criptografado=?`, and the comparison stays pending. In another test, the virtual reader confirmed the active state and then changed only the observed state. The controller withdrew the service. The board still needs an independent source for this reading. No test has proven encryption of traffic on the fiber.

## IPv4, DMA and LAN

The [test on the virtual kernel](../../../openwrt/gpon/vm/verify.sh) kept IPv4 on `pon0` and on VIDs 0, 202, 303, 600 and 4083 during an OMCI change. The driver rejected the untagged grant until the last address was removed from the main interface. Each VLAN stayed blocked while it retained IPv4 from the previous session. Cleanup on another interface with the same VID did not release the ONU's VLAN. Replacement with a new interface and static configuration after cleanup worked. The `uf-gpon wan` diagnostic remains specific to VLAN 600.

The test recorded 44 entries into O5, including 38 attempts with management channel failures. There were nine TO1 expirations and six interrupt failures in the virtual script. The test verified nine old management descriptors, nine data TX discards, four simulated data DMA failures, 60 old RX frames, four attempts without service and 18 input rejections. The simulation does not establish the format or the timing of the physical GMAC.

In the 11 IP rounds, the 352 UDP datagrams of 1,024 bytes came back. 32,768 TCP bytes per direction were transferred in each round. The round-trip medians ranged from 0.048 to 0.202 ms and the 95th percentiles from 0.143 to 0.426 ms. The aggregate rate of the TCP load was 19.05 Mbit/s sending and 81.36 Mbit/s receiving. The times include emulator scheduling. They do not serve as a performance reference for the fiber.

On the [isolated bridge](../../../openwrt/test_bridge.py), the first test failed on LAN2 when sending a frame right after reactivation, without waiting for forwarding confirmation. The routine now waits for the forwarding state and the active link before sending. Four virtual ports and an Ethernet interface representing the AP received five DHCP leases. On the 20 directed paths, the 480 frames of 64, 512 and 1,514 bytes arrived in order, with no copies on other ports or on the PON. Radio association remains pending.

## Local validation

The recoveries ZIP (`artifacts/QEMU-5ea9a3a5.zip`) contains only the four v4 records of the run. The [verifier](../../../openwrt/offline.py) of the extracted kit returned 0 for the series and for each file on its own. The eight active readings agreed with the fictitious profile in clear mode. The MIPS client received eight DHCP leases on VLAN 600.

| Simulated failure | Session | Generation | TX pending at failure | RX discarded without service | Residual IPv4 |
| --- | --- | --- | ---: | ---: | ---: |
| Loss of signal | 101 → 102 | 11 → 12 | 1 | 1 | 1 |
| Loss of power confirmation | 102 → 103 | 72 → 73 | 1 | 1 | 1 |
| Loss of isolation | 103 → 104 | 73 → 74 | 1 | 1 | 1 |
| Supervision expired | 104 → 105 | 74 → 75 | 1 | 1 | 1 |

The generation advanced from 12 to 72 during additional grant tests in session 102. The power failure simulated the loss of an electrical confirmation with the controller still powered. A real power cut would require another boot and another evidence record.

| Check | Result |
| --- | --- |
| Local rebuild | Identical image, DTB and manifest. The `unit_address_vs_reg` warning for `/soc` persists. Translation and the 23 register regions passed the structural check. |
| Full and quick suite | 215 and 193 tests passed. There is overlap between the suites. |
| Emulated MIPS programs | 38 tests passed, including LuCI. The guest kernel that exercises the driver is x86-64. |
| [OMCI profile](../../../openwrt/omci_profile.py) | 13 fictitious requests in ten classes. The tests compare read masks and widths with the C code. Order, content and acceptance by the OLT remain open. |
| [Optical measurements](../../../openwrt/measurements.py) | Fictitious example with maximum errors of 0.3 dB in RX and 0.2 dB in TX, uncertainty already included. The ranges follow the UF-WIFI [guide](https://dl.ui.com/qsg/UF-WIFI/UF-WIFI_EN.html) and [datasheet](https://techspecs.ui.com/uisp/fiber/ufiber-wifi?s=us). The example's tolerances do not count as calibration. |
| [LAN diagnostics](../../../openwrt/gpon/link_check.py) | Artificial samples at both ends cover interface replacement, link flapping, errors, discards and duplicate responses. The `--portas` test gathered four artificial reports. The routine detects missing or repeated ports, image replacement, lost responses and mismatch between the link mask and the identified port. The verifier flags a forced link, an inactive port and speeds outside the 10, 100 and 1,000 Mbit/s options of the [Ubiquiti guide](https://dl.ubnt.com/qsg/UF-WIFI/UF-WIFI_BR.html). An Ethernet failure preserves the optical data already read. The current board has not yet supplied these samples. |
| Kit | Two identical generations. Manifest and 54 files checked in the extracted copy. |

## Coverage by item

The table distinguishes partial verification from bench acceptance. The records correspond to the [CSV](../../planning/BACKLOG.csv) and to the [backlog](../../planning/BACKLOG.md) criteria. For 27 items there is local evidence of preparation, simulation or software testing. The other two require console access or a board restart cycle. No item was closed by simulation.

| Open item | Evidence from this round |
| --- | --- |
| [GPON-01](../../planning/BACKLOG.md#gpon-01) | No attempt to access the serial port. |
| [GPON-02](../../planning/BACKLOG.md#gpon-02) | PC · The reader kept the invalid byte warning and the prompt in test data. |
| [GPON-03](../../planning/BACKLOG.md#gpon-03) | PC · Identical rebuild and CRC of the RAM load checked by simulation. |
| [GPON-04](../../planning/BACKLOG.md#gpon-04) | PC · 23 register regions, GPIO, radio and configuration without MTD checked in the image. |
| [GPON-05](../../planning/BACKLOG.md#gpon-05) | PC and emulated MIPS · Artificial readings, ubus service and LuCI responses checked. |
| [GPON-06](../../planning/BACKLOG.md#gpon-06) | Virtual LAN · 20 paths and 480 frames after return. Four artificial reports passed the check. |
| [GPON-07](../../planning/BACKLOG.md#gpon-07) | No restart and no change to the installed version. |
| [GPON-08](../../planning/BACKLOG.md#gpon-08) | Local code · Parameters of the archived script identified in check_init.py. The physical revision remains unknown. |
| [GPON-09](../../planning/BACKLOG.md#gpon-09) | QEMU · Loss of power or of inhibit and block after uncertain shutdown exercised. |
| [GPON-10](../../planning/BACKLOG.md#gpon-10) | QEMU · SMBus reads of the simulated RTL8290 and eight bus failures exercised. |
| [GPON-11](../../planning/BACKLOG.md#gpon-11) | QEMU · Power confirmation, controlled lane preparation and seven startup failures exercised. |
| [GPON-12](../../planning/BACKLOG.md#gpon-12) | PC · Fictitious power levels with a maximum error of 0.3 dB in RX and 0.2 dB in TX. Limits and LOS checked. |
| [GPON-13](../../planning/BACKLOG.md#gpon-13) | QEMU · 24 failures after reset rejected before O2. Physical reference pending. |
| [GPON-14](../../planning/BACKLOG.md#gpon-14) | CPU simulation · Clock and reset sequence with artificial controls checked. |
| [GPON-15](../../planning/BACKLOG.md#gpon-15) | QEMU · LOS, LOF and LOM alarms and five interrupt route failures exercised. |
| [GPON-16](../../planning/BACKLOG.md#gpon-16) | QEMU · Mixed Ethernet and OMCI DMA, metadata, 1,980-byte reception and six configuration failures tested. |
| [GPON-17](../../planning/BACKLOG.md#gpon-17) | QEMU · NAPI saturation, simultaneous interrupts, two reactivation races and stop simulated. |
| [GPON-18](../../planning/BACKLOG.md#gpon-18) | QEMU · 4,096 VLAN entries, five port checks and 20 bus failures exercised. |
| [GPON-19](../../planning/BACKLOG.md#gpon-19) | PC · Fictitious test profile checked. The real OLT has not yet been identified. |
| [GPON-20](../../planning/BACKLOG.md#gpon-20) | PC · Record format tested with attenuation and the ability to measure bursts declared in fictitious data. |
| [GPON-21](../../planning/BACKLOG.md#gpon-21) | QEMU · 44 entries into O5, including 38 management channel failure tests. |
| [GPON-22](../../planning/BACKLOG.md#gpon-22) | PC · Simulated request in O5, provider failure and handling without repetition tested. Real method undefined. |
| [GPON-23](../../planning/BACKLOG.md#gpon-23) | PC and QEMU · 13 OMCI requests in ten classes and basic and extended formats exercised. |
| [GPON-24](../../planning/BACKLOG.md#gpon-24) | QEMU · 45 GEM read failures rejected and eight virtual reads in clear mode checked. |
| [GPON-25](../../planning/BACKLOG.md#gpon-25) | QEMU · 352 of 352 UDP responses and 32,768 TCP bytes per direction in the 11 rounds. |
| [GPON-26](../../planning/BACKLOG.md#gpon-26) | QEMU and emulated MIPS · Eight DHCP leases on VLAN 600 and blocking of the old IPv4 on pon0 and five VLANs. |
| [GPON-27](../../planning/BACKLOG.md#gpon-27) | QEMU · Four failures and recoveries checked individually and in sequence with no mismatches. |
| [GPON-28](../../planning/BACKLOG.md#gpon-28) | Isolated bridge · The interface that stands in for the AP exchanged 192 frames on eight paths. Radio without a physical test. |
| [GPON-29](../../planning/BACKLOG.md#gpon-29) | PC · Reproducible kit, hashes and records verified. The 29 bench criteria remain open. |

## Local files

| File | Bytes | SHA-256 |
| --- | ---: | --- |
| `openwrt/UF-WIFI-RAM.uImage` in this version's kit | 4,131,575 | `cd14e6989b63e0440254b2d35b3fa7a24fc5aa0b16f53fd5c5d183af791ea4f3` |
| `openwrt/UF-WIFI.dtb` in this version's kit | 9,511 | `165a7f1f481afd0eafda51b4c2d3cef7c5157bd3b8fd56f674b59fbac6335b9c` |
| RAM kit (`artifacts/UF-WIFI-RAM-5ea9a3a5.zip`) | 4,243,322 | `dc922e23af29320c32e73cf5de57739b23b2e20092836bd6d58bc1940a01c08f` |
| Four recoveries (`artifacts/QEMU-5ea9a3a5.zip`) | 10,915 | `cee58699e6309a5a6ed65f9d66a389ecc32d11803f61db1e2782ff2b6a116c1e` |

To repeat the comparisons from the repository root, use the files of the same version.

```sh
python3 -B openwrt/offline.py --serie-qemu openwrt/history/artifacts/QEMU-5ea9a3a5.zip --json
python3 -B openwrt/offline.py --perfil-omci openwrt/gpon/exemplo-perfil-omci.json --json
python3 -B openwrt/offline.py --medicoes openwrt/gpon/exemplo-medicoes.json --json
```

The [testing documentation](../../../openwrt/README.md) describes the build, MIPS and QEMU dependencies. To generate another series, use `python3 -B openwrt/gpon/test_vm.py --recoveries nova-serie.zip` with a name still unused. The [bench guide](../../bench/BENCH-GUIDE.md) explains the fields and the limits of the comparisons.

The [model guide](https://dl.ui.com/qsg/UF-WIFI/UF-WIFI_EN.html) and the [UFiber family datasheet](https://dl.ui.com/ds/uf_gpon.pdf#page=13) specify the interfaces and power ranges. These documents do not confirm the part revision or the electrical polarity of TXDIS and TXPWR on the bench unit. Physical integration remains conditional on transceiver identification, power control and TX blocking, confirmation of the optical path and the MAC, integration of the GMAC queues and interrupts and validation with an authorized OLT. The local tests do not change the status of the 29 bench checks.
