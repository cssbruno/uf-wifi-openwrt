# Management channel (OMCI)

## Management GEM and OMCI

The [isolated management session](../../tests/vm/guest_mib.h) starts after the last
virtual data service has stopped. It acquires the management stream in
a new O5 and issues the [42 planned transactions](../../openwrt/examples/omci-sequence.json)
through RX2, NAPI, the controller, GMAC TX and descriptor completion.
Each request is repeated with the same transaction identifier. The
controller must return an identical reply, keep the same frozen snapshot,
leave its inactivity clock alone and make no additional path commit.

The [guest inventory checks](../../tests/vm/guest_mib_values.h) compare 368 bytes
in 11 Gets and 21 upload rows to the lab fixture. The [exporter](../../openwrt/gpon/omci_history.py)
records operation, mask, row identity, length, revision, MIB sync, queue
counters and elapsed microseconds without copying attribute values.
It checks message lengths and row order against the independent Python
sequence planner. A successful run has 84 RX admissions and 84 completed
transmissions, eight commits and a final sync of zero. The timings are
guest observations. The actual inventory and OLT profile are still unknown.

The [descriptor observer](../../tests/vm/guest_descriptors.h) compares two live RX
layout readbacks to the assigned memory and tracks both ring cursors.
For each request and retry it samples RX on each side of the simulated
delivery and TX on each side of the ownership change, before recycling.
It stores ten constant words once and checks every pair against them.
The first words of all four states and both ring indices are kept per
exchange. No address or frame is published. The API queue and poll value
come from the TX plan in the driver. The guest issues no physical command.

Use `--descriptors descriptors.json` with `test_vm.py` to export the
[offline descriptor format](../../openwrt/omci_descriptors.py). Each successive group
of four records is RX and TX for the original, then RX and TX for its retry.
The [decoder](../../openwrt/gpon/descriptor_history.py) compares each group to the request
plan, verifies end-of-ring bits and checks the management SID. The earlier
illustrative four-record file has a different session and remains separate.

The [LOS observer](../../tests/vm/guest_signal.h) only runs in the guest. It takes
timestamps from the same clock as the traffic report and saves interrupt
values already read by the driver. The [timeline checker](../../openwrt/gpon/signal_history.py)
matches the five sampled superframes, the session change, the route
withdrawal and the next ready interface. Use `--signal signal.json` on
the same invocation that exports the traffic and recoveries. The virtual
restart request does not establish when light returned. The separate
[power comparison](../../openwrt/gpon/optical_series.py) takes two local records with clock
uncertainty and documented tolerances. Its examples use fictional readings.
Use `--instrument` alone to check a [meter worksheet](../../openwrt/gpon/instrument.json)
before observations, or add it to the paired comparison to check calibration
dates, instrument range, uncertainty and minimum capture duration. The
[example](../../openwrt/examples/instrument.json) describes a fictional meter. Its range
and timing margins refer only to the supplied instrument specifications.

