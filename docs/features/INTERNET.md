# Internet and laser

## Laser

- The laser chip starts at every power-on, but the driver **sends no light until the provider authorizes the router**.
- The panel has no button to turn it off. Unplug the fiber or the power.
- Serial number, MAC and laser calibration come from the unit's own flash. The calibration is checked twice at every start.

On [bank 1 build 7e7d18da](../bench/RESULTS.md#bank-1-build-7e7d18da) the startup checks passed with the fiber disconnected. With the fiber connected, [74565027](../bench/RESULTS.md#luci-update-to-74565027) reached O5 and then stopped during the management channel checks. Optical power still needs a [bench test](../bench/CONSOLE.md#before-the-optical-test).

## Reading the connection

**Status → Connection** and **Network → Internet** show the provider settings, the laser request, registration and the internet session. Amber on the laser means startup was accepted and transmission is still pending. **Network → GPON** shows the registration stage, OMCI status, data GEM and authorized VLANs. A router at O5 can still be waiting for an IP address.

The traffic chart uses the byte counters on `pon0`. It keeps up to a minute of samples in the visible browser tab. Hover, tap or use the arrow keys to inspect a reading. The solid line shows download and the dashed line shows upload. If a sample fails or the counter restarts, the chart waits for fresh readings.

In the connection report (`uf-wifi-diagnostics.txt`), `owner save` and `owner erase` record confirmed writes. Check the following events to see whether the connection returned. If the driver is unavailable before any order, the next outage still counts.

## Fiber logs

Open **Network → GPON → Download fiber logs** to save `uf-wifi-gpon.txt`. The authenticated download uses the same history as **Status → Connection**. Save a copy before and after a test, before any restart. Each event has a time in seconds from startup and a count. The report includes recent GPON alarms from the kernel. It omits the subscriber identity, service identifiers, credentials and unrelated system messages.

- `laser on` records an accepted request. `releases` counts releases of the transmit block. Optical power requires a meter.
- `stop last=shutdown` means the driver could not confirm that the laser is off. A service interruption immediately afterward appears as `down service` in the connection report because the cause is uncertain.
- `state=off error=-16` means a resource was busy during startup. A later `state=waiting error=0` means the driver has accepted a request. Compare the history and uptime before drawing conclusions across restarts.
- `registration=1` means O1. `last=signal` indicates that the controller could not confirm the signal. `registration=5` means O5, and `o5` counts entries into that state since boot.
- [Build 0738625d](../bench/RESULTS.md#luci-update-to-0738625d) reached O5 and enabled the management transmit queue. `GPON OMCC TX armed, RX2 supervised` confirms the queue is ready. Check `onu_dma` for actual management traffic. The [driver](../../openwrt/gpon/rtl9607c_onu.c) reports `driver_tx=disabled` while the internet interface `pon0` is waiting for service. That field does not measure optical output.
- `stop last=deactivated phase=5` records a Deactivate_ONU-ID command decoded during O5. See the [O5 session report](#o5-session-report) for the optional reason and the versions that record it.
- `GPON RX1 stage` and `GPON RX2 stage` show how far a frame got through the [RX1](../driver/RX-RING.md#rx1-management-frames) and [RX2](../driver/RX-RING.md#rx2-management-frames) checks. The log records the stage and size. Stage 7 means a request reached the queue. Check `onu_dma` for completed replies.
- The fiber download includes the bridge decision in `onu_provision`. It reports the handoff, whether a priority mapper is present and whether untagged traffic is allowed. The VLAN list stays out of this line.
- `stop last=dma phase=5` records a stop during a management channel check in O5. A rising `o5` count with repeated stops means the router keeps registering and losing the session. Check **Status → Connection** for the current WAN address.
- `GPON DMA open check rx2-clear failed: -5` means the driver read the Ethernet controller's RX2 enable bit as zero after requesting the queue. This is the queue used for GPON management. Check the LAN counters separately.
- In the fiber download, `GMAC stopped, ring 2 remains claimed` confirms that the management ring stayed reserved after the controller stopped. `GMAC IRQ retirement failed, retaining any RX2 claim` means the interrupt could not be retired. That warning alone does not establish whether RX2 was reserved.
- In builds `a80cd586` and `2fa72b32`, `rx2-silent` and `rx2-event` recorded a 250 ms timeout without and with a pending event respectively. Build `0738625d` removes that wait. A full ring or a failed configuration check still blocks opening. See [RX2 admission](../driver/RX-RING.md#rx2-readback).
- `GPON OMCC TX armed, RX2 supervised` means the driver verified and opened the empty management transmit queue. The suffix `RX1 armed` confirms the RX1 management handler was attached at opening. With `RX1 unavailable`, only RX2 could accept requests at that point. Older logs omit this suffix. Check `onu_dma` for actual traffic. Its `rx` counts accepted requests and its `tx` counts completed replies. The `rx` and `tx` fields on `onu_service` are current queue lengths.
- When comparing updates, record the checksum from **System → Update**. Two different kernels can share the same `image` label in the report.
- `onu_channel` samples the MAC at download time. Its state and superframe can survive an attempt. The MAC may already show state 2 while the driver still reports O1. A sample taken during a retry pause cannot establish what first stopped the receiver.
- New builds export kernel messages with or without timestamps. `GPON startup busy at` names the operation that reported a busy resource. `GPON startup signal check failed at` identifies the failed check during startup. The steps cover lane setup, downstream alarms, receiver qualification, activation, the initial channel check and pending interrupts. A missing message can also mean that the log has rotated.
- `no reading` means the value was unavailable, for example while the driver was busy. Download again after a few seconds to take another sample.

### O5 session report

Starting with `5854ce38`, a `GPON O5 stop` entry summarizes an O5 session that ended with Deactivate_ONU-ID. The driver records it after shutdown. It uses the normal FIFO reads and never copies the ONU-ID, port numbers, credentials or payload into the report. Each counter stops at 9999. The report starts over at the next O5 entry.

| Field | Meaning |
| --- | --- |
| `stop` | The deactivation was directed at this ONU or broadcast to all ONUs. |
| `ms`, `first_ms` | Milliseconds from entering O5 to reading the stop and the first valid management port activation respectively. Ignore `first_ms` when `config=0`. |
| `config`, `alloc` | Decoded management port activations and allocation commands, including copies. |
| `mode`, `ignored` | Directed Encrypted_Port-ID messages accepted or ignored by the decoder. |
| `other` | Other directed requests the parser could not handle. |
| `asked`, `answered` | Directed Request_Password messages and requests for which the driver queued a reply. No password value is logged. |
| `ack`, `pending` | Acknowledgements queued locally and whether the urgent queue was nonempty when the stop was sampled. Neither proves reception at the far end. |
| `reason` | Added in `a7db3d12`. Zero means unspecified, 1 through 16 are suggested codes, and −1 means an unlisted value. Earlier builds did not record this field. |

[ITU-T G.984.3 Amendment 2, clauses 9.2.3.5 and 9.2.3.8](https://www.itu.int/rec/dologin_pub.asp?id=T-REC-G.984.3-202511-I%21Amd2%21PDF-E&lang=e&type=items#page=64) specifies two separate messages. Deactivate_ONU-ID can give a reason in octets 3 and 4. Older equipment may leave these unspecified. The driver only logs the [Supplement 84, Table 8-1](https://www.itu.int/rec/dologin_pub.asp?id=T-REC-G.Sup84-202503-I%21%21PDF-E&lang=e&type=items#page=13) codes and always honors a valid stop.

For Encrypted_Port-ID, bit 1 of octet 3 validates the request and bit 0 selects the encryption mode. Earlier builds reversed those bits. With the fix in `5854ce38`, the [decoder](../../openwrt/gpon/rtl9607c_oam.h) accepts `0x02` as a valid unencrypted port request and ignores `0x01`. The diagnostic counters cannot reconstruct the previous messages.

### RX activity

On build `0738625d`, a quiet channel reports activity after approximately one second and ten seconds. Both samples compare with the opening of the management queue. Build `2fa72b32` sampled only during its 250 ms wait. A `1` indicates activity, `0` indicates no observed change and `x` indicates an inconclusive reading. Neither an unchanged counter nor a quiet interrupt establishes the cause of the timeout.

| Field | Observation |
| --- | --- |
| `omci`, `drop`, `crc` | Increases in the switch's OMCI receive, drop and CRC error counters. The [RTL9607C register index](https://jameywine.github.io/realtek-registers/RTL9607C/) lists the offsets as `0x32f40`, `0x32f38` and `0x32f4c`. Their behavior on this board still needs confirmation. |
| `pon1` | The in-band Ethernet driver counted a PON-tagged frame on ring 1. Its contents and service are unknown. |
| `err1` | The shared Ethernet receive error count changed. This includes short frames. |
| `pos2` | The ring 2 hardware cursor changed. |
| `swept` | The driver has already discarded at least one completion between sessions during the lifetime of this RX2 allocation. This flag is cumulative. |

The [reader](../../openwrt/gpon/rtl9607c_rx2.c) makes no writes to the statistics block and cannot authorize a frame. The report omits counts, addresses, identifiers and packet contents from this observation.

### Activation checks

Starting with build `71fdf705`, an activation stop can include the [sample used by the driver](../../openwrt/gpon/rtl9607c_channel.h) immediately before it stopped. A line saying `stopped at mode`, `reset` or `clock` indicates which prerequisite failed. `stopped at sample` means no coherent reading was available.

For a complete reading, `state=2 unassigned=1` is the expected standby state. The ONU identifier is never included. `alarms` uses bit 0 for LOS, bit 1 for LOF and bit 3 for LOM. LOM alone does not block activation. The remaining fields show hexadecimal differences from the driver's expected settings. A zero means the check matched.

| Field | Check |
| --- | --- |
| `clk`, `burst`, `opt`, `iface` | Clock, burst and optical overrides, and the interface clock selector |
| `ds`, `dp` | Downstream configuration and PLOAM filters |
| `us`, `up`, `proc` | Upstream configuration, automatic PLOAM settings and processing flags |

These fields use the same reads as the activation check. The driver logs them after shutdown. Compare them with the latest `onu_channel` separately, since the latter samples the device when the report is downloaded.

## Reconnection

After a fault, [uf-laser](../../openwrt/fiber/uf-laser) requests shutdown, verifies it and retries automatically. The delays grow from 10 to 20, 40 and 60 seconds, plus the 10-second polling interval and the time to process each order. A new attempt requires confirmation that the chip is off. The panel counts O5 as current only while the session is running.

**Internet** reports persistent problems such as failed GPON synchronization, a blocked router, a refused login or a laser that did not start. [The internet client](../develop/INTERNET-CLIENT.md) explains DHCP, PPPoE and sharing.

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
