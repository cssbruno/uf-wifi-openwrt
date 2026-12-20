# UF-WIFI bench results

The project maintains one RAM image. This report separates the host verification of the English build from measurements made on the same board during development. The UF-WIFI had no fiber connected during any of these tests.

## Current build

| Check | Result |
| --- | --- |
| Image | `UF-WIFI-RAM.uImage`, 4,130,091 bytes, CRC32 `7fc2adf8` |
| Device tree | `UF-WIFI.dtb`, 9,451 bytes. Its SHA-256 matches the tree used in the hardware session |
| Rebuild | Image, device tree and [checksums](SHA256SUMS) matched byte for byte on a local rebuild |
| Kernel | Linux 6.18.68 for big-endian MIPS32r2, with the read-only GPON monitor built into DSA |
| Initramfs | 410 entries. Radio disabled, no embedded Wi-Fi key, no saved identity profile, no flash tools or remote administration server |
| Hardware validation | Booted from RAM on the UF-WIFI. Verified the device tree, passive lane, MAC, clock and transmitter readings, CPU simulation and a local Ethernet link |

The build checks the compiled monitor for the `regmap_read` dependency and rejects register write helpers. It also checks the compiled GPIO validation and the early return in the generic regmap debugfs registration function. The [image verifier](image.py) checks CRCs, the load addresses, the embedded kernel configuration, radio files, device tree and initramfs.

### Offline validation

The source suite passed 85 tests and the full suite passed 105. A separate MIPS user-mode run passed 17 inventory, Wi-Fi and Ethernet tests and seven GPON tests. These exercised the image's ucode interpreter and ubus daemon with synthetic driver data. A ready sample followed by an unconfirmed reset returned no stale downstream fields. Malformed input caused the service query to fail.

In a separate [bridge test](test_bridge.py), the image's MIPS BusyBox changed the MAC twice on a running Linux bridge in an isolated network namespace. An independent kernel query confirmed each change and the restoration of the original address. This test simulated the board filesystem and LAN carrier readings. The new identity controls still need a hardware test on the UF-WIFI.

The packaged initialization test passed with all synthetic debugfs files absent. Its memory model verified lane selection, polling, one masked clock update and two masked reset updates. It also tested all 288 single-bit clock changes between readbacks and both lost and ignored updates. The decoder returned the expected synthetic downstream sample. The kernel build compiled the [initialization and reset code](gpon/reset_writer.c) against the Linux regmap API. A positive lane poll with no independent lock evidence stopped the test before its finish callback or any MAC write. The linked kernel contained none of the clock or MAC writer functions. The live monitor imported only the read operation from regmap.

