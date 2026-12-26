# Data path

How Ethernet frames enter and leave the fiber, and how the queues are bound to a grant.

**Local loopback on the board** needs the laser off. Run `cat /sys/class/net/pon0/onu_loopback` on the console. It needs no configured serial or changed MAC.

The driver checks the idle state before and after processing three Ethernet frames, including a VLAN frame. It checks each outbound switch tag, substitutes an independent inbound tag, rejects a different stream and compares the recovered frame with the original. A pass reports three TX and three RX frames totaling 3,092 bytes each way. These counts are local to the test. It never queues the frames to a physical device or increments the interface's packet counters. The `optical_tx=0` field counts optical submissions by this test. It does not measure laser output.

**Packet sockets in a guest** exercise the full Linux transmit and receive paths. Follow the [virtual kernel instructions](../develop/VIRTUAL-KERNEL.md). The [guest fixture](../../tests/vm/fixture.c) supplies a simulated scheduler, switch register bus and Ethernet peer. The [packet test](../../tests/vm/traffic.c) checks frame contents, VLAN ID, interface counters, stream isolation and service expiry. The guest and MIPS image use the same controller implementation.

**PON data reception** uses the in-band Ethernet ring. The GMAC scans
all 1,024 ownership bits under the binding lock before publishing a
new data grant. A CPU-only bitmap marks completed slots even beyond
an unfinished descriptor. Rearm clears the slot under the same lock,
including on the error path. A count of marked slots lets NAPI skip
that lock once the first lap has cleared them all. A mark missed by the
unlocked test costs one new PON frame and never admits an old one.
A marked copper frame still takes the
normal DSA and GRO path. A marked frame from port 5 cannot enter a
new service even if both directional SIDs and the VID are reused.
This requires the real scheduler to stop and drain the old stream
before publication. An ownership bit alone cannot date a frame that
the device has yet to finish.

NAPI checks address, segment flags, end marker and length before
classifying the unmapped buffer. A port 5 frame must have a live
attachment, valid reason, RX SID, size and authorized VLAN. The GMAC
samples the clock once for the full liveness check, and the ONU
driver then checks only the words that a withdrawal clears. The
driver decapsulates it under the binding lock, then releases the lock
before calling `netif_receive_skb_core` on `pon0`. This skips generic
XDP, RPS and deferred GRO for the PON path. Reserve buffers are excluded.
The lower RX handler rejects unversioned port 5 injections. Unregister
waits for the receive RCU section before replacing the binding.
Counters describe driver admission, not application delivery. Invalid
descriptors have no trusted source and stay in the GMAC error counters.

**PON data transmission** uses the [GMAC producer](../../openwrt/gpon/rtl9607c_dma.h) directly from
`pon0` after the upper queue, VLAN admission, software checksum completion
and switch tagging. This avoids leaving a packet without its generation
in the lower qdisc during a service change. Copper traffic retains its
usual queue, except in the images that forward traffic, where
[gmac-queue.patch](../../openwrt/gpon/gmac-queue.patch) removes it. On UF-WIFI the ordinary GMAC producer rejects ApolloPro TX
masks containing port 5, including mixed PON and copper destinations.
The [guest](../../tests/vm/guest_data.h) returns OWN and unmaps the buffer before
handing accepted traffic to its internal Ethernet peer.

A frame takes these steps on its way to the wire:

1. `pon0` checks without the clock that its service is still bound, then
   builds the tagged frame.
2. The GMAC maps the buffer before taking the TX lock that LAN, PON and
   OMCI share. A frame that finds the ring full skips the mapping.
3. Under the lock it checks the binding, SID and VLAN. It then samples the
   clock once and takes the only full liveness decision, just before OWN.
   The deadline of the slot starts from the same sample.
4. A refused frame is unmapped and freed after the lock is released.

A single doorbell covers every descriptor published before it. While the
stack announces more frames, the driver holds the doorbell back. It rings at
the end of the list, when the ring fills, or when the last frame is refused.
A copper or OMCI frame posted meanwhile rings for the waiting ones and arms
their timer. PON data may hold a quarter of the ring, so a stalled upstream
leaves the rest to the LAN.

