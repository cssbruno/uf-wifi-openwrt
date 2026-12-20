# UF-WIFI bench results

The project maintains one RAM image. This report separates the host verification of the English build from measurements made on the same board during development. The UF-WIFI had no fiber connected during any of these tests.

## Current build

| Check | Result |
| --- | --- |
| Image | `UF-WIFI-RAM.uImage`, 4,125,995 bytes, CRC32 `13a19512` |
| Device tree | `UF-WIFI.dtb`, 9,451 bytes. Its SHA-256 matches the tree used in the hardware session |
| Rebuild | Image, device tree and [checksums](SHA256SUMS) matched byte for byte on a local rebuild |
| Kernel | Linux 6.18.68 for big-endian MIPS32r2, with the read-only GPON monitor built into DSA |
| Initramfs | 410 entries. Radio disabled, no embedded Wi-Fi key, no saved identity profile, no flash tools or remote administration server |
| Hardware validation | The current image has only been tested on the host |

The build checks the compiled monitor for the `regmap_read` dependency and rejects register write helpers. It also checks the compiled GPIO validation and the early return in the generic regmap debugfs registration function. The [image verifier](image.py) checks CRCs, the load addresses, the embedded kernel configuration, radio files, device tree and initramfs.

### Offline validation

The source suite passed 67 tests and the full suite passed 87. A separate MIPS user-mode run passed 17 inventory, Wi-Fi and Ethernet tests and five GPON tests. These exercised the image's ucode interpreter and ubus daemon with synthetic driver data. A ready sample followed by an unconfirmed reset returned no stale downstream fields. Malformed input caused the service query to fail.

In a separate [bridge test](test_bridge.py), the image's MIPS BusyBox changed the MAC twice on a running Linux bridge in an isolated network namespace. An independent kernel query confirmed each change and the restoration of the original address. This test simulated the board filesystem and LAN carrier readings. The new identity controls still need a hardware test on the UF-WIFI.

The packaged reset test passed with the two synthetic debugfs files removed. Its memory model recorded both masked updates and the downstream decoder returned the expected synthetic values. The kernel build compiled the [reset writer](gpon/reset_writer.c) against the Linux regmap API. The linked kernel contained no `uf_reset_mac` symbol and the live monitor still imported only the read operation from regmap.

The C decoder and reset simulation also passed as big-endian MIPS executables. The offline factory-code check matched both preparation paths on 4.11.1 and 4.0.4. Reanalysis of the nine saved v3 readings still showed no reset completion. Those readings came from the earlier hardware run below.

## Hardware observations

The original bench image was 4,117,147 bytes with CRC32 `6d5654a6`. The current image includes the WDS controller and the local GPON service and has a different checksum. The original transfer used YMODEM over a CP2102 at 115200 baud. U-Boot checked the image header and RAM CRC before launching Linux. The test did not write the NOR flash.

| Component | Observation |
| --- | --- |
| CPU | Two MIPS interAptiv cores, two hardware threads per core, four logical CPUs online |
| Memory | 256 MiB installed. Linux reported 251,880 KiB usable and roughly 188–195 MiB available during sampling |
| Storage | 32 MiB SPI NOR. The RAM system exposed no `/proc/mtd` |
| SoC temperature | 55–57 °C during sampling. The kernel listed a 105 °C critical trip point. These readings describe the SoC only |
| Watchdog and LEDs | The watchdog device nodes existed. The test did not open them. Only `mt76-phy0` appeared in the LED class. Front-panel LEDs and the reset button remain unmapped |

### Ethernet

The switch detected a single link on logical `lan3`. The bridge learned the PC address on that port. Both ends reported 1 Gb/s full duplex and no RX or TX errors. Three IPv6 link-local pings succeeded. During a later check the link was still active, but the host had lost its link-local address, so the program sent no more pings. The PC kept its normal internet route.

The four copper ports share `br-lan`. The kernel includes 802.1Q, VLAN filtering, IGMP snooping, IPv6 and FQ-CoDel. The bridge reported VLAN filtering, multicast snooping and STP disabled. Use a single uplink to avoid loops. The physical socket order, throughput and internet connectivity remain unverified.

### Wi-Fi

The MT7603 negotiated a 2.5 GT/s PCIe link using GPIO 40 as its active-low reset. The radio driver read calibration data from the board. The eFuse MAC address had the group bit set on this unit, so mt76 selected a locally administered unicast address at boot. The [radio checks](wifi/uf-ap) compare EEPROM and eFuse data and inspect the chip ID, power, temperature and crystal fields.

An earlier AP test reached `ENABLED` in hostapd. The PC saw `UFiber-AP` on channel 1 with WPA2. No client associated during that test. The Ethernet measurements above came from a separate session with the radio disabled.

The radio advertised HT20/HT40, MCS 0–15, AP/VLAN and up to four interfaces sharing one 2.4 GHz channel. The AP and station must use matching beacon intervals. The [interface test](gpon/pair_check.py) created both interfaces and the driver accepted a four-address station. Both interfaces remained down and were removed afterward. Transparent WDS also requires the upstream AP to support four-address frames. See the [OpenWrt discussion of WDS](https://lists.openwrt.org/pipermail/openwrt-devel/2015-August/008893.html).

The OpenWrt [wpad package](https://git.openwrt.org/openwrt/openwrt/tree/package/network/services/hostapd/Makefile) supplies both hostapd and wpa_supplicant. The current image includes both symlinks at boot. The live inventory checks the wpad hash and client link without changing the filesystem. The earlier bench inventory reported SAE, 802.11r, automatic channel selection and OWE. WPS, EAP and mesh were not advertised.

The [controller tests](test_wifi.py) exercised wired and WDS setup, invalid input, cable detection, mismatched association details, interruption, key removal and a retry after failure. They ran on the host and under MIPS user-mode emulation with simulated network responses.

No hardware test has demonstrated wireless repeating, roaming, a DHCP lease over Wi-Fi or routed internet access. The image includes a DHCP client but omits dnsmasq, relayd, Netfilter, PPP, WireGuard, LuCI and SSH.

### GPON

The Linux device tree contained 64 matching nodes. Only the initrd start and end properties were added under `/chosen`. GPIO mask `0x0000031f` was confirmed. Both I²C controllers were disabled. There was no `pon0`, direct GPIO or I²C device, `/dev/mem`, generic regmap register dump or pinmux selection file.

Three captures with three readings each returned the same MAC version and reset fields. The ubus status method agreed with the last sample in both captures that included the service.

| Field | Original factory firmware | Native monitor |
| --- | --- | --- |
| GPON MAC version | `0x11110320` | `0x11110320` |
| `RST_DONE` | 1 | 0 |
| `SOFT_RST` | 0 | 0 |
| ONU state | O1 with no fiber | Unavailable |

The [driver notes](gpon/README.md) explain why the reader stops at this point and what the reset simulation checks. A link bit, a version number or an O1 observation cannot establish working GPON service.
