# UF-WIFI bench results

The measurements of this project, newest images first in each part. They are a record: each one holds for the build that it names, not for the image of today. For what works now, see [project status](../STATUS.md).

The router is [installed in bank 1](../INSTALL.md#first-installation). Older results and the isolated GMAC checks below refer to one-time RAM images sent over the serial console. Build `5854ce38` stayed in O5 for at least 213 seconds on a live line. Optical power, longer operation and internet access remain unverified.

## LuCI update to a7db3d12

On 28 December 2026 the ninth wired LuCI update wrote `a7db3d12` (6,189,127 bytes, label `cf83741a22c1`). Two builds matched byte for byte. The [RX1 management checks](../driver/RX-RING.md#rx1-management-frames) passed on the host and emulated MIPS. LuCI received all 12 parts, verified both CRCs and reported completion of the bank 1 write at 19:26:24 local time, after starting at 19:25:30.

The owner reported that the LEDs were lit and the direct Ethernet cable was still connected when the panel first failed to return. The last observed DHCP renewal was at 19:26:21. At 19:27:38 the PC had no ARP or HTTPS reply. There was no serial capture of this first restart and the volatile logs did not survive. Its cause is unknown.

The owner disconnected the cable later. At the cold start recorded from 19:35:33 without fiber, U-Boot checked the image at `95030000`, started Linux and opened the bridge. All four LAN ports were then down. After reconnection, `lan4` came up at 1 Gb/s full duplex and entered forwarding. HTTPS responded at 19:37:22 and LuCI confirmed `a7db3d12` at 19:37:27. No other image was written.

With the LAN initially disconnected, the first three orders failed with `-11`. By 113.95 seconds, the shared GMAC check passed. At 135.10 seconds the driver reported two failed signal checks with `-67` while the fiber was disconnected. The LAN had no reported errors or drops.

At 19:40:00 the same image was restarted once through LuCI, with LAN4 connected throughout and the fiber still disconnected. The serial console recorded the restart at 19:40:11, U-Boot at :13, checksum at :15, kernel at :17 and LAN4 at :33. DHCP completed at 19:40:40.964 and HTTPS answered at 19:40:41. The 41 seconds include the delay before restarting. At 29.57 seconds of kernel uptime the last order still showed `-11` even though a fresh Ethernet reading already showed `shared=matched`. The later signal check failed as expected without fiber. The earlier active-line measurements used LAN2. This run cannot distinguish an effect of the port, a transient boot failure or an interaction with GPON.

## LuCI update to 5854ce38

On 28 December 2026 the eighth wired LuCI update installed `5854ce38` (6,190,423 bytes, label `f9039ad196e1`). Two builds matched byte for byte. LuCI checked 12 parts and both CRCs. The bank 1 write ran from 19:14:03 to 19:14:58 local time. HTTPS returned at 19:15:25 and the Update page confirmed the new CRC at 19:15:30.

At 455.66 seconds the previous image had recorded 34 entries into O5 and 34 deactivations. This build corrects the [Encrypted_Port-ID decoder](../features/INTERNET.md#o5-session-report) and records a summary on deactivation. At 33.81 and 247.02 seconds it reported the same single O5 entry, zero restarts and zero guard trips. The previous logs lack the message fields needed to attribute those stops to the decoder.

At 40.82 seconds both the OMCI receive counter and the ring 1 PON counter had advanced. Neither RX2 cursor movement nor an OMCI drop or CRC error appeared in the sample. The number of PON frames counted as inactive rose from 2 at 33.81 seconds to 24 at 247.02 seconds. The counters alone cannot identify the contents of those frames. No management requests or replies reached the DMA counters. Ethernet ran at 1 Gb/s full duplex with zero reported errors or drops. The WAN had no address.

## LuCI update to 0738625d

On 28 December 2026 the seventh wired LuCI update installed `0738625d` (6,187,031 bytes, label `69e944664720`). Two builds matched byte for byte. LuCI checked all 12 parts and both CRCs. The bank 1 write ran from 18:58:17 to 18:59:11 local time. HTTPS returned at 18:59:39 and the Update page confirmed `0738625d` at 18:59:43.

The previous image reached O5 12 times in 695.48 seconds. All 12 attempts stopped at the 250 ms RX2 check. The [new driver](../driver/RX-RING.md#rx2-readback) opens the empty management transmit queue immediately after checking the receive path. A valid incoming management request is still required for a reply. In the [host and emulated MIPS tests](../../tests/driver/test_omcc_duplex.c), the first valid request at 0, 249, 250, 251, 1,000 or 12,500 ms produced one reply in each case. All 15 invalid cases produced none.

At 20.06 seconds the board reported O5 with `tx_checks=1` and no LOS, LOF or LOM. The first stop occurred at 22.00 seconds. At 187.61 seconds there had been 14 entries into O5, 14 verified management TX openings and 13 stops with `last=deactivated phase=5`. The board was in O5 again. Each opening produced this pair of messages.

```text
GPON OMCC TX armed, RX2 supervised
GPON RX activity omci=0 drop=0 crc=0 pon1=0 err1=0 pos2=0 swept=0
```

No RX2 timeout or DMA fault appeared. The [activation handler](../../openwrt/gpon/onu_activation.c) decodes a matching or broadcast Deactivate_ONU-ID before the [controller](../../openwrt/gpon/rtl9607c_rxtx.c) reports this stop. The log gives no reason for the command. No OMCI request or reply was observed. The WAN had no address and `pon0` had no traffic. Ethernet negotiated 1 Gb/s full duplex. The `lan2` counters showed zero errors and zero drops at both 74.33 and 187.61 seconds.

## LuCI update to 2fa72b32

On 28 December 2026 the sixth wired update installed `2fa72b32` (6,188,071 bytes, label `b55c386702c6`). Two builds matched byte for byte. LuCI verified the file and both CRCs. The bank 1 write ran from 18:44:58 to 18:45:53 local time. HTTPS returned at 18:46:21 and the Update page confirmed `2fa72b32` at 18:46:26.

At 20.93 seconds the driver sampled O2 without loss alarms. At 27.87 seconds it reported O5 before the first stop at 29.26 seconds. At 198.23 seconds the report showed five entries into O5 and five stops, the last at 142.90 seconds. Each stop logged the same pair of lines.

```text
GPON DMA open check rx2-silent failed: -145
GPON RX activity omci=0 drop=0 crc=0 pon1=0 err1=0 pos2=0 swept=0
```

During each 250 ms observation the [OMCI counter samples](../features/INTERNET.md#rx-activity) did not increase. There was no corresponding change in PON-tagged traffic on ring 1, shared receive errors or the RX2 cursor. No completion had been swept between attempts. No WAN address or traffic on `pon0` appeared. Ethernet negotiated 1 Gb/s full duplex. The `lan2` receive drop count stayed at one from the 77.80-second sample to the 198.23-second sample. Both error counts stayed at zero.

On the host and emulated MIPS the [timing test](../../tests/driver/test_rx_ring.c) opened on a completion after 249 ms, reported a pending event at 250 ms and reproduced the silent timeout for a completion at 251 ms. A late completion could not satisfy the next session. These synthetic times do not measure the provider's response time. To distinguish a delayed message from a local routing problem, compare the OLT's receipt of the Configure_Port-ID acknowledgement and the timing of its first downstream OMCI request with the observation window.

## LuCI update to a80cd586

The fifth wired update installed `a80cd586` (6,187,463 bytes, label `43b8a381bef6`) on 28 December 2026. LuCI accepted 12 parts and confirmed both checksums. The write ran from 18:37:20 to 18:38:14 local time. HTTPS returned at 18:38:45 and LuCI confirmed the new checksum at 18:38:49.

The [RX2 gate](../driver/RX-RING.md#rx2-readback) now requires a fresh DMA completion before admission on this board when two readbacks agree on zero. The [host and MIPS tests](../../tests/driver/test_rx_ring.c) verified the successful path, rejected stale data and pending events as evidence of a new packet, and refused 15 injected faults. The [retirement tests](../../tests/driver/test_omcc_ring.c) checked the lifetime of the mode through a full stop.

The board reported O2 at 22.76 seconds, then O5 and a management stop at 25.06 seconds. At 357.13 seconds all eight O5 entries had ended with `GPON DMA open check rx2-silent failed: -145`. In each case the 250 ms observation ended without the selected descriptor returning and without an RX2 event pending at the final sample. A quiet queue within that window cannot distinguish an upstream delay from a local routing or DMA problem. The link remained at 1 Gb/s full duplex with zero reported errors and drops. There was no WAN address or traffic on `pon0`.

## LuCI update to 044c34b6

On 28 December 2026 the fourth wired LuCI update installed the diagnostic build `044c34b6` (6,186,583 bytes, report label `997f02f95037`). The write started at 18:27:22 local time and ended at 18:28:16. HTTPS returned at 18:28:43 and LuCI confirmed the checksum at 18:28:48.

This build records the first failed management DMA check before cleanup and logs it after the stop. The [fiber download](../features/INTERNET.md#fiber-logs) exports only known stage and check names with a numeric error. At 102.54 seconds all four entries into O5 had ended with `GPON DMA open check rx2-clear failed: -5`. At 509.61 seconds there were ten entries and ten identical stops. The post-ACK checks had passed and the enable write reported success. At the following check the driver expected IO_CMD1 bit 17 set and read it clear. This identifies the check that ended each session. It does not establish whether RX2 received anything.

The PC reported a 1 Gb/s full-duplex link. The wired interface with traffic was `lan2`, with no reported errors or drops. The counters on `pon0` stayed at zero and the connection report showed no WAN address.

## LuCI update to 74565027

On 28 December 2026 the final report from [71fdf705](#luci-update-to-71fdf705) at 584.06 seconds showed 56 activation stops with the same two differences, no releases and no O5. The [MAC setup](../../openwrt/gpon/rtl9607c_mac.h) now explicitly clears and reads back both fields under the existing transmit hold. The [lane test](../../tests/driver/test_lane.c) reproduced the failure with the earlier setup. It passed on the host and in MIPS emulation for all four initial bit combinations. Either stuck bit prevented clock handoff. Reasserting either bit after setup still blocked activation.

Two builds matched byte for byte. The wired LuCI update accepted 12 parts (6,185,655 bytes), confirmed both checksums and started writing at 18:18:20 local time. It reported completion at 18:18:58. HTTPS returned at 18:19:25. The Update page confirmed `74565027` at 18:19:30. Both builds have the same file system label `16392a230ce3` because only the kernel changed. Use the Update page CRC32 to distinguish them.

At 19.72 seconds the driver was in O2 with `los=0 lof=0 lom=0 tx_checks=1`. At 26.79 seconds it reported the first O5 entry and the first stop with `last=dma phase=5`. At 85.45 seconds the channel sampled state 5 with no loss alarms and the O5 counter reached four. The reports read the driver attributes in sequence, so the phase printed earlier in the same report can lag the channel. At 208.69 seconds the driver reported six O5 entries, six DMA stops in phase 5 and 24 releases. No startup rejection or interrupt fault appeared. The connection report showed no WAN address and no traffic on `pon0`.

The [controller](../../openwrt/gpon/rtl9607c_controller.c) records this cause while checking the management channel before, during or after opening it. The [startup DMA checks](../../openwrt/gpon/rtl9607c_rxtx.c) run before O5. The reports do not name the specific failed check. The zero DMA counters after shutdown do not identify a failed ring.

## LuCI update to 71fdf705

The second wired update on 28 December 2026 installed `71fdf705` (6,185,687 bytes) over [9fd78408](#luci-update-to-9fd78408). LuCI accepted 12 parts and confirmed the checksums. The write began at 18:06:55 local time. The site reported `done` at 18:07:48 and answered HTTPS with a new certificate at 18:08:19. The Update page returned `71fdf705` and the GPON page exported `UF-WIFI FIBER BANK 1 16392a230ce3`. The previous panel login worked. The general report showed the same provider protocol, VLAN and presence of a GPON password.

The owner confirmed that the fiber was disconnected. At 60.32 seconds the driver reported a matching GMAC, O1, five lane stops, no activation stop, no TX release and no O5. The download included all five kernel messages and sampled state 1, superframe 0 and all three loss alarms. The earlier reports during startup included the history even when the channel was unavailable.

After the owner connected the fiber, four LuCI reports at 215.48–230.35 seconds showed the transition from lane stops to activation stops. The last report contained 13 earlier lane stops and ten activation stops with `-ENOLINK`. All ten samples at the decision point had `state=2 unassigned=1 alarms=0`, `ds=020` and `us=0800`. All other control differences were zero. The sampled superframe advanced from 323276865 to 323401457. The driver recorded zero releases and zero entries into O5. The loss alarms sampled after shutdown describe a different instant.

The [downstream register](https://jameywine.github.io/realtek-registers/RTL9607C/register/GPON_GTC_DS_CFG/) names bit 5 `DIS_NORMALIZE`. The [upstream register](https://jameywine.github.io/realtek-registers/RTL9607C/register/GPON_GTC_US_CFG/) names bit 11 `LESS_RANDOM`. The catalogue gives no operational description of either field. With just these two bits set initially, the archived 4.0.4 setup produced `0x620` and `0xc08` in the [offline comparison](../../tests/factory/check_mac.py). Starting from zero yielded `0x600` and `0x408`. The installed build also preserved both bits, but the activation check required both clear.

The [activation checks](../features/INTERNET.md#activation-checks) use the existing sample and leave the decision to the same controller checks. The [channel tests](../../tests/driver/test_channel.c) exercised the new reporting path on the host and in MIPS emulation, including inconsistent reads, and checked that it made no extra bus reads. Two local builds matched byte for byte.

## LuCI update to 9fd78408

On 28 December 2026 the Update page accepted 12 parts over wired HTTPS. It verified the current CRC32 `5b16b46a` and the new CRC32 `9fd78408`. Writing began at 17:53:12 local time, reached 100% at 17:54:02 and reported `done` at 17:54:05. HTTPS was available again at 17:54:42. After restart the panel reported `9fd78408` in flash and the downloaded report identified the running image as `1cc95147d0df`. The panel login worked and the report still indicated the same provider protocol, VLAN and presence of a GPON password.

At 193.60 seconds the kernel section of the owner's report contained two stops during lane preparation and 21 at activation, all with `-ENOLINK` (−67). The system log repeated those messages. The controller sampled state 2 and superframe 316522640, while the driver still reported O1, zero releases and zero entries to O5. At 389.47 seconds the fiber download contained 25 stops at activation and 17 during lane preparation. The owner subsequently confirmed the fiber was disconnected.

The [startup path](../../openwrt/gpon/rtl9607c_rxtx.c) reached `uf_ctl_begin` only after the receiver and DMA checks. [Channel activation](../../openwrt/gpon/rtl9607c_channel.h) can reject a reset or stopped clock, downstream loss, an unexpected state or assigned ID, or disabled automatic controls. This build identifies the stage but cannot distinguish those reasons at the time of the stop.

## Fiber readings from bank 1 build 5b16b46a

On 28 December 2026 the owner reported a connected fiber that works with the provider's ONU. The first report at 85.40 seconds had three refused requests, `state=off error=-16` and zero guard trips. The subsequent history has its first two guard trips at 20–23 seconds and an accepted request recorded at 26.76 seconds. These histories describe different boots.

The LuCI downloads over Ethernet and the owner's general report all identified the image as `35eb824e0bd9`. The completed samples below had `error=0`, `registration=1`, `last=signal`, `los=1 lof=1`, `releases=0` and `o5=0`. Four more downloads during startup had no channel reading.

| Uptime in seconds | Guard trips | MAC state | Superframe |
| --- | --- | --- | --- |
| 700.63 | 68 | 1 | 0 |
| 745.92 | 72 | 1 | 0 |
| 956.56 | 97 | 2 | 308063324 |
| 1334.94 | 137 | 1 | 0 |
| 1345.38 | 138 | 1 | 0 |
| 1355.83 | 139 | 1 | 0 |

The [MAC setup](../../openwrt/gpon/rtl9607c_mac.h) requests state 2 after the initial [frame check](../../openwrt/gpon/rtl9607c_lane.c). The single nonzero counter does not establish sustained synchronization. The controller stops the optics on failure, so a reading between attempts cannot identify the original failed check. Neither optical power nor the exact cause of the stop was available.

The general report showed `Light input` messages without kernel timestamps. The installed fiber download required a timestamp and omitted them. The installed driver also read LOM from the two-bit LOS/LOF field, so its reported `lom=0` was inconclusive.

The diagnostic build [9fd78408](#luci-update-to-9fd78408) (`1cc95147d0df`, 6,185,623 bytes) reproduced byte for byte. It exports the separate LOM field and accepts both kernel formats. It records the step that returned busy during uplink opening and the failed signal check during receiver startup. The existing stop path runs before the signal message is printed.

## Bank 1 build 5b16b46a

On 28 December 2026 the serial installer replaced [7e7d18da](#bank-1-build-7e7d18da) with the 6,184,743-byte image that adds the [fiber log download](../features/INTERNET.md#fiber-logs). The two builds of the new image matched byte for byte. Compared with the previous file system, four entries changed out of 742. These were the GPON page, the connection controller, the Brazilian Portuguese catalogue and the image ID.

The installer wrote and checked the 14 blocks that differed, verified the entire bank, bank 0 and saved settings, and committed bank 1. The board booted from `95030000`. The running system reported `UF-WIFI FIBER BANK 1 35eb824e0bd9` and `uf-image running` returned `flash=5b16b46a`. Wi-Fi, HTTPS and the settings check passed. No MAC refusal or chip comparison error was logged.

The board ran the installed LuCI export function over the serial console. During a retry some fields reported `no reading` while the fiber history remained available. At 91.87 seconds the 1,204-byte report showed `shared=matched`, `state=waiting error=0`, `restarts=6`, `last=signal`, `los=1 lof=1`, `reset=complete`, `releases=0` and `o5=0`. The history had two groups totaling six signal stops. No kernel messages matched the export filter in this sample. The fiber remained disconnected throughout. Optical power, registration and internet access remain untested.

The authenticated form, download headers, filtering and repeated downloads were tested in the emulated MIPS LuCI environment. All 47 connection tests, 53 bank tests, 9 event tests and 4 translation tests passed.

## Bank 1 build 7e7d18da

On 28 December 2026 the serial installer verified the transfer, all 24 written blocks and the final CRC32 `7e7d18da` over 6,185,079 bytes. It checked bank 0, the settings area and the boot selection. U-Boot started bank 1 at `95030000` with the new 6,185,015-byte payload. The userspace ID `91c26f140535` is shared with [cd59dc50](#bank-1-build-cd59dc50). The image CRC and boot header distinguish these kernels.

The fiber remained disconnected. The first order at 15.93 seconds waited for a wired Ethernet frame. The log then reported an accepted order, and the service recorded the line down at 46.37 seconds. The first sample during startup showed `state=receiving error=0`. Some status files were unavailable during that sample. The next sample showed `last=signal` with three retries.

| Uptime | LAN1 received | Restarts | Last stop | Registration | TX releases |
| --- | --- | --- | --- | --- | --- |
| 69.39 s | 63 | 4 | signal | O1 | 0 |
| 94.37 s | 68 | 6 | signal | O1 | 0 |
| 126.66 s | 72 | 9 | signal | O1 | 0 |

All three later samples showed `shared=matched`, `state=waiting error=0`, `lane=gpon mode=0x08 reset=complete`, `driver_tx=disabled` and `o5=0`. The kernel recorded zero PON MAC setting refusals and zero chip comparison failures. Wi-Fi was up, HTTPS was listening, saved settings were readable and both `uf-laser` and `uf-ipoe` were running.

The [retry path](../../openwrt/gpon/rtl9607c_session.c) now reaches the signal check with no fiber. An accepted order does not establish optical emission or provider authorization. The [optics status](../../openwrt/gpon/rtl9607c_onu.c) reports a matching stored profile and always labels optical calibration unverified. No power measurement, O5 registration or internet test took place.

## PON MAC and retry validation c8465488

On 28 December 2026 the UF-WIFI ran one serial RAM image (3,032,298 bytes, CRC32 `c8465488`). The fiber remained disconnected. LAN1 received two frames by second 3. The test kept the flash bus disabled, blocked laser enable writes, checked the laser-off indication and withheld automatic PLOAM messages. Both attempts applied and rechecked the factory profile, including `54.63 = 0x07`.

| Attempt | Initial mode and reset | Observations |
| --- | --- | --- |
| First | `0x1f`, `0x00000000` | Lane OFF, laser-off check, analog setup and MAC reset all returned 0. The reset reached a fresh completion. |
| Retry | `0x08`, `0x00000100` | The driver confirmed the lane was quiet with RST_DONE still set. Asserting reset cleared the previous completion. The driver saw a new completion after release. |

The [MAC setup](../../openwrt/gpon/rtl9607c_mac.h) left the switch flow-control policy unchanged. Register `0x2d4` held `0x55555555` before and after the port settings and in three additional reads on each attempt. Both attempts reached the deliberate stop (`-ECANCELED`, −158 on MIPS) before handing over the burst and clock controls. The test recorded `releases=0`. The final quiet check passed, the owner closed the line and the board rebooted automatically. The [previous trace](#pon-mac-and-retry-trace-503fc938) had stopped during close.

The board returned to [bank 1 cd59dc50](#bank-1-build-cd59dc50) without a flash write. At 192.63 seconds the prior firmware reported `state=off error=-16`, `last=none`, `trips=0`, `releases=0 registration=0` and `shared=matched`. Both services were up. The order had been refused before an active session. The status alone does not identify the busy resource.

The [lane](../../tests/driver/test_lane.c), [owner](../../tests/driver/test_uplink.c) and [held reset](../../tests/driver/test_held.c) tests passed on the host and under MIPS emulation. The owner refused each injected read error during the new quiet check. The [factory comparison](../../tests/factory/check_mac.py) against the archived 4.0.4 kernel checked 24 MAC words, 16 message words, 38 lane fields, 200 burst headers and 800 delays. It checked the factory-only write to `0x2d4` separately. The standard suite passed all 657 tests counted by the unit test runner. The firmware rebuild matched the 6,185,079-byte bank 1 image byte for byte (CRC32 `7e7d18da`).

## PON MAC and retry trace 503fc938

On 28 December 2026 the UF-WIFI ran a single serial RAM boot (3,032,026 bytes, CRC32 `503fc938`). The serial sender retried some blocks. The boot loader verified the image checksum and the full transfer CRC before boot. The flash bus was disabled. The diagnostic rejected laser enable writes, required the chip to report its laser off, kept TX inhibited, omitted automatic PLOAM messages and stopped before handing over the burst and clock controls. The fiber remained disconnected. LAN1 received two frames by second 6.

Both attempts in this boot applied and rechecked the factory profile successfully. Both had `releases=0`.

| Attempt | Observations | Stop |
| --- | --- | --- |
| First | Started with mode `0x1f`, reset `0x00000000`. The chip confirmed laser off. The MAC reset completed. Register `0x2d4` read `0x55555555` before the reset and immediately before the update. The bus reported `changed=1 rc=0` for mask `0x4`, value 0. The readback and all three extra reads returned `0x55555555`. | `-EIO` (−5), before the wait for downstream frames |
| Retry | Started with mode `0x08`, reset `0x00000100`. Mode OFF read back successfully but the reset word still held `0x100` at the end of the 20-poll wait. | `-ETIMEDOUT` (−145 on MIPS), before reaching the optical startup callback or the switch setting |

The [switch field definitions](https://github.com/jf-xf/BPI-RT2/blob/74fcf31586353515e1f41eaa1dadc6d0b6405af6/rtk_openwrt/target/linux/realtek_bb/files-5.10/drivers/net/ethernet/realtek/rtl86900/sdk/src/hal/chipdef/rtl9607c/rtk_rtl9607c_regField_list.c#L52342-L52364) place FC_DROP_SEL at bit 2. The [reset fields](https://github.com/jf-xf/BPI-RT2/blob/74fcf31586353515e1f41eaa1dadc6d0b6405af6/rtk_openwrt/target/linux/realtek_bb/files-5.10/drivers/net/ethernet/realtek/rtl86900/sdk/src/hal/chipdef/rtl9607c/rtk_rtl9607c_regField_list.c#L41989-L42018) put RST_DONE at bit 8 and SOFT_RST at bit 0. The trace shows that returning to mode OFF alone did not clear RST_DONE in this interval. The normal [lane check](../../openwrt/gpon/rtl9607c_uplink.c) requires both reset bits clear. Its two close attempts also timed out. The diagnostic stopped with `shutdown unconfirmed` and did not reboot automatically.

After a manual power cycle the console confirmed [bank 1 cd59dc50](#bank-1-build-cd59dc50). At 40.27 seconds, LAN1, Wi-Fi, HTTPS, saved settings and both services were available. The driver reported `shared=matched`, `last=lane phase=0 trips=3`, `releases=0 registration=1` and `o5=0`. The MAC refusal recurred without a chip comparison fault. The [lane](../../tests/driver/test_lane.c) and [retry](../../tests/driver/test_uplink.c) tests reproduced the stops in memory on the host and under MIPS emulation. Neither stop establishes a safe alternate setting or reset sequence.

## Bank 1 build cd59dc50

On 28 December 2026 the serial installer verified all 24 blocks of the 6,184,839-byte bank 1 image, the final CRC32 `cd59dc50`, bank 0, saved settings and boot selection. The running image identified itself as `UF-WIFI FIBER BANK 1 91c26f140535`. LAN1 was connected and the fiber remained disconnected. Wi-Fi and HTTPS were up, the settings were readable and both `uf-laser` and `uf-ipoe` were running.

The first two samples recorded zero chip comparison errors. The driver passed the corrected calibration checks and reported `shared=matched`, `registration=1` and `releases=0`. The failure then moved to `last=lane phase=0`. Unlike the [RAM stop](#rtl8290-profile-validation-26d91a80), this was a real refusal. At 68.16 and 173.01 seconds, the guard showed three and five trips respectively. At the second reading the kernel had no laser chip error and one message reading `PON MAC setting refused at 0002d4, reads 55555555: -5`. One message cannot explain all five trips. The line never reached O5.

The [RTL9607C register list](https://jameywine.github.io/realtek-registers/RTL9607C/#temp_register) identifies offset `0x2d4` as `FC_PON_DROP_CTRL`. The [SDK flow control code](https://github.com/jf-xf/BPI-RT2/blob/74fcf31586353515e1f41eaa1dadc6d0b6405af6/rtk_openwrt/target/linux/realtek_bb/files-5.10/drivers/net/ethernet/realtek/rtl86900/sdk/src/dal/rtl9607c/dal_rtl9607c_flowctrl.c#L3257-L3274) selects separate thresholds for pausing and dropping frames. The [factory comparison](../../tests/factory/check_mac.py) traced a request to clear bit 2 on the archived 4.0.4 kernel. The [MAC driver](../../openwrt/gpon/rtl9607c_mac.h) requires that bit to read zero. The logged word has it set. This check precedes the wait for downstream frames.

## RTL8290 profile validation 26d91a80

On 28 December 2026 a single RAM boot (3,032,202 bytes, CRC32 `26d91a80`) tested the [settings readback](../driver/LASER.md#rtl8290-settings-readback) and [readiness comparison](../driver/TRANSCEIVER.md#rtl8290-power-on-checks) together. The fiber was disconnected and the [diagnostic restrictions](#rtl8290-profile-check-87b55c4c) remained in place. LAN1 received two packets by second 3. The driver made two attempts in the same boot.

| Attempt | Stage | Status before | Status after | Part reads | Result |
| --- | --- | --- | --- | --- | --- |
| 1 | Apply | `d8 ea ea d8` | `d8 ea ea dc` | 8 | 0 |
| 1 | Recheck | `d8 ea ea dc` | `dc ea ea d8` | 8 | 0 |
| 2 | Apply | `d8 ea ea d8` | `dc ea ea d8` | 8 | 0 |
| 2 | Recheck | `dc ea ea dc` | `dc ea ea dc` | 8 | 0 |

Each group reads `55.83 55.01 55.01 55.83` in that order. TX_DIS stayed asserted and RX_LOS changed in both directions. In each attempt `54.63` read `0x07` immediately after the `0xff` write and in all four scans. Both attempts reached the deliberate stop before optical startup. The diagnostic returned `-ECANCELED` (−158), recorded `last=lane releases=0 registration=1` and closed the line. This stop was part of the test. No provider registration or power measurement took place.

The board rebooted into [build 1fbcfd67](#bank-1-build-1fbcfd67) without a flash write. The previous firmware again reported `shared=matched`, `last=profile phase=0 trips=2` and `releases=0 registration=0`.

At 181.77 seconds of uptime the previous firmware had logged six failed comparisons at `54.63`. LAN1 had carrier and 87 received packets. Both services were running, Wi-Fi and HTTPS were up and the settings were readable. The guard showed six trips, with `releases=0 registration=0` and `o5=0`.

On the PC, the [readiness](../../tests/driver/test_ready.c) and [settings](../../tests/driver/test_start.c) tests passed on the host and under MIPS emulation. The standard `bash tests/run.sh` run completed with 657 tests counted by the unit test runner. `bash openwrt/build.sh --recheck` reproduced the 6,184,839-byte bank 1 candidate (CRC32 `cd59dc50`) byte for byte.

## RTL8290 readiness trace cf8d590d

On 28 December 2026 the UF-WIFI used another temporary serial image (3,032,394 bytes, CRC32 `cf8d590d`). The fiber remained disconnected and LAN1 was active. This image retained the [previous diagnostic restrictions](#rtl8290-profile-check-87b55c4c) and logged the status reads after releasing the bus lock.

| Stage | Read order on device `0x55` | Observed bytes | Result |
| --- | --- | --- | --- |
| Before loading the profile | `83 01 01 83` | `d8 ea ea d8` | 0 |
| After both scans of all four parts | `83 01 01 83` | `d8 ea ea dc` | −11 |

The immediate read and both scans of `54.63` agreed on `0x07`. All eight profile reads completed. Only bit 2 of STATUS_2 changed in the last group. The [register definition](https://github.com/cubieb/2PORTONT/blob/60dcf39dcc630eb72d2652ccdfebdbcff8a97f05/sdk/linux-2.6.x/drivers/net/rtl86900/sdk/include/module/europa/europa_reg_definition.h#L781-L797) assigns that bit to loss of received light. TX_DIS stayed high. The driver recorded `last=profile releases=0 registration=0` and closed the line. The board returned to the previous bank 1 image. See [readiness checks](../driver/TRANSCEIVER.md#rtl8290-power-on-checks) for the updated comparison.

## RTL8290 settings readback db6459f2

On 28 December 2026 the board ran a one-time RAM image (3,032,218 bytes, CRC32 `db6459f2`) with the same transmission and flash restrictions as [the original profile test](#rtl8290-profile-check-87b55c4c). LAN1 delivered three packets by second 3. The immediate read after writing `0xff` to `54.63` returned `0x07`. Both independent scans then read `0x07` and matched the new expectation. All three bus results were zero.

The driver still reported `last=profile releases=0 registration=0` before the diagnostic stop at optical startup. The test closed the line and returned to bank 1. There was no evidence of a second byte comparison failure in this trace.

On the PC, the same profile parser accepted both copies from each of two NOR backups of this unit. All four profiles agreed, including the source byte `0xff`. Separate simulated runs of the [startup comparison](../../tests/factory/check_start.py) with that byte and a modeled `0x07` response matched all 5,117 register changes for each factory driver version, 4.0.4 and 4.11.1.

## RTL8290 profile check 87b55c4c

On 28 December 2026 a one-time serial RAM image (3,032,362 bytes, CRC32 `87b55c4c`) checked the first failing setting on the same board. LAN1 was connected, the fiber was disconnected and the SPI flash bus was disabled. The diagnostic used the board's own profile, kept TX inhibited, rejected writes that enable the laser and stopped before optical startup. It provided no WAN client, shell or command to release the transmitter.

The GMAC reported `waiting_rx` during seconds 1–5 and `matched` with two LAN1 packets at second 6. The profile comparison read the RTL8290 settings device at I²C address `0x54`, register `0x63` (A4 offset 99). The expected byte was `0xff`. The original read and two immediate repeat reads all returned `0x07` with bus result 0. The comparison returned `-5` with `started=0`. The driver reported `last=profile releases=0 registration=0`. The diagnostic closed the line and rebooted into [bank 1](#bank-1-build-1fbcfd67) without writing flash.

At 138.57 seconds after that boot both services were running, Wi-Fi and HTTPS were up and the settings were readable. The GMAC reported `matched` again. The guard reported `last=profile phase=0 trips=5` with no transmitter release or registration. The fault occurs before the line can test for a provider signal.

The [factory model](../../tests/factory/check_start.py) matched 5,117 register changes across eight simulated starts for each of 4.0.4 and 4.11.1. In a separate trace with A4 offset 99 set to `0xff`, both wrote that byte once without reading it back during the modeled startup. This diagnostic required the full byte to equal the write. The [later readback check](../driver/LASER.md#rtl8290-settings-readback) uses the documented fields and the physical reading.

The later PC build `b7fcd3ce` changes the panel wording for this fault. It passed a byte-for-byte rebuild and was not installed on the board.

## Bank 1 build 1fbcfd67

On 28 December 2026 the UF-WIFI rev 1.0 was updated over the serial console with the fiber disconnected and LAN1 connected. The installer verified the previous bank 1 image, the transfer and all 24 written blocks. The final CRC32 of the 6,182,935-byte image was `1fbcfd67`. The bank 0 and settings checksums stayed unchanged. The console subsequently identified the running bank 1 image as `UF-WIFI FIBER BANK 1 be1c41ffec77`. The panel was listening on HTTPS, Wi-Fi reported on, saved settings were readable and both `uf-laser` and `uf-ipoe` were running.

| Seconds of uptime | GMAC | Fiber driver | Protection |
| --- | --- | --- | --- |
| 34.57 | `shared=matched` | `state=waiting error=0` | `last=profile phase=0 trips=3` |
| 58.48 | `shared=matched` | `state=waiting error=0` | `last=profile phase=0 trips=4` |
| 258.69 | `shared=matched` | `state=waiting error=0` | `last=profile phase=0 trips=7` |

The original error 151 disappeared. The driver accepted the startup request, but the next step failed. At the second sample the kernel had reported `Laser chip: comparison failed at 54.63: -5` four times. This is an RTL8290 profile check at I²C address `0x54`, offset `0x63`. The installed log reports the same error for a failed bus read and a successful read with an unexpected value.

All three samples showed `releases=0 registration=0`, `o5=0` and `calibration=unverified`. The service event `laser on` records an accepted request and does not establish transmission. The provider had no opportunity to authorize this ONU.

## GMAC ring 1 reception 6c38ae90

On 28 December 2026 the UF-WIFI rev 1.0 ran a third serial RAM image (2,989,815 bytes, CRC32 `6c38ae90`). The fiber was disconnected and an Ethernet cable was connected to LAN1. The image used the revised GMAC driver with extra trace points, no laser owner and no flash writes. The management queue stayed closed.

The driver requested `32010000`. IO_CMD1 read `32000000` under mask `723f0000` both before and after starting RX and TX. The first sample at second 0 was unavailable. Subsequent samples measured the ring 1 head, LAN delivery and the shared comparison in the same boot. IO_CMD1 continued to read `32000000` throughout.

| Seconds | LAN1 carrier | RX packets on each of eth0 and lan1 | Ring 1 head | Shared comparison |
| --- | --- | --- | --- | --- |
| 1–11 | Down | 0 | 0 | `waiting_rx` |
| 12 | Up | 4 | 3 then 4 | `matched` |
| 13–17 | Up | 4, 10, 11, 13, 13 | 4, 10, 11, 13, 13 | `matched` |

On this board ring 1 received frames while bit 16 read zero. The [revised check](../driver/RX-RING.md) waited for a valid LAN frame and then passed six times in a row. This test did not exercise optical startup, ring 2 or GPON registration.

The board automatically returned to [build 58b43179](#bank-1-build-58b43179) in bank 1. Its unchanged driver again reported `shared=mismatch`, `state=off error=-151 registration=0` and zero guard trips. The corrected bank 1 image (6,182,935 bytes, CRC32 `1fbcfd67`) passed a separate build and reproducibility check on the PC.

## GMAC startup trace 626c8dc3

On 28 December 2026 the UF-WIFI rev 1.0 ran a second Ethernet test with the fiber disconnected. After an interrupted transfer, the boot loader verified the installed bank 1 CRC and the complete replacement transfer before starting the RAM image (2,975,175 bytes, CRC32 `626c8dc3`). It used the same passive setup as [the first test](#gmac-ram-diagnostic-0ddbf304). The trace added reads around the normal GMAC writes. Both writes and all four reads returned success.

| Stage | IO_CMD1 under mask `723f0000` |
| --- | --- |
| Before the command | `00000000` |
| Requested value | `32010000` |
| Immediately after the IO_CMD1 write | `32000000` |
| After starting RX and TX through IO_CMD | `32000000` |
| After enabling the LAN interrupts | `32000000` |

Bit 16 already read zero before starting RX and TX. Bit 25 remained set. All 12 live checks showed the same IO_CMD1 value, CONFIG bit 24 set, IMR0 bits 1 and 0 equal to `01`, and all seven route words equal to `21111111`. With the narrower shared-ring mask `70010000`, the result was again `seen=30000000 expected=30010000`. The other seven shared fields matched. This test never opened ring 2.

The board returned to [bank 1](#bank-1-build-58b43179) without a flash update. With the original driver still reporting `shared=mismatch`, two samples showed the receive count rising from 26 to 40 on `eth0` and from 44 to 58 on `lan1`. Both services were running. The log recorded refusals at 16.73 and 37.33 seconds. The driver reported `state=off error=-151 registration=0` and the guard recorded zero trips.

The bank 1 driver reports only the overall comparison. The bit readings and the LAN counts came from separate boots. The [third test](#gmac-ring-1-reception-6c38ae90) measured both during one boot.

## GMAC RAM diagnostic 0ddbf304

On 28 December 2026 the UF-WIFI rev 1.0 ran a one-time Ethernet test over the serial console with the fiber disconnected. The RAM image (2,974,855 bytes, CRC32 `0ddbf304`) used the base device tree, the passive monitor and a minimal init that brought up `eth0`. The SPI and I²C buses were disabled and the laser owner was absent. The boot loader verified the transfer and the installed bank 1 CRC before the test.

| Field | Masked reading | Expected |
| --- | --- | --- |
| IO_CMD | `40000030` | `40000030` |
| IO_CMD1 | `30000000` | `30010000` |
| CMD, CPUTAGCR | Both zero | Both zero |
| RXFDP, TXFDP1 | Both matched | Allocated addresses |
| RXCDO_AND_SIZE | `0000ff03` | `0000ff03` |
| RXCPU_DES_NUM | `ff000030` | `ff000030` |

One survey read all eight fields. All 12 subsequent comparisons, one per second, stopped at IO_CMD1 bit 16 (`IO_CMD1_RX_RING1`). The mask was `70010000`. These samples do not establish the state of the multi-ring bit or when the first ring bit cleared. No check was relaxed.

The board restarted into the original bank 1 build. Both `uf-laser` and `uf-ipoe` reported running. The event log recorded refused starts at 16.82 and 37.42 seconds of uptime. The driver again reported error 151 and registration 0.

## Bank 1 build 58b43179

On 28 December 2026 the UF-WIFI rev 1.0 ran the installed image with CRC32 `58b43179` (6,182,231 bytes). The serial console identified the build as `UF-WIFI FIBER BANK 1 29d647893988`. No restart or change to the configuration was needed for these readings.

| Check | Observed on the board |
| --- | --- |
| Fiber driver | `state=off error=-151 ended=0 restarts=0 releases=0 registration=0 last=none` |
| Shared GMAC rings | `gmac=v1 shared=mismatch` on three reads. This image does not identify the field. |
| Laser chip | `state=matched calibration=unverified` |
| Guard | `guard=idle last=none phase=0 trips=0` |

The driver requires the [shared ring check](../driver/RX-RING.md#shared-gmac-rings) to pass before it can reserve the management queue. Registration had yet to start. The readings establish no result for the provider, calibration or optical power.

## Monitor build ad9a5e23

The last build of the read-only monitor, before the router image.

| Check | Result |
| --- | --- |
| RAM image | `UF-WIFI-RAM.uImage`, 4,153,783 bytes, CRC32 `ad9a5e23`. Host and guest tests only |
| Installed image | Bank 0, 4,110,823 bytes, CRC32 `9c457380` |
| Device tree | `UF-WIFI.dtb`, 9,511 bytes. Compared with `fadc6046`, only the switch interrupt parent, input and name changed |
| Rebuild | Image, device tree and checksums matched byte for byte on a local rebuild |
| Kernel | Linux 6.18.68 for big-endian MIPS32r2, with the read-only GPON monitor and native ONU driver including the automatic serial slot and threaded GTC interrupt handler |
| Initramfs | 459 entries. Radio disabled, no embedded Wi-Fi key, identity or flash tools. LuCI over HTTPS on the management LAN, with DHCP leases and no gateway or DNS advertisement |
| Hardware validation | `9c457380` passed the bank 0 trial and two automatic startups. The profile and VLAN 600 loaded. HTTPS login worked after the old image was removed. LAN3 answered 3/3 local pings at 1 Gb/s full duplex. No optical service. |

The build checks the compiled monitor for the `regmap_read` dependency and rejects register write helpers. It also checks the compiled GPIO validation and the early return in the generic regmap debugfs registration function. The [image verifier](../../openwrt/verify.py) checks CRCs, the load addresses, the embedded kernel configuration, radio files, device tree and initramfs.

### OMCC RX preparation on ad9a5e23

The tests cover the shared GMAC layout and the dedicated source before descriptor initialization, before publishing the base address and after readback. The [ring tests](../../tests/driver/test_omcc_ring.c) cover 50 refusals each on the PC and MIPS. The [queue readings](../../openwrt/examples/queues.json), [traffic records](../../openwrt/examples/traffic.json) and [four recoveries](../../tests/data/recoveries.zip) are from the virtual controller. The physical ring selector, completion source and idle indication still require board integration.

## Router profile

The [router profile](../develop/EMULATION.md#router-image-for-the-tests) produced `UF-WIFI-ROUTER-RAM.uImage` with CRC32 `bf5ef86f`, 4,548,423 bytes, a 9,867,808-byte Linux payload and 475 initramfs entries. A second build matched byte for byte.

The [network test](../../tests/image/test_router.py) ran in four isolated Linux network namespaces. The ONU used the packaged MIPS shell, IPoE supervisor, DHCP client, route checker and sharing script with synthetic O5 and handoff attributes. Host-native nftables and dnsmasq handled the firewall and LAN DHCP. The test used a virtual cable and an AP bridge port. No radio or optical hardware took part.

| Test | Observed result |
| --- | --- |
| Management before activation | The LAN and AP clients obtained IPv4 addresses with no gateway or DNS. |
| Waiting for the first grant on VLAN 600 | With `await auto` pending, both clients retained management access without a gateway or DNS. NAT and forwarding remained off until the WAN acquired a lease. |
| Untagged, VLAN 303 and VLAN 600 | Both clients received the gateway and DNS, resolved a private name and retrieved the expected HTTP response. The server accepted only the leased WAN address as the source. |
| Renewal on VLAN 600 | Both clients obtained the changed resolver list and reached the endpoint after the ONU switched gateways. |
| Forwarding controls | A source outside the LAN pool could not connect. Two test listeners received their LAN controls and no unsolicited provider datagrams. A pre-existing table blocked activation and survived the attempt. |
| Stalled supervisor | After an 11-second pause the permission had expired. Both clients lost access while the ONU still reached the same server. |
| Withdrawal and reauthorization | Each handoff reverted to management DHCP and recovered after a newer grant. On VLAN 303, changing the LAN DHCP options outside the supervisor also stopped sharing. |

The separate [MIPS VM](../../tests/vm/test_router_vm.py) ran the image's `nftables` 1.1.6, `dnsmasq` 2.93, `uf-lease` and sharing script with a Linux 6.18.68 Malta kernel and dummy devices. It checked rule installation, refresh and removal on `pon0.600` and `pon0`, the global forwarding flag, per-device cleanup and five DHCP option reads. This guest used a synthetic lease. Its first run lacked a working log destination and restart driver. The test now uses stderr for daemon logs and the Malta system controller for shutdown.

### PPPoE

Router image `75c3986e`, 4,667,639 bytes with 480 initramfs entries, adds `pppd` 2.5.2 and kernel PPPoE. It passed the same DHCPv4 network and MIPS VM tests as `bf5ef86f`. The [PPPoE test](../../tests/vm/test_pppoe_vm.py) ran the packaged client, supervisor and firewall in five separate MIPS guests. A [small server](../../tests/vm/test_pppoe_peer.c) on a virtual link answered PPPoE discovery and played both the provider and one LAN client. The GPON grant was simulated.

| Test | Observed result |
| --- | --- |
| Login file | Missing, readable by others, one line, three lines and a user name with a space. Each was refused before dialing. |
| Wrong password | PAP and CHAP refusals ended the session with nothing left configured. |
| Connection on VLAN 600 | Address, two DNS servers and the default route were installed. A LAN client completed a TCP handshake through NAT with a segment size of 1452 in both directions. The login did not appear in any process argument, environment or state file. |
| Isolation | Echo requests and TCP connections from the provider to the panel, the LAN client and the public address got no reply. The same test failed as expected after removing the drop rules. |
| Dropped session, untagged service | The supervisor withdrew the route, DNS and sharing, waited 15 seconds and reconnected. |
| New grant | The session closed with the old grant and reconnected with CHAP on the new one. |
| Login revoked during service | The supervisor redialed, reported the refusal and kept waiting. |

The first version stopped when the server dropped a session, because `pppd` lowers the interface before it exits. The supervisor now treats that interval as a dropped session, and the test extends it to four seconds.

No real provider, OLT or fiber took part. Throughput and IPv6 were not tested.

### Panel

The packaged LuCI form showed the router-specific start action. The test used a simulated service manager. BusyBox `ip` still emitted netlink length warnings under user-mode QEMU. The MIPS VM completed the same route and firewall operations without those warnings. The physical GPON link, OLT registration, real provider handoff and public internet remain unverified.

## Internet client builds

A separate build with the internet client, without sharing, produced a 4,152,215-byte RAM image with CRC32 `ef7f7114` and 465 initramfs entries in this workspace. Its rebuild matched byte for byte. The device tree matched the recorded build. Each workspace uses its own local LuCI password hash, which can change the image checksum.

### First GPON grant

The [isolated provider test](../../tests/image/test_ipoe.py) started `await 600` with no binding and an idle guard. The DHCP client remained stopped while encryption was unknown and when the test supplied a valid authorization for just one reading. A stable authorization led to an IPv4 lease, a DNS response and an HTTP response from the isolated provider. Cancellation released the lock. A blocked guard, an ambiguous automatic selection, a missing VID and a conflicting resolver each ended the wait without starting DHCP.

The [LuCI test](../../tests/image/test_luci.py) submitted all three selections before O5. It checked the pending and active states and cancellation. A stale submission, a blocked guard, a mismatched handoff list or an invalid VLAN could not start a new instance.

The diskless guest started `await untagged` before the virtual OLT authorized generation 9. During the wait, the peer received no DHCP discovery packet and the ONU had no route to the test gateway or resolver. After authorization the packaged MIPS client completed DHCP, routed DNS, TCP and cleanup on `pon0`. The next test repeated that exchange on temporary `pon0.303`.

### DHCP retry and route checks

The [isolated provider test](../../tests/image/test_ipoe.py) withheld DHCP replies for an entire discovery cycle. The MIPS client in `run` mode stopped. In `watch` mode, it kept the same process and O5 grant, waited for another cycle and obtained an address when the provider returned. The test checked DNS and HTTP on untagged `pon0` and VLANs 303, 600 and 4083. These VLANs belong to the test fixture. The provider's actual handoff is unknown.

On VLAN 600 the test then paused the server again and withheld replies to renewal and rebinding. After the DHCP client issued `deconfig`, the supervisor removed the old IPv4 address, default route and DNS settings. The client reported `leasefail` and then `bound` after service returned. DNS and HTTP worked again on the same client and grant. No signal or clock change triggered the renewal.

The packaged [MIPS checker](../../openwrt/gpon/uf-lease.c) accepted direct and routed DNS servers, including the router itself. A different next hop for the second resolver failed the check even though the interface, default route and first resolver were unchanged. A conflicting host route present before the DHCP ACK prevented publication of the DNS settings. Adding it during a session triggered withdrawal. The supervisor preserved the conflicting route in both cases.

BusyBox `ip` emitted netlink length warnings under user-mode QEMU. They also occurred on a dummy link without the ONU driver. The host checked Linux routes and addresses independently. In one run the virtual server sent a DHCP ACK but the test did not see the supervisor's confirmation within 20 seconds. Repeats passed with the original deadline.

The [LuCI test](../../tests/image/test_luci.py) checked discovery, retry, configured and waiting states. It rejected stale generations, mismatched interface indices, modes and VLANs, and extra text in the state file. Loss of carrier, a stale address or a second IPv4 address suppressed the configured state. The test used the packaged CGI and ubus transport with a simulated service manager. A route check cannot establish that a public endpoint is reachable.

The separate bridge test passed 20 directed paths between four virtual LAN ports and the AP. After link recovery, no copies of those unicast frames reached the PON.

### Virtual ONU on ef7f7114

The complete diskless QEMU run used `--ipoe --native-tools`. The packaged MIPS shell, `udhcpc` and `uf-lease` ran with native guest `ip`, text and file utilities. The guest had no external network interface. On VLAN 600, the separate 32-second lease test renewed at 15,237 ms. With subsequent replies withheld, the client deconfigured 24,159 ms after renewal. At 32,005 ms the WAN still had no address. The client then obtained and released another lease.

The host compared Linux and virtual DMA counters over four VLAN 600 traffic intervals. Each ended with withdrawal of the WAN settings and continued access to the management LAN.

| Simulated interruption | Generation | TX frames | RX frames |
| --- | ---: | ---: | ---: |
| Signal loss | 11 | 54 | 62 |
| Supply loss | 254 | 54 | 61 |
| Isolation fault | 255 | 54 | 61 |
| Watchdog timeout | 256 | 54 | 61 |
| **Total** | | **216** | **245** |

During watchdog recovery the accepted count stayed at 1,787 and the stale count rose from 63 to 64. In generation 257, the same `watch auto` supervisor obtained another IPv4 address and DNS server, resolved a new query, exchanged 32,768 bytes of TCP payload in each direction and cleared the WAN on explicit shutdown. Optical operation, registration at a provider OLT and public connectivity remain untested.

### Virtual ONU on 5e4ff640

The previous complete run recorded 216 TX and 242 RX frames over the same four intervals. The timed lease renewed at 16,198 ms, deconfigured 24,178 ms after renewal and was still absent at 32,004 ms. Two earlier runs were incomplete. One timed out waiting for the first renewal notification. The next completed that sequence but exited with status 143 during the supply loss trial. The causes remain unconfirmed. Neither run contributes to the traffic totals.

### Earlier service selection tests

The earlier `314fb1ab` build had 464 initramfs entries and occupied 4,147,959 bytes. Its rebuild matched byte for byte.

On the isolated provider network, the MIPS client obtained IPv4, resolved a local name and retrieved the expected HTTP response directly on `pon0` and on VIDs 303, 4083 and 600. Tests of the first three paths covered explicit selection and automatic selection from a single-service grant. The client refused an ambiguous grant, an unauthorized switch to a different service and a request for a generation that had already changed.

On VLAN 303, the packaged VLAN worker retained a learned interface while the supervisor waited for a newer grant. The same interface index carried a fresh lease, DNS and HTTP after recovery. The worker removed the idle link after the supervisor exited. On VLAN 600, six single-grant sessions, renewal, automatic recovery and a direct grant change passed. BusyBox `ip` still emitted netlink length warnings under QEMU. The host independently checked the interface, source address and routes. An earlier run exited with status 137 before the last checks. The full repeat passed.

The [LuCI test](../../tests/image/test_luci.py) ran the packaged MIPS CGI, dispatcher and ubus transport. A simulated service manager recorded the requested procd commands for VLANs 303 and 600 and untagged traffic. Login, request tokens, permitted form values, generation changes, duplicate starts, replacement of an exited client and stopping after withdrawal were checked. The panel left a simulated command-line session alone. Launch by the board's actual PID 1 remains untested. The virtual bridge passed all 20 directed paths and stayed separate from the PON.

The diskless guest ran `314fb1ab` with `--ipoe --native-tools`. The packaged MIPS shell and `udhcpc` used the virtual ONU driver's live handoff list. Direct DHCP on `pon0` and DHCP on a temporary `pon0.303` both passed routed DNS and bidirectional TCP checks. After each stop the parent stayed up, VLAN 600 stayed down, and the lease, default route and temporary DNS settings were gone. The temporary VLAN also disappeared.

In four subsequent intervals on VLAN 600, the Linux interface counts and virtual DMA counts agreed on 216 TX and 244 RX frames. Signal loss, supply loss, isolation and a watchdog trip each removed the WAN configuration and preserved LAN management. During watchdog recovery the accepted frame count stayed at 1,795 and the stale count rose from 63 to 64. On generation 257, `watch auto` obtained a new address and DNS server, resolved a new query and exchanged 32,768 bytes of TCP payload each way before an explicit stop.

A separate `314fb1ab` run with the default MIPS file and text utilities completed the native and temporary VLAN trials. The signal and supply loss intervals passed their interface and DMA checks independently. The isolation trial reached the 240-second guest alarm before reporting an installed lease. The trace does not establish the cause. The checker rejected the incomplete run. The 216 TX and 244 RX totals above are exclusively from the complete `--native-tools` run. Neither run used physical optics, a provider OLT or a public endpoint.

An earlier guest run of `1fe72a13` completed DHCP, routed DNS, TCP and cleanup on untagged `pon0` and temporary `pon0.303`. A later sequential TCP counter check on `pon0` failed. The trace did not isolate the cause. The guest now checks that the first endpoint's segment counters stay unchanged across the second endpoint's sample and reports per-endpoint counters on a mismatch. The original payload, counter comparisons and one-second sampling deadline still apply.

### Earlier VLAN 600 tests

The previous candidate `fca46fb5` had 461 initramfs entries and occupied 4,145,223 bytes. The following measurements refer to that build.

The [IPoE test](../develop/INTERNET-CLIENT.md#dhcpv4-on-the-gpon-interface) used the packaged MIPS client with simulated O5 attributes. Six `run` sessions obtained DHCP leases on VLAN 600 and reached the isolated HTTP endpoint by name. The client renewed a lease and stopped on a grant change, a competing default route, a replacement gateway with the same metric, changed resolver contents, a different IPv4 address and a stop request. It preserved the competing route and the replacement address. The supervisor refused nine startup states, including a missing guard, forwarding enabled and an incorrect VLAN parent. It also rejected 13 invalid lease inputs.

One `watch` process reached the same endpoint on grants 9, 10 and 11. After grant 9 disappeared it closed the VLAN, ignored grants 8 and 9, rejected a late DHCP callback and blocked a second supervisor. On grant 10 the DHCP server changed the gateway and supplied two DNS servers at renewal. The same DHCP client installed both servers and the new route. DNS and HTTP succeeded again. The supervisor then handled a direct switch to grant 11 and released the lock when stopped during the next outage.

Separate tests confirmed that a conflicting route or resolver, replacement interface, missing VLAN authorization, unknown encryption, mismatched or out-of-range generation and inactive guard each prevented a new DHCP attempt. When the DHCP client exited on an unchanged grant, the supervisor cleaned up and stopped.

MIPS BusyBox `ip` reported netlink attribute length warnings under QEMU. Independent host-side checks in the test namespace verified the route, source address and cleanup. No physical OLT, optical path or public internet service was tested.

The [virtual ONU test](../../tests/vm/guest_ipoe.h) used the unmodified candidate supervisor, MIPS BusyBox and native guest `ip`. It refused an inactive VLAN. On grants 11, 254, 255 and 256 it installed a DHCP lease on `pon0.600` and used the default route for DNS and an off-subnet TCP endpoint. Each session exchanged 1,472-byte UDP and 32,768-byte TCP payloads in both directions. The Linux interfaces and virtual DMA counters agreed on 216 transmitted and 249 received frames across the four intervals before withdrawal. During the watchdog recovery measurement the accepted RX count held at 1,683 while the stale frame count rose from 63 to 64.

Signal loss, supply loss, a switch isolation fault and a watchdog timeout each closed the WAN. The supervisor removed its IPv4 address and restored the resolver. The peer and DNS routes disappeared while the LAN management route remained available. The first three trials used `run` and exited. The watchdog trial used `watch` and kept the supervisor running while the VLAN was closed.

On grant 257 the same supervisor obtained `198.51.100.102` in place of `198.51.100.101` and switched DNS from `198.18.0.53` to `198.18.0.54`. A fresh DNS exchange and 32,768 bytes of TCP payload in each direction used the new route. These packets fall outside the four intervals above. After `SIGTERM` the VLAN was down, its address and routes were gone, the resolver was restored and the lock was released.

Four earlier runs of `fca46fb5` did not complete all checks.

- Two host processes received signal 15, one during the third trial and another during the initial lease test.
- A second run reconnected but failed the RX check. During the watchdog measurement, accepted frames rose from 1,706 to 1,707 before the test peer answered DHCP. That trace does not identify the extra packet. The harness now holds the peer VLAN down for the measurement and checks its transmit counter. The original requirement of zero new accepted frames still applies.
- One run reached the 45-second guest wait limit before the fourth DHCP discovery. The harness now allows up to 120 seconds for the initial packet from the emulated client and reports a closed status pipe separately. The DHCP client's timers and the controller deadlines are unchanged.

The earlier `d19b7f62` build required a manual restart after each withdrawal. A run with `45e37efe` stopped before DHCP on the third grant. The cause remains unconfirmed.

The MIPS HTTPS test accepted the temporary certificate for `192.168.58.1`, rejected `192.168.58.2` and served the packaged start page twice. All 28 Wi-Fi tests passed on the host and under MIPS emulation with simulated radio responses. The physical board has yet to run this candidate.

The candidate's `uf-recover` restored a detached virtual AP port and the client's original DHCP lease. The Linux bridge then delivered 480 frames in order across 20 paths with no copies on the PON peer. After a simulated restart acknowledgement failure, the AP port was down and detached, the profile had no key and LAN1 retained its lease. The radio and netifd responses were simulated in an isolated network namespace.

## Earlier builds

The reports of earlier builds are not in the repository. For measurements on the board, see [hardware observations](#hardware-observations).

## Subsystem tests

### Factory profile tests

For `fc70664e`, the native reader and the Python checker agreed on both copies in each of two private backups. All four archived profiles were identical across the full 1,600 bytes. The host tests also injected failures at all 152 block reads. A diskless Linux guest exercised the kernel decompressor with matching and divergent synthetic copies. The LuCI tests ran on emulated MIPS.

On December 21, 2026, U-Boot verified the header and RAM CRC after a YMODEM transfer to the UF-WIFI. Linux booted `fc70664e` with the fiber disconnected. The driver resolved the two factory files on the board, checked their integrity and compared their decompressed contents. The extracted kit's `sh onu-id optics` and the authenticated LuCI page both reported **Two copies verified in RAM**. The host pinned the HTTPS certificate using its SHA-256 digest read over UART and confirmed logout. The driver exposes only the result, so the live check compares the two on-board copies to each other. The separate PC check compares the archived copies.

The saved profile loaded in Auto mode with VLAN 600. LAN3 negotiated 1 Gb/s full duplex and answered three of three local Ethernet pings. The switch test verified IRQ 28 and restored the mask. Both local loopback runs passed with three frames and 3,092 bytes in each direction per run. The in-memory O1–O5, loss, recovery and timeout test passed.

Three digital samples agreed. Lane 0 was off (`0x1f`), `RST_DONE` and `SOFT_RST` were zero, and the GTC channel was unavailable. The driver kept TX disabled. The test did not program the transceiver, measure optical power, establish clock lock or exchange traffic with an OLT. Flash and boot selection stayed unchanged.

### DSA and VLAN handoff

The installed board reported the `rtl8_4ap` tagger on `eth0` with MTU 1508. Both `pon0` and `pon0.600` had MTU 1500. The RAM driver now checks the CPU port, switch parent, tagger, MTU and RX handler availability when running the three-frame local loopback. It classifies each synthetic frame with the GMAC's network device while holding RTNL. The packets stay in local memory.

On December 21, 2026, the UF-WIFI booted `478ba677` over UART after U-Boot verified the RAM CRC. The saved profile matched the previous session. The DSA loopback passed twice. With the certificate pinned over UART, the host logged into LuCI, added 101 and 202 alongside 600, checked the VLAN table and inactive flags, then restored Auto with only VLAN 600 and logged out. LAN3 negotiated 1,000 Mb/s full duplex and returned all three local IPv6 pings. No flash or boot selection changes were made.

Three digital samples matched those from the previous boot. Lane 0 stayed off (`0x1f`), both reset bits were zero, the burst override was selected and the GTC channel remained unavailable. This test did not measure optical power, register with an OLT or carry traffic over fiber.

The diskless guest reproduced a restart that automatically brought every VLAN up and prevented the worker from removing stale interfaces. The fixed and extra devices now use `loose_binding on`. The driver rejects attempts to open a VLAN without a live service. In the guest, VLANs 600, 101 and 202 stayed down during activation. The worker learned 303 and 4094, deduplicated 202, and ignored 304 and 305 from other paths. Replacing the service and withdrawing it both removed the learned devices. The three configured interfaces remained.

Independent guest IP stacks exchanged ARP, 1,472-byte UDP payloads and 32,768-byte TCP payloads in each direction on VLAN 600 before and after reprovisioning. They also passed the same checks on VLAN 303 after discovery and explicit activation inside the guest. Only the Linux interfaces and the synthetic switch carried that traffic. The guest did not use a subscriber line.

### LuCI and VLAN administration

The installer checked the current flash against the local backups, wrote the inactive kernel in 16 blocks, compared the result with RAM and booted it before changing the default. After a second working HTTPS login on automatic startup, it removed the previous kernel. A final comparison verified the primary image, both profile slots and the factory data. The bootloader remained in place. The board-specific flash procedure is outside the distributable tools.

On the final boot, three digital samples showed lane 0 off (`0x1f`), both MAC reset flags clear, burst override selected, and no GTC sample. Both copies of the 1600-byte optical file in each private backup passed their internal CRC checks. File integrity cannot establish the calibration of the optical transmitter. The software frame loopback used three frames and 3092 bytes per direction.

The single-image build includes the official LuCI dispatcher, Bootstrap styles, rpcd login and server-rendered GPON templates. Tests used a direct LAN3 connection. The host checked the TLS certificate digest over the USB console, then tested the HTTPS session, CSRF guard, RAM-only test SLID and logout. The profile is separate from the web credentials.

The LuCI form created VLANs 101 and 202 alongside 600. The host compared each response with the actual VLAN table over UART, removed 101 and then 202, checked rejection of 4095 and restored automatic mode. With synthetic driver counters on the disconnected device, the worker created manual VLANs 101 and 202, learned 303 and 4094, and returned to the fixed VLAN 600. No Ethernet tag was received from an OLT. The [recovery notes](RECOVERY.md) describe the single-image layout and the two private backups.

### VLAN on the UF-WIFI (9d037919)

On December 21 the original firmware was temporarily selected for recovery while the second kernel was updated. All 16 chunks passed readback. The kernel and mapped flash passed checksum and byte comparisons. The second rootfs including the saved profile, original firmware, configuration, bootloader and factory data matched the corresponding pre-update checks. The trial and automatic restarts verified the UCI configuration and boot script, the lower interface and inherited MAC of `pon0.600`, no bridge membership, and no stale VLAN observations. The configured serial and MAC were checked again privately. The supplied label calls the address MAC without specifying a WAN interface.

The physical switch interrupt test passed on IRQ 28 and the LAN3 link ran at 1,000 Mb/s full duplex with three out of three local IPv6 replies. The internal loopback passed with three frames and 3,092 bytes in each direction including a synthetic VID 600 frame. The GPON channel remained unavailable. The detector did not report VID 600 as observed on the physical link. No Internet path, optical power, subscriber authentication or OLT provisioning was demonstrated.

### VLAN and registration in the virtual kernel

The kernel guest detected VID 600 on the active data stream and returned no observations after service expiry. The automatic controller delivered a directed O5 authentication request to the threaded handler. The synthetic provider checked the full response and the three-copy batch before simulated service setup. Host tests covered a short credential, a replaced epoch, a failed resample, a rejected queue, foreign and broadcast IDs, both dequeue failures and an ineligible service. No operator credential was used.

### Management build in the virtual kernel

Build `75934572` includes the [management channel](../driver/OMCI.md#management-gem-and-omci). The second activation used a dedicated management stream with a simulated queue owner and verified fourteen scheduled replies. The test rejected an incorrect session, stream, GEM port, length and CRC. It rejected both RX and TX data assignments overlapping the management stream. Service deletion and recreation retained the management allocation. The register fixture also checked the global selector and both direct table attributes. The guest transferred TCP and UDP both ways before and after the service change. All OLT transactions in this test used a virtual controller.

### Auto on the UF-WIFI

The December 21, 2026 USB transfer passed U-Boot CRC verification with `75934572`. Linux matched all 64 device tree nodes and two additional initrd properties. Both profile modes were read back through USB, first with the boot defaults and then with synthetic serial and MAC values. The interface retained the same identifiers across mode changes. Editing each field independently, interrupting an edit, simulation, restoration and local loopback all passed. The port, reset, clock, pin and transmitter readings matched before and after. The switch IRQ 28 count advanced twice. LAN3 returned to 1,000 Mb/s full duplex and three of three local IPv6 pings succeeded.

The board CPU also ran the [protocol tests](../../tests/driver/test_channel.c) from a temporary RAM file. The simulated controller passed OMCI discovery, snapshot, reset, retransmission, alternate ordering and MIB synchronization checks. The file was removed. These checks did not exercise optical signals or a physical OLT.

### Persistent boot on this unit (e1dbd81f)

An earlier long SPI read stalled before installation. After a power cycle, reads of at most 256 KiB and independent mapped checks verified both stock firmware banks. The mutable configuration already differed from the older backup and was compared against two fresh readings.

Only the inactive 4 MiB kernel partition received the new image. All 16 blocks passed SPI readback, the complete partition matched the staged bytes and the loader verified the image. A trial via the factory bank 1 command reached the Linux console and passed the driver checks before the selection was saved. The original kernel and root filesystem, factory data, bootloader and current configuration retained their checksums. The first reset returned briefly to the loader prompt and its capture ended early. Two further uninterrupted restarts both loaded `95030000` and reached the matching Linux console with Auto, empty profile storage and three local frames each way. No post-installation power removal was observed. See [recovery](RECOVERY.md).

### Persistent profile test (e1dbd81f)

Two 64 KiB blocks in the unused bank 1 rootfs tail were blank before testing. The first synthetic serial and WAN MAC returned in Auto after restart. A delayed console check confirmed the pair after an early monitor query failed. The writer now waits for late boot messages. Switching to bench mode produced generation 2 with the same pair and passed automatic readback. Restoring the empty profile cleared both copies. An independent read compared the entire second rootfs against the original backup, rechecked the bootloader, bank 0, configuration, hardware data and installed kernel, and confirmed both erased sectors. Linux again reported generation 0 in Auto with no serial and a random WAN MAC. LAN3 negotiated 1 Gb/s full duplex, answered three out of three local IPv6 pings and triggered switch IRQ 28. This check did not use a fiber link.

### Switch IRQ build on the UF-WIFI

On December 21, 2026, the bench UF-WIFI restarted from `fadc6046` with its fiber disconnected. U-Boot checked the image header and returned CRC32 `fa67eed4` for the RAM transfer. The live tree matched all 64 nodes with the two additional initrd properties. The kernel reported GPIO mask `0x31f`, disabled I²C controllers and no MTD interface. The board stayed in the new RAM session.

The driver mapped the switch to Linux IRQ 28. The first preflight reported active high, a pending link event and a zero interrupt mask. The [test](../../openwrt/gpon/rtl9607c_irq.c) temporarily enabled link-change notifications and observed the threaded handler on two runs. The counter advanced from 0 to 1 to 2, the mask returned to zero and the GPON source stayed masked. These runs can use the same latched event. The GPON child IRQs were exercised only in the virtual kernel.

Combined and separate changes to synthetic serials and MACs, cancellation, simulated activation and restoration passed. Local loopback processed three frames totaling 3,092 bytes each way per run. The driver finished with the original random MAC, no serial and `pon0` down. The sampled port, reset, clock, GPIO and transmitter fields stayed unchanged. After restoring the PC's temporary Ethernet profile, LAN3 negotiated 1,000 Mb/s full duplex and the bridge replied to three out of three link-local IPv6 pings.

A separate MIPS executable ran from the board's tmpfs and passed the 82 RX and 38 TX read checks, 39 automatic-mode filter faults, and OMCI reply, error and retry tests. The bus in this executable was synthetic. The test files were removed after the run. No optical calibration data was installed and no flash write was made.

### OMCI on the UF-WIFI processor

On December 20, 2026 the board executed [test_channel.c](../../tests/driver/test_channel.c) and [onu_activation.c](../../openwrt/gpon/onu_activation.c) as a static MIPS test binary under the existing RAM kernel. The PC checked SHA-256 after copying the executable to tmpfs over USB. The tests used memory-backed registers and synthetic frames. They verified the 48-byte Set, Create and Delete responses, every single-bit change in one 48-byte request, stale sessions, individual priority retries, both ways to clear the allocation and a changed upstream ONU-ID. The temporary executable and transfer files were removed. The board stayed in the same boot session with `pon0` down and no flash interface.

### Controller build on the UF-WIFI

On December 20, 2026, the previous `ba71d75a` bench session had no identity profile, no GPON service and one copper link. The PC restarted that session, stopped the matching U-Boot countdown and sent the new image by YMODEM. U-Boot checked the RAM image header and reported CRC32 `fadc6046`, matching the host. Linux 6.18.68 started on the RTL9607C. The board matched the 64 device tree nodes and two extra initrd properties. The reserved GPIO mask was `0x31f`. The radio was disabled and the flash subsystem absent.

| Board test | Result |
| --- | --- |
| Native `pon0` | Bound to `rtl960x-switch`, down and outside the LAN bridge |
| Temporary identities | Combined and independent serial and MAC edits passed. The kernel and Linux address agreed. An interruption at the MAC prompt preserved the previous pair. |
| Protocol exercise | Both test serials passed simulated activation and recovery on the board CPU. |
| Ethernet loopback | Four runs, at boot, after each of two test pairs and after restoration. Each processed three frames totaling 3,092 bytes per direction, including one VLAN frame. All frames stayed in the driver. |
| Cleanup | Test identities removed, serial unset and original random MAC restored. The checked port, reset, clock, pin and TX fields were unchanged. No kernel warning or fault was detected. |
| Physical LAN | LAN3 negotiated 1,000 Mb/s full duplex again. The board answered three out of three direct IPv6 pings. |

The board remained in the RAM session. No flash write was requested. The GPON lane remained off during these checks. The register queue transactions and table writes below were tested only against a simulated bus.

### Offline validation

The source suite passed 120 tests and the full suite passed 140. A separate MIPS user-mode run passed 22 inventory, Wi-Fi and Ethernet tests and ten GPON tests. These exercised the image's shell, ucode interpreter and ubus daemon with synthetic driver data. A ready sample followed by an unconfirmed reset returned no stale downstream fields. Malformed input caused the service query to fail.

The [common profile](../driver/OMCI.md#common-baseline-profile) passed independent Get, Upload, Upload Next and Reset request/reply vectors, a snapshot across a service change, sequence expiry, unsupported attribute masks, sync wrap and failures during reset. The virtual kernel verified Auto at boot, refusal of session entry in bench mode, and refusal to change modes on a live mapping. Two simulated OLT sequences exercised reset-first and audit-first discovery. No physical OLT interoperability was measured.

The [assignment tests](../../tests/driver/test_core.c) checked all 256 ONU-ID values and bus errors at all 35 reads. The tests passed on the host, under address and undefined behavior sanitizers and on emulated big-endian MIPS. The local archives matched all 29 register groups, including both ONU-ID fields. The [profile check](../driver/SERVICES.md#olt-profile-visibility) confirmed the stock menu condition on both firmware versions.

The [GTC tests](../../tests/driver/test_channel.c) injected a bus error and an all-ones value at each of 82 RX and 38 TX reads. The automatic receive path rejected 39 cases involving alarms, missing filters and unsafe clock or output settings. The simulated controller rejected expired and repeated grants, unrequested assignments, lost signal and uncertain completions. The suite passed on the host, with address and undefined behavior sanitizers and on emulated big-endian MIPS.

The PC editor tests used a virtual serial port and synthetic identifiers. The image's MIPS shell also ran through a pseudoterminal. It echoed neither identifier and submitted no change when interrupted at the MAC prompt. The [RTL9607C codec](../../openwrt/gpon/rtl9607c_ploam.h) matched both archived kernels' message layout. It passed the host, sanitizer and big-endian MIPS tests.

The [activation tests](../../tests/driver/test_activation.c) passed on the host, with address and undefined behavior sanitizers, and on emulated big-endian MIPS. They checked expected response bytes, each single-bit error in one assignment and one grant, foreign identifiers, timing boundaries, signal loss, recovery, deactivation and emergency stop. The preflight tests injected a read error at every step in the ready sequence.

### RX and TX in the virtual kernel

The guest runs the [RTL9607C controller](../../openwrt/gpon/rtl9607c_controller.c) used in the MIPS image. Its simulated regmap supplies FIFO contents and records dequeue and enqueue writes. A separate scheduler fixture supplies grant windows and resource slots. The guest rejected a missing scheduler, an incomplete callback set, duplicate attachment, old session events and a stale expiration during a replacement service.

The driver queued seven independently checked O5 acknowledgements across two sessions. The fixture tested a bus error at each of the eight writes, a full queue both before and after staging the message, a changed upstream ID and an expired epoch. A final full queue after a downstream dequeue invalidated the session and blocked a second attempt. The physical U-Boot transfer and the software tests give no measurement of optical power or timing.

Two sessions used different serials entered through the console editor. The first consumed explicit grants, crossed the superframe counter wrap and rejected duplicate grants. The second used the [threaded interrupt handler](../../openwrt/gpon/rtl9607c_rxtx.c) with a simulated interrupt domain. It consumed the seventh FIFO slot, staged the serial in the automatic slot, verified the two ONU-ID registers and rejected all explicit grants. Both sessions received management and allocation assignments, then processed baseline OMCI messages to configure a T-CONT and create a bidirectional GEM network CTP.

The switch IRQ test rejected an existing mask and inverted polarity. Each GPON interrupt cleared only its own status bit and preserved a link-change event. The [interrupt tests](../../tests/vm/fixture.c) ended 20 failed sessions without a second submission. Eight cases interrupted serial-slot writes. Five exercised signal loss, two upstream alarms, loss of the line interlock and activation timeout. Seven more tested failed or lost writes to either ONU-ID register, failure to resume, and missing or ambiguous request history. These tests check controller decisions using a synthetic bus. They provide no optical measurements.

The [virtual kernel test](../../tests/vm/test_vm.py) ran the image's MIPS shell against the native driver compiled for an x86-64 Linux 7.3.9 guest. Local loopback checked three frames totaling 3,092 bytes in each direction without queuing packets. The simulated registration test left the original preflight output unchanged. Even with the GPON selector, completed reset and state code 5, the driver refused link-up until a virtual controller supplied a valid service.

In each round the [packet socket test](../../tests/vm/traffic.c) sent five frames. Three came back on `pon0` with the expected contents, including Ethernet frames of 60 and 1,514 bytes and a 1,518-byte frame with VLAN ID 37. The driver dropped a frame from a different stream and left a copper-port frame for the lower interface. The guest refused local loopback while active and counted a TX drop immediately after invalidation.

The guest opened `pon0` on the native controller's event without a manual link-up. Repeated notifications kept the same mapping. After withdrawal, the guest rejected the retired mapping and recovered on new streams. Incorrect upstream assignment, an O6 transition, stream changes within one generation and loss of the lower Ethernet link all prevented continued use of the previous mapping. Restoring Ethernet carrier alone did not reopen the service.

A direct replacement of a live service changed both streams in one event. The fourth round brought the counters to 20 TX and 12 RX packets. The [IP test](../../tests/vm/ip.c) then used independent network namespaces on opposite sides of the switch. Linux performed ARP resolution and transferred a 1,472-byte UDP payload and a 32,768-byte TCP payload in each direction. The receiver compared every byte. The test caught a receive offset error that packet sockets had missed. The driver resets the network and transport offsets after removing the switch tag.

A low-priority OMCI Delete released the live GEM mapping and closed `pon0`. A duplicate Delete returned the original response. Retrying the earlier high-priority Create left the interface down. A fresh Create and new stream generation restored the service. The second IP test verified the same payloads in both directions.

The [register bus in the guest](../../tests/vm/tables.h) exercised the same Linux regmap table code as the MIPS build. It injected an error at each transfer in an install and remove cycle, then checked stale reads, a timeout, conflicting entries, a changed allocation, out-of-range slots and preservation of the management allocation. Seven services reached publication. One additional transaction rolled back after an upstream ONU-ID change during setup. An allocation withdrawal in the downstream queue closed the interface without a separate Ethernet event. The guest finished with `UF_ONU_VM_OK`.

The guest confirmed combined and separate updates, MAC changes through Linux, synthetic serial messages, boot-default restoration and driver removal. A duplicate MAC, malformed requests, unexpected chip or controller revisions, an active lane, either set reset bit and an injected read error all left the previous pair unchanged. The guest used an in-memory register bus throughout.

### Other offline checks

In a separate [bridge test](../../tests/image/test_bridge.py), the image's MIPS BusyBox changed the MAC twice on a running Linux bridge in an isolated network namespace. An independent kernel query confirmed each change and the restoration of the original address. This test simulated the board filesystem and LAN carrier readings. The physical identity test below covered only the GPON serial and `pon0` MAC.

The packaged initialization test passed with all synthetic debugfs files absent. Its memory model verified lane selection, polling, one masked clock update and two masked reset updates. It rejected both values of a selected burst override before lane preparation. The tests injected 992 clock changes (32 bits at 31 positions) and 990 changes to transmitter settings (22 bits at 45 positions). The writer stopped on drift, including between assertion and release. A failed transaction never returned a downstream sample or retried a failed write.

The kernel build compiled the [initialization and reset code](../../openwrt/gpon/reset_writer.c) against the Linux regmap API. A positive lane poll with no independent lock evidence stopped the test before its finish callback or any MAC write. The linked kernel contained none of the clock or MAC writer functions. The live monitor imported only the read operation from regmap.

The C decoder and reset simulation also passed as big-endian MIPS executables. The offline factory-code check matched both preparation paths on 4.11.1 and 4.0.4. It also identified the [software zero path](../driver/TRANSCEIVER.md#why-a-zero-tx-reading-is-inconclusive) in all three RTL8290 module files. Reanalysis of the nine saved v3 readings still showed no reset completion. Those readings came from the earlier hardware run below.

## Hardware observations

### Native ONU identity

On December 20, 2026, U-Boot verified the header and RAM CRC32 `cd8d87dd` after a USB YMODEM transfer. Linux 6.18.68 started with the expected 64 device tree nodes and two additional initrd properties. The host verified the console tool, reserved GPIO mask and disabled radio. The native `pon0` bound to `rtl960x-switch` and remained down outside the bridge. The session left NOR flash unchanged.

| Test on the UF-WIFI | Result |
| --- | --- |
| Set both fields over USB | The driver returned the expected eight-byte serial in text form. The MAC agreed with the independent Linux interface address. Neither input echoed to the terminal. |
| Change only the serial, then only the MAC | Each change preserved the other value. |
| Interrupt at the second prompt | Both previously configured values remained intact. |
| Run the protocol test with both serials | Both simulations passed on the board CPU. No exchange with an OLT took place. |
| Restore and reconnect the PC editor | The serial was unset and the MAC matched the original random address from this boot. |

Sampled link masks, pin routing, clock and transmitter controls matched before and after editing. Three digital samples matched the earlier monitor readings. Both sets of three startup readings, before editing and after restoration, showed lane 0 off and both reset flags clear. The controller did not report a downstream state. These discrete readings cannot establish physical transmitter inhibition.

### Earlier hardware builds

The original bench image was 4,117,147 bytes with CRC32 `6d5654a6`. The later monitor image was 4,131,467 bytes with CRC32 `184b264e`. Both used YMODEM over a CP2102 at 115200 baud. U-Boot checked the image header and RAM CRC before launching Linux. Neither test wrote the NOR flash. The inventory below includes earlier observations on this unit.

| Component | Observation |
| --- | --- |
| CPU | Two MIPS interAptiv cores, two hardware threads per core, four logical CPUs online |
| Memory | 256 MiB installed. Linux reported 251,880 KiB usable and roughly 188–195 MiB available during sampling |
| Storage | 32 MiB SPI NOR. The RAM system exposed no `/proc/mtd` |
| SoC temperature | 55–57 °C during sampling. The kernel listed a 105 °C critical trip point. These readings describe the SoC only |
| Watchdog and LEDs | The watchdog device nodes existed. The test did not open them. Only `mt76-phy0` appeared in the LED class. Front-panel LEDs and the reset button remain unmapped |

### Ethernet

After restoring the native ONU identity on the earlier build (`cd8d87dd`), `lan3` negotiated 1 Gb/s full duplex. The direct PC link received three of three IPv6 replies. GPON readiness remained unconfirmed, so the combined diagnostic returned status 2.

The monitor image (`184b264e`) negotiated 1 Gb/s full duplex on logical `lan3` and replied to three of three local IPv6 pings. The peer address matched before and after the test.

On an earlier build the first host test could not verify the Ethernet neighbor after sending its pings. The cause is unknown. The next check matched the neighbor to the bridge, received three replies and found zero RX and TX errors. The link test now rejects a conflicting neighbor before sending pings and requires a resolved matching address after the test. The updated test received three of three replies. The host retained its addresses and routes.

An earlier build also passed the ping test on `lan3` with no RX or TX errors. During a follow-up the link was still active, but the host had lost its link-local address, so the program sent no more pings.

The four copper ports share `br-lan`. The kernel includes 802.1Q, VLAN filtering, IGMP snooping, IPv6 and FQ-CoDel. The bridge reported VLAN filtering, multicast snooping and STP disabled. Use a single uplink to avoid loops. The physical socket order, throughput and internet connectivity remain unverified.

### Wi-Fi

The MT7603 negotiated a 2.5 GT/s PCIe link using GPIO 40 as its active-low reset. The radio driver read calibration data from the board. The eFuse MAC address had the group bit set on this unit, so mt76 selected a locally administered unicast address at boot. The [radio checks](../../openwrt/wifi/uf-ap) compare EEPROM and eFuse data and inspect the chip ID, power, temperature and crystal fields.

An earlier AP test reached `ENABLED` in hostapd. The PC saw `UFiber-AP` on channel 1 with WPA2. No client associated during that test. The Ethernet measurements above came from a separate session with the radio disabled.

The radio advertised HT20/HT40, MCS 0–15, AP/VLAN and up to four interfaces sharing one 2.4 GHz channel. The AP and station must use matching beacon intervals. The interface test created both interfaces and the driver accepted a four-address station. Both interfaces remained down and were removed afterward. Transparent WDS also requires the upstream AP to support four-address frames. See the [OpenWrt discussion of WDS](https://lists.openwrt.org/pipermail/openwrt-devel/2015-August/008893.html).

The OpenWrt [wpad package](https://git.openwrt.org/openwrt/openwrt/tree/package/network/services/hostapd/Makefile) supplies both hostapd and wpa_supplicant. The current image includes both symlinks at boot. The live inventory checks the wpad hash and client link without changing the filesystem. The earlier bench inventory reported SAE, 802.11r, automatic channel selection and OWE. WPS, EAP and mesh were not advertised.

The [controller tests](../../tests/image/test_wifi.py) exercised wired and WDS setup, invalid input, cable detection, mismatched association details, interruption, key removal and a retry after failure. They ran on the host and under MIPS user-mode emulation with simulated network responses.

No hardware test has demonstrated wireless repeating, roaming, a DHCP lease over Wi-Fi or routed internet access. The image includes a DHCP client but omits dnsmasq, relayd, Netfilter, PPP, WireGuard, LuCI and SSH.

### GPON

The earlier monitor image had 64 matching device tree nodes. Only the initrd start and end properties were added under `/chosen`. GPIO mask `0x0000031f` was confirmed. Both I²C controllers were disabled. That build lacked `pon0`. Both the earlier monitor and the current image excluded direct GPIO or I²C devices, `/dev/mem`, generic regmap register dumps and pinmux selection files.

On the monitor image (`184b264e`), all three startup readings during the Ethernet test reported `sds0_mode=0x1f rst_done=0 soft_rst=0`. The local ubus service agreed with the final MAC reading. The host returned status 2 and skipped downstream optical fields. The preceding builds (CRC32 `7fc2adf8`, `521a7926`, `82537814` and `c7b7030b`) returned the same selector and reset flags. Nine earlier readings confirmed the same MAC and reset flags but did not measure the selector.

The [factory code check](../../tests/factory/check_init.py) found an off selection (`0x1f`) followed by GPON (`0x08`) on lane 0 in both preparation paths on both firmware versions. This is a static comparison. The factory hardware session did not record the lane selector. The current observation identifies a missing prerequisite without proving why the lane is off or whether changing its mode would complete reset.

On the preceding build (`7fc2adf8`), the initialization simulation ran on the board's MIPS processor. The physical reset bits and switch masks matched before and after the run. That build did not sample the separate burst force register. Only the model cleared the clock selector and performed the two MAC reset updates.

| Field | Original factory firmware | Native monitor |
| --- | --- | --- |
| GPON MAC version | `0x11110320` | `0x11110320` |
| Lane 0 mode | No live measurement | `0x1f` (off) |
| `RST_DONE` | 1 | 0 |
| `SOFT_RST` | 0 | 0 |
| ONU state | O1 with no fiber | Unavailable |

The [driver notes](../../openwrt/gpon/README.md) explain why the reader stops at this point and what the reset simulation checks. A link bit, a version number or an O1 observation cannot establish working GPON service.

### Clock and transmitter readings

The first attempt stopped when a clock or pin reading differed across a transmitter query. The original error did not identify the field. The collector now names each changed field. Six follow-up groups showed no variation. The cause of the first mismatch remains unknown.

The paired comparison then recorded three consistent samples and stopped before running the simulation because the burst override was selected. A separate three-sample digital check after the Ethernet test matched the first saved group. The private reports were 51 seconds apart and agreed apart from their timestamps. The fiber stayed disconnected and the radio stayed off.

| Source | Reading | Interpretation |
| --- | --- | --- |
| Linux clock framework | Reference 25 MHz, CPU 900 MHz, memory 600 MHz, LXB bus 200 MHz | The device tree supplies the reference rate. Linux did not report a GPON PLL lock indication |
| Pin routing | GPIO 2 (TXDIS) and GPIO 4 (TXPWR) both had `gpio=0 dir=0 data=1` | Neither GPIO route was selected. Bank data cannot establish the electrical state of either signal |
| 125 MHz control | `force125=1 value125=1` | The override and its value bit were both set |
| Other clock controls | `stop=0 force155=0 value155=0 force_clk=0 value_clk=0 force_gmii=0 value_gmii=0` | Clock stop and the other three overrides were clear. This gives no frequency or lock measurement |
| Digital reset controls | `rstb=1 gpon_rstb=1 ana_rstb=1 inf_rstb=1 rx_rstb=1 tx_rstb=1` | These fields are separate from the MAC completion bit, which remained clear |
| Transmitter controls | `txdis_sel=0 txdis_oe=0 txdis_inv=0 txdis_force=0 ben_oe=0 ben_inv=0 ben_cfg_inv=0 txsd_force=0 txsd_inv=0` | The TX disable and burst enable output-enable bits were clear. The actual state of the optical transmitter remains unknown |
| Burst override | `ben_force_mode=1 ben_force_value=0` | The override selector was set despite the clear burst output enable. The value bit cannot establish optical power |
| Burst and TX disable settings | `ben_sync=1 ben_pdown=1 ben_pdown_inv=0 silent_ini=1 txdis_delay=4` | The delay field is a code. Its timing units remain unknown |
| Loss input controls | `opt_los_force=0 opt_los_value=0 opt_los_inv=0 cdr_los_inv=0` | No selected optical loss override. The monitor withheld downstream data because reset was incomplete |

**The 125 MHz override was selected in every saved sample.** Both factory versions contain a conditional step that clears this selector after a positive lane poll before the last attempt. The monitor found lane 0 off, so it could not observe that transition.

The [factory startup check](../../tests/factory/check_init.py) found three differences. In both releases, both preparation routines pass 0 for burst power-down enable, 2 for the TX disable delay code and 0 for burst force mode. The idle board read 1, 4 and 1 respectively. Those arguments occur at different stages of startup. The differences do not establish the cause of the incomplete reset or justify applying the factory arguments to an idle board.

The [offline metadata check](../driver/FACTORY.md#identify-the-driver-selected-by-the-factory-script) matched the RTL8290 module selection in the 4.11.1 startup script. This predicts the branch for the backup’s file names and leaves the physical chip revision unconfirmed.

The factory helper requests GPIO routing for both pins. The RAM session observed a different routing state. Applying the GPIO data bits to the peripheral signals would give an unsupported conclusion about the laser. The test left the pins, lane selection, clocks and reset controls untouched. Physical initialization still requires a verified clock source and independent evidence that the transmitter remains inhibited through startup. See [remaining bench work](../driver/RESET.md#remaining-bench-work).