In automatic mode the [controller](../../openwrt/gpon/rtl9607c_controller.c) handles Configure_Port-ID under RTNL. The queue owner reserves one bidirectional management stream and the implicit T-CONT. The OLT supplies the management GEM port. On a changed assignment, the controller retires the old Ethernet service, drains the management rings, checks the [PON_OMCI_CFG selector](https://jameywine.github.io/realtek-registers/RTL9607C/register/PON_OMCI_CFG/) and verifies the existing implicit allocation. The [table code](../../openwrt/gpon/rtl9607c_tables.c) programs a dedicated OMCI decoder and an upstream GEM mapping. The gate opens only after the assignment acknowledgement has been queued and the mapping has passed readback. An Ethernet service cannot take the management SID in either direction.

After staging the last ACK word for a new management stream, the controller checks the switch path, the VLAN ports and a batch of 32 rows, the OMCI decoder, GEM, GMAC reservation, RX layout, all RX descriptors and the masked interrupt source. The check runs again after enqueue and before opening the stream. A failure in the first check prevents enqueue. On a failure in the second check, the session stops with the gate closed. Software cannot withdraw an ACK already placed in the hardware queue.

Ring 2 starts once and then runs until the GMAC stops, so frames can also arrive between two sessions. A worker in the GMAC drops those unread. The controller checks the buffer address, size and end marker of every descriptor, even beyond the first empty slot. Before the first start it also requires both metadata words to be clear. Frames that completed before the new session opens are marked stale and never answered. After opening, a completion can be legitimate and NAPI handles it normally. The periodic check compares the live GMAC TX reservation with the session under the producer lock. It takes this lock separately from the OMCC queue lock.

The `receive_omcc` entry takes a reassembled G.984 OMCI frame and its descriptor metadata. It checks the session, revision, management stream, GEM port, [I.363.5 CRC](https://www.itu.int/rec/T-REC-I.363.5-199608-I/en) and ONU-ID. A baseline message has 48 bytes, and the GMAC may report 48 or 52. For a reported size of 52 only the extra four bytes are ignored. Baseline bytes 44 to 47 must match the CRC over the preceding 44 bytes, including when the received field is zero. Both paths check integrity before a request can qualify reception. If the chip strips this field, a separate hardware indication would need independent validation. See [G.988 §11.2.7](https://www.itu.int/rec/T-REC-G.988-202211-I/en). Only the reserved management queue can accept a reply. Invalid requests produce no queue submission. A changed hardware mapping or uncertain submission stops the session. The separate `omci` entry returning a reply to its caller is available only to the explicit scheduler.

The [descriptor helpers](../../openwrt/gpon/rtl9607c_data.h) interpret CPU-native option words
for a dedicated management ring with hardware tag extraction. The layout
follows the [RTL9607C CPU tag field table](https://jameywine.github.io/realtek-registers/RTL9607C/cputag/)
and the OpenWrt GMAC masks for ownership, segment boundaries and port.
The receiver requires one complete SDU per descriptor, a matching source,
stream, trap reason, epoch and GEM. DMA errors, VLAN metadata, ambiguous
length bits and unexpected routes are rejected before queue allocation.
The TX helper supplies port and stream routing words to the owner. It
leaves descriptor ownership, address, CRC policy and publication to that
owner. The submit callback must copy the route and reply synchronously.

The [offline checker](../../tests/factory/check_init.py) follows the RX callback and the TX
wrapper in 4.0.4 and 4.11.1. The 9607 branch tests reason 229 at bits
21–28 of the receive metadata. The sender initializes a 20-byte structure
to zero, sets bits 20, 21 and 23 plus a seven-bit SID in the fourth word,
and passes 48 bytes to the NIC helper. This gives 0x00b00000 before adding
the SID. For stream 127 the stock driver also clears bits 27 and 26 of the
first word. OMCI then uses the same `0x30800000` as Ethernet. Bit 17
belongs to the separate Ethernet path. NIC argument 4 selects the last of five
queues in the archived driver. Its linear path advances by 20 bytes per
descriptor and polls bit 0 of GMAC_IO_CMD (0x1434), also used by OpenWrt
for Ethernet. The archived first GMAC sizes (1024, 64, 64, 64, 64) do
not determine the Linux ring size. Keep one owner of the hardware ring.

The [GMAC overlay](../../openwrt/gpon/gmac.patch) checks the size and offsets of each
[DMA descriptor](../../openwrt/gpon/rtl9607c_dma.h) against the pinned driver. RX waits for
the device to clear OWN, checks the mapped address, segment flags and
buffer bounds, then unmaps the accepted buffer before handing it to
the network stack. Rearming restores the CPU's saved address and clears
the tag words. The LAN retains the in-band DSA tag and the original
Ethernet length and FCS rules. Short LAN frames never enter OMCI.

The sideband management path uses a dedicated coherent RX ring. The
[controller](../../openwrt/gpon/rtl9607c_controller.c) requests a count, stride and offset
from `rtl9607c_gmac_prepare_rx` on the attached GMAC. The GMAC allocates
descriptors and payloads once on its own DMA device, checks both 32-bit
ranges and refuses a different layout or a ring still in use. RX2 and the
GMAC each reserve room for the possible four-byte tail. After the offset
the buffer must hold 52 bytes for baseline or 1,984 bytes for extended
operation. Extended TX also requires explicit support from the GMAC.
The stock ring has 1,600 bytes per buffer, so it can only
carry baseline messages. Preparation writes no device registers. On
assignment the controller requires a masked source and a drained poller
through `rx_fenced`. It then checks that the poller remains disabled and
unowned and calls `rx_state` under the slot lock. The gate must be closed
and the interrupt masked. The controller checks the actual conduit and
poller, the shared RX and TX layout and the dedicated interrupt source at
three points. It does so before touching any descriptor, before publishing
the DMA address and after the two layout readbacks. A pending event is
refused if the ring never ran. On a running ring it only means that frames
were dropped, and the first rearm acknowledges it. The last two checks
also inspect every descriptor, including slots after a gap. Any failure
once armed keeps the ring bound until a fresh fence succeeds.

On the first session after a GMAC start, the controller arms each slot
with the route closed, issues `dma_wmb()` and calls `rx_publish`. Later
sessions write no ring register. They drop what arrived in between and
continue at the ring's current place. `rx_readback` must read the base,
size, CPU number and thresholds from the GMAC. No register reports the
buffer stride or the offset, so those two come from the armed descriptors.
The controller checks this layout after publication, on both sides of the
acknowledgement, immediately after the gate command and during periodic
checks. Only a successful gate opening and queue activation trigger the
first poll.

One serialized poller calls `poll_omcc` with a descriptor budget. It
stops at the first device-owned slot. Each consumed descriptor, including
a malformed one, uses one unit of budget. A changed address or end marker
stops polling and schedules session teardown. On retirement the controller
requires `rx_fenced` and a closed gate again before issuing `dma_rmb()`
and calling `uf_gmac_omcc_rx_retire`. A ring that never ran is wiped. A
running ring goes to the GMAC's worker and keeps receiving into its own
memory. If the owner cannot confirm both conditions, the ring stays bound,
even after a failed publication. The next assignment cannot reuse a bound
ring.

The [GMAC overlay](../../openwrt/gpon/gmac.patch) provides one management NAPI slot on the
conduit. The GMAC interrupt handler checks that slot and separately services
Ethernet, including on a simultaneous interrupt. An unused slot never reads
a management register. The [controller](../../openwrt/gpon/rtl9607c_controller.c) attaches the
poller under RTNL after publishing RX and before acknowledging the new
OMCC. The source must be masked. The board must supply four non-sleeping operations
for the dedicated source, all serialized by the GMAC slot lock with local
interrupts disabled.

| Operation | Contract |
| --- | --- |
| `rx_pending` | Return 0 for an unrelated interrupt, 1 for a management completion or a negative error |
| `rx_mask` | Change only the management mask and verify the new state |
| `rx_ack` | Acknowledge only a sampled management event, with the source already masked |
| `rx_state` | Read the dedicated gate and interrupt mask without clearing events or trusting cached commands. There is no idle field, because no source says how to tell that ring 2 has stopped |

## Common baseline profile

The [MIB handler](../../openwrt/gpon/rtl9607c_mib.h) implements a subset of [ITU-T G.988](https://www.itu.int/rec/T-REC-G.988-202211-I/en), table 8-1, clauses 9.1, 9.2, 11.2, A.2, A.3 and I.1. The test scheduler supplies a synthetic inventory covering the nine mandatory G.984 classes plus GAL Ethernet. The controller copies a validated inventory at attach. Without one, it omits the cardholder, software and ANI records, restricts ONU-G and ONU2-G attributes and disables extended messages. The [UF-WIFI driver](../../openwrt/gpon/rtl9607c_fiber.c) supplies the subscriber inventory. Interoperability with a live OLT still needs verification.

| Managed entity | Attributes in the test profile |
| --- | --- |
| ONU data (2) | MIB data sync, including Set and wrap from 255 to 1 |
| Cardholder (5) | Integrated slot, actual and expected plug-in unit type |
| Software image (7) | Two versions with validity, active and committed flags. The UF-WIFI hardware profile allows reads only. |
| ONU-G (256) | Vendor, version, serial, traffic management, battery backup and admin state |
| ONU2-G (257) | Equipment ID, OMCC version, security, queue, scheduler and GEM capabilities |
| T-CONT (262) | Allocation, deprecated value and null policy |
| ANI-G (263) | Reporting, T-CONT count, block size, signal thresholds and optional optical power measurements, limits and alarm reporting control |
| GEM interworking TP (266) | CTP, interworking option (1, or 5 with a subscriber side), bridge or mapper, user port, GAL and loopback state |
| GEM port network CTP (268) | Current port, T-CONT, direction, queue and descriptor pointers |
| GAL Ethernet profile (272) | Maximum GEM payload size |

The T-CONT allocation and GEM creation may arrive in either order. In the multi-connection profile an OMCI Set must bind the T-CONT to an available Alloc-ID before the data path can open. The driver rejects a second owner and preserves an explicit assignment of ID zero for ONU 0. A withdrawal suspends the association until that ID returns or the OLT changes the mapping. An intact baseline Create, Delete or Set for an unknown class returns result 4 even without a subscriber bridge. Get reports unsupported attributes separately. Upload freezes the mutable fields. Baseline Upload Next splits large records at attribute boundaries. Extended replies include the attribute length. The sequence expires after a minute of inactivity. Reset clears the mapping and sync while retaining PLOAM allocations and the management channel.

The [channel tests](../../tests/driver/test_channel.c) exercise error replies in both formats. An invalid MIB Reset target gets a result code and leaves the inventory intact. Get Next distinguishes a scalar attribute from a missing instance or class. [G.988 A.1.1](https://www.itu.int/rec/T-REC-G.988-202211-I/en) allows omission of trailing fields in some extended error replies. For compatibility the driver includes a zero mask on Get Next failure. Get Current Data reserves all three masks as described in A.2.41. The source flags below determine which performance classes can answer it.

A partial Set advances the MIB sync counter only when some value changes (G.988 I.1.2.2). On a profile without optical power measurements, an unsupported ANI-G ARC attribute and a supported attribute left unexecuted have separate masks in either format (A.2.6 and A.3.6).

For ME 171, Get Next reads the table copy captured by Get (table 11.2.2-1 and figure A.1.2-1). Deleting the live instance leaves that read in progress. It does not recreate the instance. A new successful table Get replaces the copy. The [bridge tests](../../tests/driver/test_omci_bridge.h) check the last 19 bytes of a 48-byte table and the 60-second inactivity limit.

Extended Get All Alarms requires a retrieval mode and Get All Alarms Next requires a two-byte sequence (A.2.9 and A.2.11). The channel ignores extra trailing fields. Synchronize Time accepts an omitted timestamp or a zero date. A partial extended timestamp or fields outside the ranges in A.2.33 and A.3.33 return parameter error. A successful synchronization resets the performance intervals and aligns the next quarter-hour boundary. The system clock stays unchanged.

The [multicast inventory tests](../../tests/driver/test_omci_links.h) cover ME 281. Its interworking option must be 0, 1 or 5 and its two unused fields must be zero. While the termination points to a GEM CTP or a legacy GAL profile, the model keeps those resources busy. Removing the reference releases them. This handles inventory dependencies only. Multicast forwarding remains outside the profile.

In the subscriber profile, bridge port 47/0xffff is reserved for multicast. Both Create and Set require termination point type 6 on this instance. A rejected Set leaves the port, MIB data sync and active data path unchanged.

## Management capabilities

The [capability tables](../../openwrt/gpon/rtl9607c_actions.h) of class 287, instance 0, describe the attached profile. Get returns the byte lengths of the managed entity list (`8000`) and the message type list (`4000`). Get Next reads one table at a time. Each copy expires independently after 60 seconds of inactivity. MIB Upload excludes both tables. MIB Reset invalidates pending reads.

The class list includes entities the OLT can create later. Ethernet histories (321 and 322) require a profile that supports bridge ports (47). A GEM-only counter source enables Get Current Data. The only threshold crossing alert of ME 341 concerns a G.987 counter absent in this G.984 profile. Alarm notifications require FEC, Ethernet monitoring or optical power. The [sequence tests](../../tests/driver/test_sequence.py) compare the two lists and every Get Next fragment with the compiled driver for 525 combinations of inventory, message format, counter sources and owner callbacks per build.

With an extended channel, Set Table updates the VLAN operation table of class 171, mask `0400`. The handler applies all 16-byte rows to a draft in order. An invalid row rejects the transaction. A valid batch publishes a single change and preserves any earlier Get snapshot.

Self-test 7 on ONU-G or a present circuit pack checks the inventory and the current O5 session, including the assignment and transmit controls. Loss of frame counter synchronization gives an incomplete result. This check covers neither optical calibration nor the subscriber data path. The queue reserves two slots for the acknowledgement and Test Result. A retry with the same TCI receives the cached reply only.

### Optical line supervision

Test 7 on ANI-G (263) returns five three-byte measurements in the order defined by [G.988 A.2.39.5 and A.3.39.5](https://www.itu.int/rec/T-REC-G.988-202211-I/en). The [encoder](../../openwrt/gpon/rtl9607c_ani.h) accepts voltage, received power, mean launch power, bias current and temperature. It clears all three bytes of each unavailable field. A profile without a source returns result 2. A source with no usable sample returns result 6 and sends no Test Result.

The UF-WIFI uses ANI-G instance `0x8001`. Its [RTL8290 driver](../../openwrt/gpon/rtl8290_start.h) already reads temperature during periodic supervision. The board passes the trimmed mean to OMCI before rounding or clamping it for the compensation table. A request makes no additional I²C transfers. The sample expires after two seconds. A failed tracking pass, an out-of-range reading or a stop invalidates it immediately. The only populated field on this board is type 12, in units of 1/256 °C. The sensor has coarser resolution.

Opening a management port, resetting the MIB or returning from O6 starts a fresh observation window. Even a brief signal loss invalidates the earlier temperature for new Test 7 requests. On the standard board, a request before the next successful tracking pass returns result 6 without a Test Result. A later request needs a new transaction ID because retries reuse the original response.

Voltage, bias current and temperature share the local sensor timestamp. Test 7 rejects observations older than the last one it saw. When one field changes or becomes invalid at the same timestamp, that field stays unavailable until the next observation. Other valid fields remain readable. A separately supplied optical power cache has its own timestamp, so either source can recover first.

Power readings require independent sources. Get uses mask `0040` for RX and `0004` for TX. It encodes power in 0.002 dBm steps. Test Result uses the same step relative to 1 µW, so a reading of −31 dBm produces −15,500 in Get and −500 in Test Result. Get distinguishes a missing source from a failed measurement using separate masks. Upload latches the available power values and their masks together. The board's receive-only diagnostic and its laser control settings supply neither live value to OMCI.

An owner with calibrated readings can attach an optional `uf_fiber_board.optics` cache before opening the service. It accepts RX, TX or both. Keep the cache alive through close, update it under RTNL and invalidate readings on loss of the source. Timestamps use monotonic nanoseconds. Temperature and optical power expire independently. The standard UF-WIFI board leaves this input empty and keeps the ANI-G mask `fe00`.

### Optical power alarms

With either power source, the [ANI-G handler](../../openwrt/gpon/rtl9607c_ani.h) adds the corresponding limits and alarm reporting control (ARC) per [G.988 §9.2.1 and A.1.4](https://www.itu.int/rec/T-REC-G.988-202211-I/en). Get and MIB Upload include the controls even if a sample expires. A Set validates all requested fields before applying them. A change to the reporting policy alone leaves the data path untouched.

| Source | Lower and upper masks | Units | Internal policy | Alarm numbers |
| --- | --- | --- | --- | --- |
| Receive | `0020`, `0010` | Each step subtracts 0.5 dB from 0 dBm | `ff` | 0 and 1 |
| Transmit | `0002`, `0001` | Signed half dBm | `81` | 4 and 5 |

The internal policy has no software limit for the selected side. An explicit lower limit cannot exceed the upper limit. A measurement exactly at the limit is in range. The alarm comparison uses the fresh raw measurement even when the signed Get field cannot represent it. A stale or missing reading preserves an active alarm until a fresh sample confirms recovery or the OLT removes the limit.

Get, Test, alarm processing and new MIB uploads use the same observation timestamp. An older power sample is unavailable even when it is still within the age limit. If the provider changes RX or TX at the same timestamp, that direction remains unavailable until a newer reading arrives. A frozen MIB upload keeps its original values. Following O6 recovery, the ONU retains the configured limits and alarm conditions but requires a new O5 sample before reporting recovery.

Setting ARC (`0100`) to 1 suppresses notifications on the ANI and its associated FEC monitor. Get All Alarms mode 0 includes suppressed alarms, while mode 1 omits them. Each request freezes a new list and resets the alarm sequence. Get All Alarms Next reads that copy even if a condition changes.

A mode 1 audit during ARC leaves the ANI-G and FEC transmission history intact. For example, an optical alarm may have entered the TX queue before the OLT enabled ARC. If the condition clears while reports are suppressed, the OLT still needs the clearing notification when reporting resumes. The [duplex tests](../../tests/driver/test_omcc_duplex.c) check both orders of DMA completion and audit. A mode 0 audit already reconciles those instances, so a late completion cannot overwrite the snapshot. Both modes include Ethernet monitors.

The ARC interval (`0080`) is measured in minutes. Zero releases suppression as soon as the line is clear. Values from 1 to 254 require a continuous trouble-free interval. A fault or a gap in valid measurements restarts the timer. Value 255 requires an explicit release. Automatic release emits an attribute value change notification for `0100` with value zero. That notification leaves the alarm sequence and MIB sync counter unchanged.

An enabled FEC threshold also requires a usable measurement before the ANI can be declared clear. With continuous valid FEC observations, a quarter-hour boundary alone does not restart the quiet period. ANI-G requests check the latest FEC observation before releasing ARC. A newly synchronized or resumed monitor needs two samples. A Set that lowers a threshold after a sample expires waits for the next valid observation before raising an alert.

The driver interrupts the ARC timer as soon as a threshold change reveals a FEC fault or enables a limit without a usable measurement. Removing the monitor before the next optical read still requires a fresh quiet period. An unconfigured FEC threshold imposes no such wait.

### Alarm transmission

Under [G.988 §11.1](https://www.itu.int/rec/T-REC-G.988-202211-I/en), the driver starts with baseline alarms and attribute value changes even when the board supports extended messages. It switches after processing a valid extended command for the current activation. Corrupt frames and stale sessions cannot select the format. An ordinary MIB Reset preserves the selection. Replacing the management port or recovering from O6 starts with baseline notifications again. Solicited replies still use the request format.

The [OMCC controller](../../openwrt/gpon/rtl9607c_controller.c) submits one alarm or ARC notification at a time and gives requests priority. Each alarm submission attempt consumes a sequence number so a lost notification leaves a gap (G.988 A.1.4.1). ARC notifications do not consume alarm numbers. The completion callback records the TX cookie after successful DMA completion. Under RTNL the controller matches that cookie before marking a bitmap as reported. A failed route check, rejected submission, expired descriptor or unconfirmed queue flush leaves the reported state unchanged. DMA completion establishes local transmission only. OMCI supplies no OLT acknowledgement for these notifications.

If the condition changes in flight, the next pass compares its current state with the bitmap actually sent. Crossing a quarter-hour boundary still requires a clearing notification before reporting the same threshold again. A deleted monitor cannot pass its reported state to a new instance in the same slot. A new Get All Alarms snapshot resets the alarm sequence even when an earlier completion arrives late.

The closing sample can itself reach a threshold. Each monitor retains the oldest unsent closing bitmap until transmission completes, even if a request takes priority. It can hold 16 closing bitmaps. If transmission remains blocked beyond that capacity, subsequent crossings are combined into the last waiting bitmap. Those additional intervals can no longer be distinguished. The controller sends the closing alarm, its clearing notification and any new interval alarm in that order. A failed submission leaves the bitmap available for retry. Get All Alarms reports live conditions and supersedes the queued bitmap for each audited monitor. Synchronize Time discards undelivered crossings. ARC-suppressed FEC crossings from a finished interval are never replayed.

The [MIB Reset handler](../../openwrt/gpon/rtl9607c_mib.h) clears the configuration, MIB data sync and pending reads. Within the same activation it preserves the alarm sequence, including the number of an alarm still in flight. The ONU-created ANI-G survives the reset. Removing a configured limit can therefore produce a clearing notification for a previously reported alarm. A newly created PM monitor starts with a fresh bitmap. The [duplex tests](../../tests/driver/test_omcc_duplex.c) exercise completion before and after reset with baseline and extended notifications.

Get All Alarms Next returns one 32-byte entry per request in this profile. A new audit replaces the frozen list. After 60 seconds of inactivity or for an index outside the list, the baseline response contains 32 zero bytes and the extended response has zero content length. The [sequence tests](../../tests/driver/test_sequence.py) compare 768 combinations of formats, ARC, retrieval modes, Ethernet monitors, indices and elapsed times with the [offline planner](../bench/OFFLINE-CHECKS.md#alarm-audit). Each test removes the monitors before reading the frozen list.

### Performance monitoring

The [performance handler](../../openwrt/gpon/rtl9607c_pm.h) has 16 shared slots for threshold data (273 and 274), FEC (312), Ethernet frames downstream and upstream (321 and 322) and GEM CTP history (341). The physical UF-WIFI profile leaves these classes disabled. Its DMA statistics cannot establish FEC, GEM payload or per-bridge-port totals.

Threshold data identifiers span the full 16-bit range. A pointer to an existing profile resolves even when its identifier is zero. Within the profile, a threshold value of zero or 0xffff disables that individual limit.

An owner with qualified measurements can attach a [`uf_pm_source`](../../openwrt/gpon/rtl9607c_service.h) through `uf_fiber_board.counters`. Keep the source and its context alive until close. Select supported classes, set a positive freshness limit below 15 minutes and supply a non-destructive `read` callback. Under RTNL it copies one complete cached sample without hardware I/O. The controller polls installed monitors in O5. Create, Synchronize Time, Get All Alarms and Get Current Data for counter attributes also check the cache. Transaction retries reuse the original response.

Use cumulative 64-bit totals in G.988 attribute order, five for FEC, four for GEM or fourteen per Ethernet direction. The provider extends narrow hardware counters and advances a nonzero `series` on reset. Each sample carries the session epoch, configuration revision, class, instance, actual GEM port ID (zero outside class 341) and monotonic timestamp in nanoseconds. A stale, future, mismatched or regressing sample leaves the last accepted reading intact. The channel resolves the GEM from the monitored CTP even when another connection carries the selected service.

For the same monitor, binding and revision, both an older series and a lower total within the same series stay invalid across interval changes, Synchronize Time and recovery from O6. A service revision closes any completed interval before discarding the reference. The driver retains accumulated totals for an unchanged monitor but waits for two readings from the new revision before comparing thresholds. Repeating a Set that leaves the service unchanged keeps the existing reference.

The first reading establishes a reference. The next distinct valid reading supplies the first difference. A reset or revision change starts a fresh reference. At the end of each 15-minute interval the driver checks the cached sample. A newer, still fresh reading from the same series and binding can update the closing counters and trigger an alarm even if its timestamp falls just before the boundary. Only a reading exactly on the boundary can both close the old interval and serve as the new reference. A difference that spans the boundary is never assigned to either side.

If a read fails temporarily, the same fresh sample can confirm a previously measured difference at closing. Repeating the first sample alone cannot establish a difference. A new series first observed at closing retires the old series even when the sample predates the boundary.

A GEM port change on the same CTP also retires its old history. The previous interval is readable only if the last measurement was usable and still fresh at its boundary. Result 9 separates missing measurements from unsupported attributes, keeping the interval number and threshold pointer readable.

[G.988 I.4](https://www.itu.int/rec/T-REC-G.988-202211-I/en) leaves the effect of MIB Reset on the PM clock unspecified. This profile keeps the existing quarter-hour boundary and interval number when the OLT resets the MIB during an activation. Recreated monitors join that clock with empty counters. Synchronize Time explicitly realigns the clock and resets the interval number.

Get reads the previous 15-minute interval. Get Current Data reads the running counters. Counters saturate at their attribute width. A performance monitor must be removed before its port can be deleted. Upload freezes only the persistent control fields. FEC and Ethernet thresholds can generate alarms and a clearing notification at the next boundary. Get All Alarms freezes active entries for subsequent Get All Alarms Next requests.

The [interval tests](../../tests/driver/test_pm_intervals.h) exercise counter resets, service changes and ARC interruptions. The [sequence tests](../../tests/driver/test_sequence.py) compare the driver and [offline clock](../bench/OFFLINE-CHECKS.md#performance-intervals) at all 900 possible second offsets in both OMCI formats. They check the interval number and time to the next boundary before and after MIB Reset, including wraparound from 255 to 0.

### Software and restart

A board owner can supply an optional `uf_omci_owner` with exclusive staging memory. Start negotiates a window of up to 256 sections. The driver checks the order of silent sections, acknowledges the end of each window and rolls a failed window back to its start. End checks the image size and CRC without counting baseline padding. The owner must authenticate the image and complete persistent storage before reporting success. A busy owner may ask the OLT to retry. Aborting, resetting or closing the session clears staging memory.

Activation and reboot require separate authorization callbacks. The completion callback can schedule work only after the original positive reply leaves DMA successfully. Commit requires a valid active image and a successful owner callback. The UF-WIFI profile installs none of these callbacks. The [duplex tests](../../tests/driver/test_omcc_duplex.c) use memory fixtures and simulated DMA completions.

## Extended messages and recovery

The common and subscriber inventories both answer Get All Alarms, Get All Alarms Next and Synchronize Time. An unavailable action on a known class returns result 2. Unknown classes return result 4. Neither refusal changes the service. Extended GEM CTP Create accepts an omitted downstream traffic descriptor pointer or both bytes of the pointer. A one-byte fragment is discarded before the request reaches the service.

The [sequence tests](../../tests/driver/test_sequence.py) compare the [offline planner](../bench/OFFLINE-CHECKS.md#subscriber-and-router-inventory) with the compiled class masks, widths and Upload Next rows. They delete an instance between Upload and Upload Next to check the frozen inventory in both formats.

Device identifier 0x0a uses a 48-byte frame. Identifier 0x0b uses a 10-byte header, up to 1,966 content bytes and four CRC bytes. Extended Create includes the execution mask only on parameter errors. Extended Set includes both masks only for failed or unknown attributes. A successful Create or Set has a one-byte result. The extended format is opt-in. The physical GMAC leaves the capability off.

The [channel](../../openwrt/gpon/rtl9607c_channel.h) keeps the last reply for each baseline priority and one for extended messages, following [G.988 §§11.2.1 and B.2.2](https://www.itu.int/rec/T-REC-G.988-202211-I/en). The top bit of the transaction correlation identifier (TCI) selects the baseline priority. Extended messages use all 16 bits in a single sequence. Once frame and session checks pass, a matching TCI returns the original reply byte for byte, even if the new request changes the operation or the data. The channel skips execution and leaves the MIB upload timer untouched. The OLT must choose a different TCI for a new command in that sequence. Replacing the management port or leaving O5 clears the history.

[Protocol tests](../../tests/driver/test_channel.c) cover damaged and truncated retries, changed operations and a change in the last content byte of a full extended frame. [Sequence tests](../../tests/driver/test_omci_sequence.h) interleave writes across all three sequences and verify that a repeated TCI cannot advance a frozen upload.

Before `reserve`, a pending PON data mapping returns `-EAGAIN` without changing the CAM or VLANs. The scheduler can also return `-EAGAIN` from `reserve` on contention before it changes hardware. The controller returns `-EINPROGRESS` and retries after 50, 100 and 200 ms. Each attempt rechecks the generation, session, mapping and lower link. Repeated offers cannot extend the retry budget. Exhaustion retires the generation. Detach cancels pending work. No optical restart or uncertain write is retried.
