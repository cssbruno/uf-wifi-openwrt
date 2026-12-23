# UF-WIFI rev. A · Offline test of image 9bdd34fa

**Result of 22 December 2026** — on the service change, the virtual GMAC discarded 60 old PON frames and preserved the copper frame. The new session reused the same reception flow and VLAN 600. The test was run on the PC, without access to the board, the physical serial, the flash or the OLT.

## Reception before and after the change

The MIPS image uses the GMAC's 1,024-position ring. Before publishing the grant, the driver marks all already completed descriptors. NAPI checks the address, size, segmentation and end-of-ring marker. The mark is only cleared when the position is rearmed. Copper frames go on to DSA. Those from port 5 need an active generation and a valid SID, delivery reason and VLAN.

To prevent frames of the old session from waiting in a queue of the lower interface, the PON uses immediate delivery to `pon0`. This path does without packet aggregation by GRO, redirection by RPS and generic XDP. Copper reception keeps the original path. The effect on board performance still needs to be measured.

The QEMU test used a Linux x86-64 kernel, the driver's common code and a simulated ring with 64 positions. NAPI processed up to 16 descriptors per round.

| Positions | Condition | Result |
| ---: | --- | --- |
| 60 | PON frames ready before the new grant, including after the gap | Discarded before delivery to `pon0` |
| 1 | Position still free at the session change | Accepted a new frame after the grant |
| 1 | Copper frame in the same queue | Went through the LAN path |
| 2 | Address altered in one descriptor and end marker inverted in another | Discarded before classification, with restoration of the descriptors |

The following pass accepted another new frame in a position that previously held old traffic. The tests also rejected direct injection through the lower interface, wrong flow, management reason, improper destination, invalid VLAN, use of the memory reserve and native frame above the limit.

## Results of the run

| Test | Result |
| --- | --- |
| PC | 192 full tests and 170 in the quick suite, with overlap. The C tests for core, activation, channel and storage passed with AddressSanitizer and UndefinedBehaviorSanitizer. |
| MIPS and bridge | 38 tests on MIPS, including LuCI. The separate test on an isolated network verified DHCP, drop and return of four links, AP pair and PON isolation. |
| PON reception | 864 frames accepted, 60 old, 3 with inactive service and 18 rejected at admission. Descriptor errors and injections outside the ring are not included in these totals. |
| PON transmission | 904 publications, 896 valid completions, eight discards and nothing pending at the end. One full queue and four induced failures. |
| OMCI | 49 requests admitted and 37 responses with confirmed completion. Nine discards due to revision, two resumptions without interrupt and two expired deadlines. |
| Virtual activation | Five automatic entries into O5, nine expired TO1 deadlines, 3 events handled by the monitor and five interrupt failures. |
| Local traffic | Ten rounds on `pon0`, `pon0.303` and `pon0.600`. Check of MTU, routes, local DNS and administration isolation. |
| UDP | 320 responses to 320 transmissions of 1,024 bytes. Median per round of 0.039 to 0.058 ms and 95th percentile of 0.083 to 0.151 ms. |
| TCP | 327,680 bytes per direction. Aggregate rate of 57.11 Mbit/s outbound and 177.20 Mbit/s inbound in the virtual machine. |

### Signal, power and isolation failures

Each failure stopped UDP delivery and removed the route. In each interval, a frame received without service was discarded. A pending transmission was withdrawn without counting as a valid completion. The count of accepted frames remained stable until the new reading at rest. Traffic came back after reopening the VLAN.

The extracted kit compared seven service captures and the three recovery sequences. Encryption remained without confirmation before and after each failure. The v3 verifier identified tampered samples with RX advancing during the pause or with TX still pending. The v1 and v2 formats passed the checks that their fields allow.

## Checked files

| File | Bytes | SHA-256 |
| --- | ---: | --- |
| RAM image in the version kit (`artifacts/UF-WIFI-RAM-9bdd34fa.zip`) | 4,130,087 | `1a442b7fdd76177dc46b53984fcb39f767a2bf1a56b295c9282996f0658ef1f1` |
| `openwrt/UF-WIFI.dtb` in this version's kit | 9,511 | `165a7f1f481afd0eafda51b4c2d3cef7c5157bd3b8fd56f674b59fbac6335b9c` |
| RAM kit (`artifacts/UF-WIFI-RAM-9bdd34fa.zip`) | 4,225,198 | `be2f5e8ffce2f6032b1a05ea56ea3af7584c0b44e994faa63742da779fdfc836` |

The rebuild reproduced the image, the tree and the manifest byte for byte. The compiler warning about the missing address in the name of the `/soc` node continues. Two generations of the ZIP were identical. The check of the 48 files passed. The verifier rejected a copy of the image with one bit altered and an unexpected field in the JSON.

To check the fictitious example without USB, run it in the folder extracted from the kit.

```sh
sha256sum -c SHA256SUMS
sh onu-id offline --recuperacao openwrt/gpon/exemplo-recuperacao.json --json
```

## Limits and return

The [29 physical checks](../../planning/ROADMAP.md) remain open. Stages 16 to 18, 24 and 27 gained software coverage. Detection of old frames only covers descriptors already completed during the check. The physical scheduler needs to block and empty the old flow. Board behavior, deadlines, electrical control and calibration of the transceiver, optical path synchronization and OLT registration still depend on the bench. The [guide](../../bench/BENCH-GUIDE.md) describes the counters and the check procedure.

The known installed version is still `9c457380`. Keep the fiber disconnected. After a future test in RAM, confirm on restart the return of the installed version, the profile and the LAN.