The C decoder and reset simulation also passed as big-endian MIPS executables. The offline factory-code check matched both preparation paths on 4.11.1 and 4.0.4. It also identified the [software zero path](gpon/README.md#why-a-zero-tx-reading-is-inconclusive) in all three RTL8290 module files. Reanalysis of the nine saved v3 readings still showed no reset completion. Those readings came from the earlier hardware run below.

## Hardware observations

The original bench image was 4,117,147 bytes with CRC32 `6d5654a6`. Both that image and the current build used YMODEM over a CP2102 at 115200 baud. U-Boot checked the image header and RAM CRC before launching Linux. Neither test wrote the NOR flash. The inventory below includes earlier observations on this unit.

| Component | Observation |
| --- | --- |
| CPU | Two MIPS interAptiv cores, two hardware threads per core, four logical CPUs online |
| Memory | 256 MiB installed. Linux reported 251,880 KiB usable and roughly 188–195 MiB available during sampling |
| Storage | 32 MiB SPI NOR. The RAM system exposed no `/proc/mtd` |
| SoC temperature | 55–57 °C during sampling. The kernel listed a 105 °C critical trip point. These readings describe the SoC only |
| Watchdog and LEDs | The watchdog device nodes existed. The test did not open them. Only `mt76-phy0` appeared in the LED class. Front-panel LEDs and the reset button remain unmapped |

### Ethernet

The current image negotiated 1 Gb/s full duplex on logical `lan3` and replied to three of three local IPv6 pings. The peer address matched before and after the test.

On the preceding build the first host test could not verify the Ethernet neighbor after sending its pings. The cause is unknown. The next check matched the neighbor to the bridge, received three replies and found zero RX and TX errors. The [link test](gpon/link_check.py) now rejects a conflicting neighbor before sending pings and requires a resolved matching address after the test. The updated test received three of three replies. The host retained its addresses and routes.

An earlier build also passed the ping test on `lan3` with no RX or TX errors. During a follow-up the link was still active, but the host had lost its link-local address, so the program sent no more pings.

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

On the current build, all three startup readings after the simulation reported `sds0_mode=0x1f rst_done=0 soft_rst=0`. The local ubus service agreed with the final MAC reading. The host returned status 2 and skipped downstream optical fields. The three preceding builds (CRC32 `521a7926`, `82537814` and `c7b7030b`) returned the same selector and reset flags. Nine earlier readings confirmed the same MAC and reset flags but did not measure the selector.

The [factory code check](gpon/check_init.py) found an off selection (`0x1f`) followed by GPON (`0x08`) on lane 0 in both preparation paths on both firmware versions. This is a static comparison. The factory hardware session did not record the lane selector. The current observation identifies a missing prerequisite without proving why the lane is off or whether changing its mode would complete reset.

The initialization simulation ran on the board's MIPS processor between the two digital captures below. The physical reset bits and switch masks matched before and after the run. The simulation used an independent register model with the same initial mode, reset flags and 125 MHz override observed here. Only the model cleared the clock selector and performed the two MAC reset updates. It did not request a physical reset.

| Field | Original factory firmware | Native monitor |
| --- | --- | --- |
| GPON MAC version | `0x11110320` | `0x11110320` |
| Lane 0 mode | No live measurement | `0x1f` (off) |
| `RST_DONE` | 1 | 0 |
| `SOFT_RST` | 0 | 0 |
| ONU state | O1 with no fiber | Unavailable |

The [driver notes](gpon/README.md) explain why the reader stops at this point and what the reset simulation checks. A link bit, a version number or an O1 observation cannot establish working GPON service.

### Clock and transmitter readings

The [paired comparison](gpon/README.md#compare-the-hardware-across-a-simulation) took three digital samples before the initialization simulation and three afterward. The two reports were saved seven seconds apart. They matched apart from the timestamps. All six samples also agreed with the digital readings on the preceding build (CRC32 `521a7926`). The fiber stayed disconnected and the radio stayed off.

| Source | Reading | Interpretation |
| --- | --- | --- |
| Linux clock framework | Reference 25 MHz, CPU 900 MHz, memory 600 MHz, LXB bus 200 MHz | The device tree supplies the reference rate. Linux did not report a GPON PLL lock indication |
| Pin routing | GPIO 2 (TXDIS) and GPIO 4 (TXPWR) both had `gpio=0 dir=0 data=1` | Neither GPIO route was selected. Bank data cannot establish the electrical state of either signal |
| 125 MHz control | `force125=1 value125=1` | The override and its value bit were both set |
| Other clock controls | `stop=0 force155=0 value155=0 force_clk=0 value_clk=0 force_gmii=0 value_gmii=0` | Clock stop and the other three overrides were clear. This gives no frequency or lock measurement |
| Digital reset controls | `rstb=1 gpon_rstb=1 ana_rstb=1 inf_rstb=1 rx_rstb=1 tx_rstb=1` | These fields are separate from the MAC completion bit, which remained clear |
| Transmitter controls | `txdis_sel=0 txdis_oe=0 txdis_inv=0 txdis_force=0 ben_oe=0 ben_inv=0 ben_cfg_inv=0 txsd_force=0 txsd_inv=0` | The TX disable and burst enable output-enable bits were clear. The actual state of the optical transmitter remains unknown |

**The 125 MHz override remained selected throughout the RAM test.** Both factory versions contain a conditional step that clears this selector after a positive lane poll before the last attempt. The monitor found lane 0 off, so it could not observe that transition. The reading establishes a baseline for comparison. It cannot establish the cause of the incomplete MAC reset or justify forcing a clock change.

The [offline metadata check](gpon/README.md#identify-the-driver-selected-by-the-factory-script) matched the RTL8290 module selection in the 4.11.1 startup script. This predicts the branch for the backup’s file names and leaves the physical chip revision unconfirmed.

The factory helper requests GPIO routing for both pins. The RAM session observed a different routing state. Applying the GPIO data bits to the peripheral signals would give an unsupported conclusion about the laser. The test left the pins, lane selection, clocks and reset controls untouched. Physical initialization still requires a verified clock source and independent evidence that the transmitter remains inhibited through startup. See [remaining bench work](gpon/README.md#remaining-bench-work).