In the images that forward traffic, [pon-slow.patch](../../openwrt/gpon/pon-slow.patch) fits the
share to the line. A returned frame shows how long the ring takes. The share
starts at 128 frames and grows while the sender finds no room. It shrinks, to
32 at least, when that time passes 100 ms ([pon-queue.patch](../../openwrt/gpon/pon-queue.patch),
400 ms before). A frame over the share counts as
`busy`. Frames up to 160 bytes may go a quarter over it
([pon-short.patch](../../openwrt/gpon/pon-short.patch)), so a call or a name lookup gets past an
upload. The one second limit then runs from the last returned frame and no
longer from the posting of the oldest one. Before, a line below 6.3 Mbit/s
missed it whenever the share filled up, which closed the service.

A copper frame reclaims finished descriptors itself only when fewer than a
quarter of the ring is left. NAPI, the TX interrupt and the 10 ms timer do it
otherwise, outside the lock hold of each frame. `rx_over_errors` of `eth0`
counts the interrupts that report a full RX ring. The switch port has no flow
control, so such frames are lost. The hardware miss counters are not read,
because their behavior on this chip is unknown.

## Controller integration

The [native controller](../../openwrt/gpon/rtl9607c_controller.c) belongs to the DSA switch. The board and guest both register the controller and its `pon0` interface through `rtl9607c_controller_register`. Registration leaves all queues untouched. The [scheduler interface](../../openwrt/gpon/rtl9607c_controller.h) requires an exclusive lower device and a complete set of operations before the first synchronized session can start. The UF-WIFI board has no such scheduler attached. There is no userspace interface to supply these events.

The [GTC channel](../../openwrt/gpon/rtl9607c_channel.h) starts a new activation on an exclusive controller's `begin` event in O2. It takes the serial from the current `pon0` profile. Restoring or changing the serial retires that session. A controller must hold RTNL for the start and serialize the remaining events with service changes. Its monotonic clock bounds the activation timeout across O3 and O4. The timestamp of the overhead read starts the existing ten-second TO1 window. The parser arms it before staging the serial template. In automatic mode the pending O5 proposal keeps that deadline until the MAC readback and the final line check after resume. A late result retires the session without publishing O5.

On `receive`, the driver checks framing alarms, the CRC filter and the queue head around the six data words. The empty flag determines availability. A previous dequeue can leave the request level high. The controller acknowledges removal with a low level followed by a rising edge. Failure at either stage invalidates the session.

At the transition from O2 to O3, `prepare` stages the [automatic serial template](../../openwrt/gpon/rtl9607c_ploam.h) with an unassigned ID and zero delay. The controller accepts one of two ways to schedule the reply. The following two modes cannot be active together.

### Native RX and TX

The [RTL9607C RX/TX driver](../../openwrt/gpon/rtl9607c_rxtx.c) is built into the kernel. In automatic mode the board driver must use the mapped switch IRQ and supply the verified slot byte order and the line operations specified in [uf_optics](../../openwrt/gpon/rtl9607c_controller.h). The owner calls `start` with a new session number only after synchronization in O2. It must keep an independent hardware interlock active. Registration and identity edits never start the transport.

The threaded interrupt handler samples [downstream events](https://jameywine.github.io/realtek-registers/RTL9607C/register/GPON_GTC_DS_INTR_DLT/) and upstream alarms. It checks the receive filters on both sides of a FIFO read, consumes the extra CRC slot and handles up to 32 messages per pass. A phase change ends the pass. The driver stages the six words of the serial response in the [automatic PLOAM slot](https://jameywine.github.io/realtek-registers/RTL9607C/register/GPON_GTC_US_PLOAM_IND/). The MAC owns the burst timing. Request history helps correlate assignments and ranging messages. It cannot authorize a software transmission or prove delivery.

The optional [receiver](../../openwrt/gpon/rtl9607c_receiver.c) implements the `qualify` check for a board owner. The [profile](../../openwrt/gpon/rtl9607c_receiver.h) requires measured normal optical and CDR levels, enable, polarity and filter bits, the expected digital burst settings and a maximum sample duration. The owner supplies fresh reference, lock, signal, module alarm and TX inhibit feedback without I²C traffic. Supply feedback remains a separate controller check. Initialization holds TX inhibited. A running session needs the switch IRQ originally assigned to the controller.

The receiver samples the independent inputs twice. Between those observations it verifies the active lane and reset, checks the raw optical and CDR fields and current downstream alarms, compares two reads of the digital burst controls, then repeats the signal and readiness checks in reverse order. On a routed line it checks the switch interrupt polarity on both sides. It uses only non-consuming reads. A callback cannot change the startup deadline, release the hold, drop supervision or replace the IRQ during a successful check. The duration bound detects late returns. It cannot preempt a stalled read.

The [CPU tests](../../tests/driver/test_receiver.c) exercise all 128 combinations of the seven optical and CDR fields against synthetic profiles. They inject missing or invalid reads, delays and changes on either side. The [guest](../../tests/vm/guest_activation.h) also injects LOS and LOF as transient deltas while current status remains clear. Such an alarm must stop O2 through both delivery paths while preserving the pending copper link event, unless a pass found the line in order within the last 100 ms. Then it counts in `glitches` and the session goes on. LOM stops nothing, as in the factory driver. Only a new encryption key has to wait for it. The guest profile and fixture timings are synthetic. The RAM monitor does not link the receiver.

The watchdog and the IRQ thread use the same dispatcher under RTNL.
Both check all three GTC interrupt masks and the switch gate. With a
confirmed GPON latch the dispatcher acknowledges only that source and
then consumes its read-to-clear event history. A delayed thread that
finds only the LAN latch skips the history. Mask drift or an uncertain
acknowledgement stops the session. Shutdown clears only the controller's
mask bits. A watchdog pass cannot reconstruct a missing latch or replace
hardware burst timing.

The owner must enter O2 with the hardware TX inhibit asserted. The
controller checks it while waiting for overhead and before each serial
slot word. The first `hold` must preserve the inhibit while preparing O3.
Subsequent phase changes request a new hold. The controller requires
independent confirmation after each hold, before each ONU-ID or phase
update and before resume. A failed check stops the session. Software
checks cannot prevent a transient between two reads. Entry to O5 requires
another successful line check after resume. The
[register catalogue](https://jameywine.github.io/realtek-registers/RTL9607C/)
documents the fields. The board wiring and timing still need measurements.

### Switch interrupt on the UF-WIFI

The [board tree](../../openwrt/uf-wifi.dts) names the switch interrupt. The [Linux binding proposal](https://lore.landau.one/lkml/20261213174812.54542-2-adilov@disroot.org/T/) identifies GIC shared input 15 as level high. Linux assigns the IRQ number at runtime. This is the switch interrupt, separate from the optical module GPIO. The [switch IRQ driver](../../openwrt/gpon/rtl9607c_irq.c) leaves all sources unchanged at probe. In a qualified GTC session the driver enables the GPON source only after the child masks are ready, acknowledges only that source and closes the gate on shutdown. The [register catalogue](https://jameywine.github.io/realtek-registers/RTL9607C/) documents the switch interrupt block.

With fiber unplugged and one LAN connection, run `uf-gpon irq-status` on the console. The `uf-gpon irq-test` command temporarily unmasks only the link-change interrupt for up to 500 ms and verifies that the mask returns to zero. It requires an idle lane, no attached scheduler and no other interrupt owner. An already latched link event can trigger the handler. The test leaves the latch intact, so repeated passes do not count distinct cable connections. They cannot verify GPON event delivery or laser timing.

The host command `./onu-id bench` checks that the counter advances once, confirms the original mask and idle state, then exercises local Ethernet frames. It runs simulated activation if the profile has a serial. It leaves profile settings unchanged.

### Explicit grants in the guest

On `grant`, the driver checks the session, ticket, frame counter, allocation, flags, CRC and time window. Each response goes to the controller's `submit` callback. The controller must check the grant and deadline again atomically on acceptance. An uncertain completion blocks further use of that session. The [guest](../../tests/vm/fixture.c) implements these callbacks in memory. This mode rejects upstream FEC during activation.

### Authorized queue routes

The board scheduler supplies a fixed array of [routes](../../openwrt/gpon/rtl9607c_data.h) that remains valid through detach. Each route binds a T-CONT instance, GEM CTP instance, both OMCI queue pointers and traffic descriptors to a pair of SIDs and an exact VLAN policy. The selected route supplies the CAM slot and the data decoder. These two outputs cannot break a tie. The [controller](../../openwrt/gpon/rtl9607c_controller.c) refuses duplicate keys, management SIDs and invalid traffic types before attaching. It requires the existing management slot for an implicit allocation and a different slot for an extra allocation. Data GEM and Alloc-ID still come from the current OLT assignment.

A new offer outside the approved routes leaves the valid service in place. A conflicting replay of an active generation still expires it. The controller saves the selected layout with the generation and resolves it again on each service lookup. A new provisioned path must not overwrite the hardware observation of a draining generation.

A fixed route names the CTP instance that the OLT will choose, so it fits one known profile. An owner that cannot know it in advance uses the optional [provisioning layer](SERVICES.md#provisioning-from-a-plan), which replaces a single route before each offer.

The [ONU driver](../../openwrt/gpon/rtl9607c_onu.c) rejects a different register map, slot or traffic type before the first CAM access. The mandatory `read_queues` callback receives only its private context and an output buffer. It must independently read the reserved layout, epoch, revision, generation and both gate states and both engine idle indicators under RTNL. Each direction reports 0 or 1 independently. A closed gate can still have outstanding work. These indicators cover the data scheduler. The shared GMAC separately tracks pending CPU reclaim. Keep the reservation pinned until `release`.

| Stage | Required observation |
| --- | --- |
| Immediately after reservation | Exact route with RX and TX disabled and drained |
| After installation and GMAC binding | Same route, still gated and drained before reading the two CAMs |
| After checking the CAMs, RX and TX words, VLANs and GMAC rings again | Revalidate the assignment and GEM status, then require both gates closed and both engines idle immediately before publication |
| After publication, on refresh and during live checks | Same route with RX and TX enabled, both idle indicators valid under any load |
| After quiescing, before releasing table entries | Retired route with both directions disabled and drained |

A failed stop, an uncertain final read or a lost GMAC binding blocks the bank and retains the table state. An uncertain CAM operation also blocks the bank, even if the scheduler releases its reservation. A rejection before the first CAM command skips CAM removal. The [guest](../../tests/vm/tables.h) supplies three test routes and separate staged and reserved observations. The physical queue owner, gate feedback and approved service routes are still missing. No route from the guest is built into the images.

### GPON data queue adapter

The optional [scheduler adapter](../../openwrt/gpon/rtl9607c_qmap.h) implements the register
part of reservation, readback, publication, quiescence and release. Bind
one zeroed instance to the controller, its actual lower netdevice and
its switch regmap. RTNL serializes all five operations. The owner must
qualify GPON mode, exclusive data SIDs, non-destructive uncached reads,
masked writes and the effect of upstream validity on this board. The
monitor image includes no such binding.

The [register list](https://github.com/jameywine/realtek-registers/blob/8da7fc70581e0d0be1adb1dde863e67c0b48692d/reglist-rtl9607c.csv#L1114-L1115)
and [array address calculation](https://github.com/BPI-SINOVOIP/BPI-RT2/blob/main/rtk_openwrt/target/linux/realtek_bb/files-5.10/drivers/net/ethernet/realtek/rtl86900/sdk/src/hal/mac/reg.c#L704-L728)
give four seven-bit upstream selectors per word. The
[field calculation](https://github.com/BPI-SINOVOIP/BPI-RT2/blob/main/rtk_openwrt/target/linux/realtek_bb/files-5.10/drivers/net/ethernet/realtek/rtl86900/sdk/src/hal/mac/reg.c#L873-L885)
leaves the upper four bits untouched. The
[downstream map](https://github.com/jameywine/realtek-registers/blob/8da7fc70581e0d0be1adb1dde863e67c0b48692d/reglist-rtl9607c.csv#L1183)
has sixteen two-bit selectors per word. The
[GPON queue lookup](https://github.com/BPI-SINOVOIP/BPI-RT2/blob/main/rtk_openwrt/target/linux/realtek_bb/files-5.10/drivers/net/ethernet/realtek/rtl86900/sdk/src/dal/rtl9607c/dal_rtl9607c_ponmac.c#L896-L938)
uses groups of eight T-CONT slots. The adapter checks all eight
[membership words and the slot enable](https://github.com/jameywine/realtek-registers/blob/8da7fc70581e0d0be1adb1dde863e67c0b48692d/reglist-rtl9607c.csv#L1135-L1136)
and refuses ambiguous ownership or special physical queue 127. It
never rewrites the group, the global scheduling mode or a T-CONT enable.
There are three downstream queues, 0 to 2. The two-bit field could hold 3,
but the stock firmware rejects it and so does the adapter.

Supply one immutable pair of local queue numbers and inactive selector
values per approved route. Keep ownership through release. The observer
must return the independently staged OMCI mapping and generation, both
admission states and the rest state of RX and TX. The adapter
checks the selected hardware path against this observation. The two
selector registers alone cannot attest to the OMCI entities. Downstream
admission needs its own gate, from the board or from the driver's
[reader](RX-RING.md#binding-the-data-queues-to-rx2). The adapter uses
[SID validity](https://github.com/BPI-SINOVOIP/BPI-RT2/blob/main/rtk_openwrt/target/linux/realtek_bb/files-5.10/drivers/net/ethernet/realtek/rtl86900/sdk/src/dal/rtl9607c/dal_rtl9607c_ponmac.c#L7723-L7739)
for TX only under the explicit exclusive profile.

On publication, RX opens first. An expired grant or failed response
closes both gates before returning the original error. The normal
provider cleanup then verifies the stopped path without another write.
Release restores downstream then upstream, checking each intermediate
state. A lost reservation or restoration write blocks reuse until reset.
The [isolated bus](../../tests/vm/guest_qmap.h) checks packed words independently.
The [host and MIPS tests](../../tests/driver/test_qmap.c) also cover the last selector in
each word, all slots, missing readings and retirement errors. An optional
`flush` runs once per stop, after both directions are confirmed closed. A
failed flush blocks reuse, and nothing repeats it.

An owner can opt into bounded draining with `drain.poll_us` and
`drain.timeout_us`. Leave both zero for the immediate check. Otherwise
use a positive interval and a deadline strictly longer than two intervals.
The clock starts before the TX and RX close commands. They run once each.
Each subsequent observation verifies both gates closed, the original
route, its generation, the T-CONT and both selectors. An initially idle
path incurs no extra sleep. After any busy sample, both directions must be
idle twice in a row, at least one interval apart. Renewed activity resets
the count. The provider still checks again before releasing the tables.

Only valid busy bits permit waiting. A callback error (including
`-EBUSY`), a changed binding or a missed deadline blocks reuse. Waits
under RTNL require either full shutdown or sufficient time left in the
existing supervision window. They never prolong supervision. Bound the
device methods independently since the deadline cannot preempt a stalled
call. Measure both timings on the target revision. With both at zero, one
frame still on its way at the stop is enough to block reuse.

Attachment refuses a `supervision_timeout_ms` that cannot cover the drain. A
supervision pass runs every 50 ms or half the limit, plus up to two kernel
ticks. The rest of the window must be longer than `drain.timeout_us`. This is
a minimum. Add the measured time of a pass and of waiting for RTNL.
