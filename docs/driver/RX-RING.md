# Second receive ring

How ring 2 of the Ethernet engine is shared between the LAN, the fiber and management.

## Binding the data queues to RX2

The optional [RX2 owner](../../openwrt/gpon/rtl9607c_rx2.c) accepts a
[`struct uf_rx2_profile`](../../openwrt/gpon/rtl9607c_rx2.h) via `uf_rx2_attach_queues`.
Pass the qualified switch regmap and the same lower netdevice as RX2.
Leave `management`, `reserve`, `publish`, `quiesce`, `release`,
`read_queues` and `read_encryption` empty on the scheduler template.
Supply the approved route table on the template and exactly one pair
per route on the profile. The adapter checks all rows before optical
staging and keeps private copies until replacement or unbind. Routes
sharing a selector must agree on its parked value. Two T-CONT slots
in one group cannot own the same physical upstream queue.

All five device callbacks run under RTNL with the controller as context.
`claim` stages a closed data path. It can return `-EAGAIN` for contention
with no side effects. Any other failure retains the claim and blocks
reuse. The owner checks the current offer on both sides of the callback.
Use exactly one source for `read_queues`. The board can supply `observe`
for the complete sample together with `receive`, which changes only
downstream admission. Or it leaves both empty and selects the driver's
reader described below. `gem` supplies the independent engine observation
and its timestamp within the qualified `interval_ns` window.
`drop` returns the claim after confirmed restoration or a refusal before
the first selector write. A failed return, an uncertain write or a
quarantined service prevents replacement and unbind, until an unbind of
a detached line confirms the rest of the stop. Retiring an old
lease does not need a new live grant. The callback path can retire
after IRQ stop. With the driver's reader, keep RX2 and its IRQ registered
until the final observations and return of the data selectors.

The optional [data reader](../../openwrt/gpon/rtl9607c_data_feedback.h) takes a
`struct uf_data_feedback` in `data_feedback`. An earlier version needed a
GMAC word with four admission and idle bits. No source shows such a word
in this chip, so the driver now reads what the chip has.

| Direction | Admitted | At rest |
| --- | --- | --- |
| TX | The `PON_SIDVALID` bit of the stream | The bit is clear, the GMAC returned every PON data descriptor, the drain command is not busy and the stream holds no buffer page |
| RX | A flag in the LAN receive path, changed under the GMAC lock | As soon as the flag closes. A frame that arrives later is dropped and counted |

The driver reads the three TX facts while it holds the GMAC transmit lock,
so no new frame can enter between them. That needs a switch map which does
not sleep. The stop clears the valid bit first, then
[drains](../../openwrt/gpon/rtl9607c_drain.h) the physical queue once. `drain` still sets how
long to wait. A drain that stays busy, or pages that never reach zero,
block the reservation. The driver never sends a second drain.

The board only provides `stage`. It reads the reserved route, session
epoch, revision and generation independently of the offer. The method has
to work even after the service expires, through the final parked check.
The reader takes one sample between two matching staging reads.
It rejects an incomplete or changed route, a bus error or a missed
`interval_ns` deadline. The deadline bounds accepted observations. It
cannot interrupt a stalled callback. Neither source establishes GEM
encryption state.

The [guest](../../tests/vm/fixture.c) replaces the standalone scheduler callbacks
for the supply, isolation and watchdog recoveries. The console record
`queueowner=v1` covers those sessions and a pre-write abort. The
[data test](../../tests/vm/guest_data_feedback.h) changes the valid bit, the LAN flag,
the pending descriptors, the drain and the page count, while live and
after quiesce. Only a closed path at rest
can confirm the stopped generation. `datafeedback=v3` records the
results in the `--scheduler` export alongside the register history.
`queuedrain=v2` adds three stops with a slow drain, late pages and
both together followed by a brief false rest. The guest checks
elapsed time, switch ownership and CAM entries at every sample. Its
1 ms interval and 5 s deadline are synthetic test parameters only.
The board still needs its own qualified profile and four device methods.

[queue_profile.py](../../openwrt/gpon/queue_profile.py) compares a local profile, a v3 queue
cycle and a service binding. Run the [offline example](../bench/PREPARE-QUEUES.md)
before reviewing the board-specific values. The [synthetic table](../../tests/vm/queue-profile.json)
repeats each route with its active and parked selectors. The
[shared tests](../../tests/driver/test_shared.py) compile the guest declarations for PC and
MIPS and check every selected pair against that table. The guest replay
also checks the full route list before exporting measurements. None of
these records programs the device.

[olt_profile.py](../../openwrt/gpon/olt_profile.py) checks a [sanitized plan](../../openwrt/gpon/olt-profile.json)
against the OMCI sequence, the scheduler and optional OLT, ONU and WAN
observations. Follow the [offline steps](../bench/PREPARE-QUEUES.md) to compare
the [fictional service](../../openwrt/examples/olt-profile.json) with its first DHCPv4
grant. The checker reports partial MIB uploads and rejects a different
route even if both endpoints agree. It computes thresholds from the
original packet counts, bytes and nanoseconds. Use `--qemu-capture` with
the original host header and guest console to reconstruct all three
exports together in memory. The plan describes expected behavior. Only
a lab test can establish the actual registration method or service.

## Shared GMAC rings

The [GMAC overlay](../../openwrt/gpon/gmac.patch) supplies a read-only register adapter for the [ring checks](../../openwrt/gpon/rtl9607c_dma.h). While holding RTNL the controller checks address ranges, then makes two passes over eight fields. Each pass compares the following stable settings with the running driver's DMA allocations and descriptor format.

| Register | Required setting in the pinned driver |
| --- | --- |
| IO_CMD, IO_CMD1 | Short descriptors, RX and TX running, Apollo format and confirmation of RX ring 1 as described below |
| CMD, CPUTAGCR | In-band DSA tags preserved, hardware RX tag extraction off |
| RXFDP, TXFDP1 | Exact RX and TX descriptor bases |
| RXCDO_AND_SIZE, RXCPU_DES_NUM | Both split encodings of the RX descriptor count minus one |

Moving offsets, poll bits and flow-control settings are outside these masks. A failed read or changed setting blocks use by the PON controller. Checks run at attachment, reservation, service setup and supervision, including both sides of the management ACK. The ring 2 enable bit has its own check against the management owner's record.

The [UF-WIFI bench reading](../bench/RESULTS.md#gmac-ram-diagnostic-0ddbf304) failed the original ring 1 check in all 12 samples. The [startup trace](../bench/RESULTS.md#gmac-startup-trace-626c8dc3) showed IO_CMD1 bit 16 reading zero immediately after the driver requested it, before RX and TX started. A [third RAM test](../bench/RESULTS.md#gmac-ring-1-reception-6c38ae90) observed ring 1 delivering LAN1 frames with bit 16 still zero.

The [Ethernet owner](../../openwrt/gpon/gmac-owner.patch) writes `32010000` as before. Before reporting carrier, it checks both command writes, reads back the short descriptor format and the RX and TX enable bits in IO_CMD, and checks the interrupt unmask operations. A failure returns the error to the caller and runs the same stop and DMA checks as a normal close.

On the UF-WIFI the driver also reads IO_CMD1 on both sides of RX/TX start. To qualify the PON path, both reads must succeed and agree under mask `723f0000`. A failed read, a transition or an unknown initial value leaves the PON path unavailable until a new Ethernet open.

| Initial readings | Requirement for this Ethernet open |
| --- | --- |
| Both `32010000` | Bit 16 must stay set. The existing format and ring checks apply. |
| Both `32000000` | The driver waits for a completed ring 1 packet handed to the LAN stack. The format, multi-ring bit, zero bit 16 and unused rings 3 through 6 must keep matching under mask `723d0000`. |

NAPI counts LAN frames only after validation, buffer replacement and delivery to the stack. A packet claimed by the PON path cannot qualify the ring. The driver clears confirmation after stopping NAPI. On close it checks both command words and both interrupt masks even without RX2. An error or nonzero read retains the TX and RX1 mappings. A later open retries the stop before reusing any descriptor. An RX2 claim left after four zero readings keeps only RX2 reserved. The [stop test](../../tests/driver/test_gmac_stop.c) covers normal close and reopen, not platform removal or a loss of power. Until confirmation the shared comparison returns `-EAGAIN` and the management gate stays closed. When enabling RX2 on this board, the gate includes the RX1 request in the masked write so that reading bit 16 as zero cannot withdraw it.

### RX1 management frames

In [build 5854ce38](../bench/RESULTS.md#luci-update-to-5854ce38) the OMCI and PON RX1 counters advanced in the same sample while RX2 stayed quiet. This suggests checking for in-band management traffic on RX1. The counters cannot identify a frame. [ITU-T G.988, clause 11.2](https://www.itu.int/epublications/ar/publication/itu-t-g-988-2022-11-onu-management-and-control-interface-omci-specification/en) describes the baseline message format. The internal queue and switch tag layout are hardware specific.

Build `a7db3d12` adds an [RX1 check](../../openwrt/gpon/rtl9607c_dma.h) after the supervised RX2 opening on a GMAC with no bit readback. The controller marks completed slots stale before publishing each new assignment under the GMAC lock. A candidate needs confirmed RX1 reception, a fresh CPU-owned descriptor with matching length and end-of-ring flag, and a PON tag. The [controller](../../openwrt/gpon/rtl9607c_controller.c) checks the live session, revision, stream, management port and supervision before inspecting the tag fields. A management trap never enters the LAN.

When the RX2 enable bit has no readback, the OMCC opening log records `RX1 armed` if the driver installed the RX1 handler for this assignment. `RX1 unavailable` means it could not install that handler. Both states leave RX2 under supervision. The [joined driver test](../../tests/driver/test_joined.c) checks the binding with missing RX2 storage, unconfirmed RX1, a stale epoch and a current assignment.

For a baseline request the driver accepts 48 bytes plus the eight-byte switch tag, with or without Ethernet padding. For short RX1 descriptors of 56 or 60 bytes it synchronizes the mapped buffer, inspects the PON trap and returns the buffer to DMA. These descriptors never reach the LAN. The controller checks the full OMCI integrity field even when the GMAC adds four trailing bytes.

The log records the highest stage reached in the current binding. `size` includes the eight-byte switch tag and excludes the four GMAC bytes when present. Multiple frames can produce one entry. A missing entry does not prove the queue is empty.

| `GPON RX1 stage` | Observation |
| --- | --- |
| 1 | The frame came from the PON port but the reason was not 229. |
| 2 | The reason matched and the stream ID differed from 127. |
| 3 | The stream matched but the tagged size failed validation. Baseline accepts 56, 60, 64 or 68 bytes. Extended uses the declared content length and allows the same 60, 64 or 68 byte padding sizes. |
| 4 | The request header, format capability or baseline trailer failed validation, or the driver could not allocate temporary storage. |
| 5 | The CRC over the OMCI message did not match the full integrity field. |
| 6 | The queue refused the copy. |
| 7 | The queue accepted the request. Check `onu_dma` for completed replies. |

### RX2 management frames

`GPON RX2 stage` records the highest stage for a fresh completion. Here `size` is the descriptor length, including any GMAC tail. RX2 carries the tag in separate descriptor words. Old assignments and pre-open completions cannot qualify the queue.

| Stage | Observation |
| --- | --- |
| 1 | The descriptor indicated an incomplete frame or a hardware receive error. |
| 2 | The CPU tag, reason, source port or stream did not match the management route. |
| 3 | The buffer size, frame length or declared content length was invalid. |
| 4 | The device format was unsupported or the message was not an OLT request. |
| 5 | The baseline trailer or the integrity field was invalid. |
| 6 | The queue could not accept the frame. A held descriptor may progress later. |
| 7 | The queue accepted the request. Check `onu_dma` for completed replies. |

The [duplex test](../../tests/driver/test_omcc_duplex.c) checks all four tagged baseline sizes and 18 invalid or stale RX1 cases on the host and emulated MIPS. It provisions a T-CONT, GEM port, bridge and VLAN, then resets the MIB. Every request is repeated through the other queue. Extended messages require a GMAC that supports variable-length replies. The real tag, size and delivery path still need verification on the line.

### RX2 readback

The [diagnostic build](../bench/RESULTS.md#luci-update-to-044c34b6) reported a clear bit 17 on ten consecutive openings. A GMAC that reports bit 16 set must still report bit 17 set after the RX2 command. On a GMAC that proved RX1 reception with bit 16 clear, the [gate](../../openwrt/gpon/rtl9607c_rx_gate.h) reads IO_CMD1 twice after the first successful command. Under mask `723f0000` both readings must be `32020000` or both must be `32000000`. The observed mode must persist until a full GMAC stop.

With both bits clear, [build 0738625d](../bench/RESULTS.md#luci-update-to-0738625d) separates enabling the empty queue from sending a reply. After the ACK, the gate checks the descriptor layout, available space, current owner, routes, supervision and interrupt mask. The [duplex adapter](../../openwrt/gpon/rtl9607c_rx2.c) verifies the empty upstream stream before and after opening it. It returns without waiting for an inbound packet. This leaves the controller free to process further GPON signalling.

At cutover, the [controller](../../openwrt/gpon/rtl9607c_controller.c) marks every previously completed descriptor stale. It sets `awaiting_rx` before enabling NAPI. Only a fresh completion that passes the mapping, frame, tag, SID, GEM, epoch and revision checks and enters the queue can clear that flag. This same request goes to the OMCI parser. A software copy cannot satisfy the check. The GMAC verifies that the queue is accepting, reception is confirmed and a reply is pending before posting a descriptor. The usual packet integrity, line and service checks still apply. An empty ring leaves the controller waiting, with the normal supervision and interrupt recovery active.

The [ring test](../../tests/driver/test_rx_ring.c) exercises both gates, lost writes and expired supervision. The [duplex test](../../tests/driver/test_omcc_duplex.c) follows the first valid request through the actual parser, reply queue and simulated completion. It includes arrivals on either side of the former 250 ms limit and rejects stale descriptors, invalid metadata, a corrupt message and expired supervision.

For an explicit diagnostic, `uf-gpon gmac` reads the single `uf_gmac_rings` network attribute. This requires CAP_NET_ADMIN. The [reading](../bench/READINGS.md#shared-gmac-rings) names the first field that failed and gives the masked values unless the field is a DMA address. The reservation and diagnostic use the same comparison. The [guest faults](../../tests/vm/guest_shared.h) use simulated registers. The [host and MIPS test](../../tests/driver/test_rings.py) checks [each bit and the diagnostic](../../tests/driver/test_shared.c) with the pinned driver's constants and the same adapter over a RAM array.

The [management ring harness](../../tests/driver/test_omcc_ring.c) extracts the controller functions from the source that matches the compiled overlay. On both CPUs it injects a late completion at each slot of every supported ring size, checks individual readback bits and confirms that device ownership, poller activity or a failed fence prevents reclamation. It verifies the descriptor and buffer contents before and after a successful fence. The memory barrier hooks model ordering points only. Physical ordering and coherence still require tests on the board.

The same runner checks the [MIPS I²C predicate](../../tests/driver/test_optical_route.c) with synthetic device properties and the [logical profile transfer](../../tests/driver/test_profile.c) with four synthetic banks. The Linux guest exercises actual client and adapter references using a virtual bus.

## What ring 2 and the OMCC need from the chip

[rtl9607c_queues.h](../../openwrt/gpon/rtl9607c_queues.h) holds every known value for ring 2,
its interrupt and steering, OMCI frames and the PON transmit scheduler. The
driver and the virtual device both use it. Each value has one label.

| Label | Meaning |
| --- | --- |
| STOCK | Read in the kernel or the OMCI program of stock firmware v4.0.4 |
| SDK | Only in the public Realtek code for a sister board |
| GUESS | A deduction that no source states |

The startup trace covers the shared settings before ring 2 opens. The ring 2
layout, interrupt delivery and priority routing still need hardware tests.
The driver requires the following conditions before starting ring 2 and the OMCC.

| Condition | What the driver checks | Label |
| --- | --- | --- |
| Descriptor format and ring 1 | IO_CMD1 (0x1438) bits 29 and 28 set, bit 30 clear, ring 1 confirmed for the current open | STOCK and [bench readings](#shared-gmac-rings) |
| More than one ring | IO_CMD1 bit 25 set | STOCK |
| One interrupt bit per ring | CONFIG (0x4c) bit 24 set | STOCK |
| Ring 2 enable | IO_CMD1 bit 17 stays set after the request, or the [RX2 readback](#rx2-readback) checks pass | STOCK command, board-specific checks |
| Ring 2 interrupt | IMR0 (0xd0) bit 1 and ISR1 (0xd8) bit 1 | STOCK |
| Ring layout | Base 0x1390, size-1 at 0x1394, CPU number count-1 at 0x1398, thresholds `0x00100030` at 0x139c | STOCK |
| Priority map | Seven words from 0x1370, all with the same value | STOCK, roles unknown |
| OMCI on ring 2 | Map `0x21111111`, which sends priority 7 to ring 2. Stock uses ring 6 | GUESS |
| OMCI frame | Reason 229 in bits 28 to 21 of the second word | STOCK |
| OMCC stream | SID 127, T-CONT 31, local queue 24, physical queue 120, downstream queue 2 | STOCK |
| Stream admitted | `PON_SIDVALID` bit of the SID | STOCK |
| Stream at rest | Valid bit clear, descriptors returned, drain not busy, zero pages | Registers STOCK, meaning of zero pages GUESS |

Any frame with priority 7 lands in ring 2, including one from a LAN port. The
reason check drops it. The stock ring has 256 buffers of 1,600 bytes with an
offset of 2, and those are the values to give to `uf_rx2_acquire`.

These behaviors rest on deduction, and only a board can confirm them.

- Setting bit 17 while the GMAC already runs starts ring 2 without disturbing
  the LAN. Stock sets all rings before it starts the engine.
- The driver never clears bit 17 alone, because no source says when the ring
  would stop. Ring 2 keeps running until the full GMAC stop.
- The CPU number stays at count-1. Stock moves it with every returned
  descriptor and also enables flow control. A fixed number could assert flow
  control near the end of the ring.
- After the interrupt split, LAN events may appear in ISR1 bit 0. The optional
  GMAC handles both places.
- Baseline bytes 44 to 47 must contain the calculated CRC. Whether this
  chip delivers those bytes intact on both paths still needs measurement.
- Zero pages in use means that the stream has sent or lost its last frame. The
  driver waits up to 20 ms for that on the OMCC. That limit is our own.
- Frames that complete before the new session opens are dropped. The OLT may
  have to repeat its first request.

**Open question: the CPU tag.** The two uses of GMAC0 seem to need opposite
settings of CPUTAGCR (0x48). The LAN uses an in-band tag, OpenWrt writes 0
there, and the [ring check](#shared-gmac-rings) requires bit 31 to be clear.
The OMCI reason sits in the descriptor, and stock gets it there with
CPUTAGCR `0x9022ff04` (bit 31 set) and CONFIG bits 23 and 22 set. Nothing
we have shows how OMCI arrives with bit 31 clear. The driver keeps the current
check and does not change these settings.

One measurement decides it. On a board that receives OMCI, leave CPUTAGCR at
0 and CONFIG bits 23 and 22 clear, and look at one priority 7 frame in ring 2.
Record its second and third descriptor words and whether the message starts at
offset 0 of the frame.

| Result | What follows |
| --- | --- |
| Reason 229 in the second word and the message at offset 0 | The current setup works. Keep the check |
| No reason, and a tag before the message | GMAC0 needs one mode for both. Stock proves only the sideband mode, so the LAN would have to move to it |
| No frame in ring 2 | Says nothing about the tag. Check the priority map first |

Repeat the capture with the stock settings, and ping over the LAN during it.
That shows whether the in-band LAN tag survives them.

## GMAC RX2 ownership

The optional [RX2 owner](../../openwrt/gpon/rtl9607c_rx2.c) binds these operations to the
GMAC platform device. Build it once for all controllers sharing a driver.
It has no probe hook. Only the fiber image links it. See the
[interface](../../openwrt/gpon/rtl9607c_rx2.h) and [virtual owner](../../tests/vm/guest_rx2.h).

The ring memory belongs to the GMAC. It allocates once, on the first
`uf_rx2_acquire`, and keeps the memory until the device goes away. Between two
sessions the [worker](../../openwrt/gpon/rtl9607c_dma.h) drops completed frames every 10 ms, up
to 64 per pass, so that a full ring 2 cannot hold up the LAN. The ring only
goes out of service after a confirmed full stop. Without that confirmation the
memory is leaked with a kernel warning. It is never freed under a ring that
could still write.

A descriptor whose address or end marker changed stops the worker and keeps
the ring out of service until the next GMAC stop. If bit 17 was observed set,
a later loss of that bit closes the session. When bit 17 always reads zero,
that bit alone cannot detect a reset.

The guest's `--gmac` export has the counters of the same run. Version 9 has
`txstream` and `rxkept` in place of the status bits of older guests, plus new
versions of the rows that changed with them. Versions 1 through 8 remain
readable with their original capture headers.

1. Reserve the management classifier, the dedicated ring and its interrupt
   cause. Take the masks, the map and the route from
   [rtl9607c_queues.h](../../openwrt/gpon/rtl9607c_queues.h) and confirm them on the board
   revision. Keep these objects stable until release.
2. Under RTNL, with the conduit up and its IRQ requested, call
   `uf_rx2_acquire` with a zeroed binding and source, the verified gate
   and IRQ route, and the intended count, stride, shift and format in
   `struct uf_rx2_format`. The GMAC supplies both DMA addresses.
   The first allocation follows the checks of the shared rings and
   masked interrupt. A second pass checks overlap with the new buffers.
   If a later check fails, the GMAC keeps the fixed allocation and the
   caller receives no claim. Retry with the same layout. For previously
   prepared storage, `uf_rx2_bind` performs the checks without allocating.
   The [GMAC allocation record](../../openwrt/gpon/rtl9607c_gmac_rx.h) survives unbind and
   rejects replaced pointers or geometry before reading memory, even if
   the substitution predates the first successful claim.
   The adapter looks up platform IRQ 0, its IRQ data and the named
   32-bit regmap on the DMA parent. The separately compiled
   [GMAC owner overlay](../../openwrt/gpon/gmac-owner.patch) publishes a registration after
   request_irq succeeds. At stop it gives RX2 one opportunity to release
   the claim before revoking that registration under the poller lock and
   stopping hardware. The [RX2 reference](../../openwrt/gpon/rtl9607c_gmac_irq.h)
   binds the original port, IRQ and registration sequence.
   The driver must keep its handler installed throughout ownership.
   A new handler at the same Linux IRQ cannot restore the old reference.
   Sequence exhaustion permanently disables new RX2 reservations for
   this GMAC instance. Ethernet can still use its own interrupt.
3. Bind the status client and RX2 to the same controller. Supply the
   verified SID, T-CONT slot, receive reason, RX and TX timeouts and
   the upstream stream in `struct uf_rx2_service`. Leave
   `scheduler.management` empty. Use `uf_rx2_attach_queues` for the integrated
   data path or call `uf_rx2_attach` with an external scheduler for each new
   attachment under RTNL. It constructs the management operations,
   checks the shared rings and the unowned RX2, then calls
   `uf_status_attach` with the claimed conduit. The original scheduler
   is unchanged. A successful attachment still requires a separate start.
   The adapter opens RX with the interrupt masked, checks the reserved
   upstream stream and enables TX. Only supervised O5 provisioning with
   a current service revision can admit frames. A TX error rolls back
   the opening before the controller arms the interrupt.
4. Detach the controller before `uf_rx2_unbind` and before stopping the
   GMAC. The automatic provider disconnects at `NETDEV_GOING_DOWN`.
   The optional GMAC calls `uf_rx2_before_stop` from `ndo_stop` with RTNL
   held and the poller lock released. It looks up the exact port and
   registration. An already released or LAN-only port has no work.
   An active controller, a data binding or remaining PON TX mappings
   prevent release. Unbind rechecks the closed and masked state and pending
   causes around IRQ synchronization. The original allocation must
   still match, even when a replacement has identical geometry. On failure
   retain the allocation, binding and all callback storage. A ring that never
   ran must hold only zeros before binding, attaching or unbinding. A running
   ring must still have its own addresses and end marker. This check runs
   outside the poller spinlock and never clears memory. A second
   controller cannot claim the same device until a successful release.

The [GMAC owner overlay](../../openwrt/gpon/gmac-owner.patch) also prepares the shared part for
ring 2. At open it sets the interrupt split and the seven map words before
the engines start, and it adds the multi-ring bit to the first IO_CMD1 write.
It leaves ring 2 itself off. Its handler also serves LAN events in ISR1 bit 0.
At stop it follows the stock order. It clears both command words and both
masks, clears both latches, lets the handlers finish and waits 10 µs. Then it
reads the four words back, and only zeros return the ring. Only the
fiber image applies this overlay and changes these registers.

The optional GMAC still revokes the IRQ and stops its hardware on error.
There is no delayed release on a later registration. Keep the original
controller, callbacks and storage alive on uncertain shutdown. A successful
automatic unbind clears the caller's RX2 binding, restores the original
gate profile and leaves the allocation with the GMAC. The status client
has a separate lifetime. Acquire RX2 again after reopen with a fresh
profile. The build links the GMAC overlay and the board adapters in
`work/uf-wifi-build/board-check.o` outside the image.

The [upstream controls](../../openwrt/gpon/rtl9607c_omcc_gate.h) operate on the dedicated
OMCC stream under RTNL outside the two GMAC spinlocks. Choose exactly
one form in `struct uf_rx2_service`. The board can provide `tx.set` and
`tx.sense`, and optionally `tx.flush`, with `upstream` unset. They must leave
copper and data streams untouched, and `tx.sense` must report admission and
rest as two values of 0 or 1. Or leave all three unset and supply a
[`struct uf_omcc_sid`](../../openwrt/gpon/rtl9607c_qmap.h) in `upstream`. The driver then uses the
registers of the chip.

| Step | With `upstream` |
| --- | --- |
| Admitted | The `PON_SIDVALID` bit of the SID, read back on its own |
| Close | Clear the bit. No reply can be posted any more |
| Drain | [One drain command](../../openwrt/gpon/rtl9607c_drain.h) for the physical queue, up to 10,000 polls |
| At rest | Every OMCI descriptor returned, drain not busy and zero pages, all read under the GMAC transmit lock |
| Limit | 20 ms after the drain. Then the stream stays closing, the RX side still closes, and nothing can be opened or released |

A live stream reports only that it is admitted, without the page command. An
earlier version read a tagged status word instead. No source shows one in this
chip. An unconfirmed shutdown prevents another activation or release.

Use `UF_OMCC_SID_EXCLUSIVE` only after confirming the switch map, the
exclusive OMCC SID, the T-CONT slot, its local queue and the behavior
of masked writes to the packed validity word on this revision. Keep
the queue assignment and selector reserved through unbind. Preparation
requires a closed stream at rest and pins these parameters. Opening checks the
eight slots in the group, the selector and the target bit before and
after the command. The integrated data profile cannot reuse this
physical upstream queue. An external scheduler must enforce the same
exclusion. Closing targets the reserved bit even after assignment loss.
A clear valid bit alone does not confirm that the stream has stopped.

The isolated guest uses SID 64 with neighboring data SIDs 87 and 88.
`--scheduler` exports `queues=v5` for this guest, with `sidgate=v3`,
`omcctx=v2`, `datafeedback=v3` and `queuedrain=v2`. Each older guest keeps its
own version: `queues=v4` with the first drain test, `v3` with the data engine
test alone, `v2` with only the management test and `v1` without it.
The data command count includes a simulated dropped write.

In the optical halt callback, assert the independent physical inhibit
first and call `uf_rx2_halt` before returning. Keep the inhibit and the
binding on failure. Never skip power removal. After an ambiguous TX close,
another call to `uf_rx2_halt` only samples TX until two observations agree
on closed and at rest. It never repeats the drain. It still closes RX.
Software must leave late TX mappings with the GMAC until reclaim. The
[test](../../tests/driver/test_omcc_gate.c) exercises these transitions on the host and on
emulated MIPS. No physical TX control is selected here.

`uf_rx2_management` builds seven RX operations and the coordinated gate from
the ring and service. It leaves the output untouched on failure. The
four IRQ operations use the controller's entry in an XArray, with the
poller lock held and local interrupts disabled. An RCU read section
protects the entry through the register access. Publication, readback
and fencing run under RTNL, outside that read section. A successful
unbind removes the entry and waits for readers before clearing the
binding. A failed unbind retains it. No callback looks up a device by
name, takes RTNL from an IRQ or chooses an alternative controller.

A running ring latches an event for every dropped frame, also with no
session. Binding, attaching and releasing accept that event and leave it
alone. The first rearm of the next session acknowledges it. A pending event on
a ring that never ran is still refused, because it belongs to somebody else.

The [optional ring 2 adapter](../../openwrt/gpon/rtl9607c_rx_ring.h) implements
`rx_publish` and `rx_readback` for the second ring.
The [MIPS check](../../tests/driver/test_rx_ring.c) pins the offsets and ROK2 interrupt
enable to the GMAC header.

Publication runs once per GMAC start. It requires a ring that is off, a
detached poller and a masked source without pending events. It verifies the
armed descriptors, writes the size, CPU number and threshold fields, issues a
DMA write barrier and then writes the base. It checks the ring and the
interrupt around every write, and the current descriptor must still be zero. A
failed write may have landed. No rollback is attempted before a fresh fence. A
live read permits the current descriptor to advance.
The [guest](../../tests/vm/guest_rx_ring.h) models separate registers and injects
errors at every access, including both independent post-publication
readbacks.

The [optional admission adapter](../../openwrt/gpon/rtl9607c_rx_gate.h) sets the ring 2
enable in IO_CMD1 and nothing else. It needs multi-ring mode, the interrupt
split and the priority map to be in place, and it never writes them itself. A
candidate must specify the complete priority map, the ring 2 selector and the
exact set of priority levels reserved for management. The adapter checks that
the remaining levels use other selectors.

After the post-ACK checks, opening requires the same controller, epoch,
armed descriptors, attached NAPI poller and a masked source. Under the poller
lock the adapter checks the session, the disarmed poller, the IRQ source, the
ring layout, the mode and the map before scanning descriptors and
again before opening. RTNL serializes grants across the scan, which
runs with the poller lock released. The first opening sets the enable bit and
checks the [readback mode](#rx2-readback) and the map. Later openings keep
the same mode and do not rewrite IO_CMD1.

From the write on, the driver treats the ring as running, whatever the write
reported. On hardware with confirmed RX1 reception and bit 16 clear, a zero
readback cannot prove a stop. The driver retains the memory until a full
GMAC stop, even on timeout. Closing never
writes a register, so it cannot fail to revoke admission. It still reports an
error if the enable bit disagrees with the driver's record, and that prevents
reopening. Closing does not depend on the priority map and must precede the
fence. The board still owns classification, TX gating
and hardware interlocks. The [guest](../../tests/vm/guest_rx_gate.h) checks the
unrelated bits and tests changes to the live priority map.

The [optional IRQ adapter](../../openwrt/gpon/rtl9607c_rx_irq.h) implements the first three
operations and supplies the mask readback for the fourth. The owner must
establish exclusive control of the queue, keep its GMAC and IRQ alive
and exclude resets before binding a zeroed source. The 32-bit uncached
regmap must serialize updates with all other users. Binding validates the
device, map name, stride, value size and non-sleeping access. It samples
the mask on both sides of a pending read without consuming the event.

The enable must select a single ROK2–ROK6 bit of IMR0. ROK1 stays with
copper. The ISR1 bit must be disjoint from the other owners' reserved events.
For ring 2 both are bit 1. The caller still has to pass them.
The owner must confirm active-high enable, non-destructive reads and
write-one-to-clear behavior for this revision. Only the sampled bit goes
into the acknowledgment write. A subsequent read flushes that write
without retrying it, even if a second event has already arrived.

For `rx_fenced`, call `uf_rx_source_fence` under RTNL after NAPI removal.
Supply the registered GMAC IRQ. IRQ handlers must be able to finish
without taking RTNL. The adapter checks the detached poller and the mask
before and after `synchronize_irq`. It drops
the spinlock across the wait and leaves a pending event untouched. This stops
the CPU side only. The ring may keep receiving into its own memory, which is
why nothing frees that memory here.

The [MIPS build](../../openwrt/build.sh) checks the register definitions against
the pinned driver and compiles the adapter separately. The [guest](../../tests/vm/guest_rx_irq.h) uses synthetic register
contents with different enable and event positions. The [host and MIPS
test](../../tests/driver/test_rx_irq.c) also exercises faults on both sides of the IRQ wait.

Each state field must be written as 0 or 1. The controller initializes
both to an invalid value. A failed or partial sample prevents the
transition. During a live grant the mask must follow the NAPI slot. The mask is checked before acknowledging an
event and after rearming. On full shutdown the controller stops queue
admission, masks the source and prevents rearming under the poller lock.
It drops the lock and calls the optical halt and power checks even if
the mask readback failed. Only then does it wait for NAPI and remove
the poller. Withdrawing just a management grant keeps optical power on.
Both paths keep the ring bound until the controller
confirms gate closure and the fence.

The ISR masks and acknowledges an owned event before scheduling NAPI. A
full budget requests another pass. On a full software queue the poller
leaves the source masked and retains the completed descriptor and its
service revision. The first dequeue schedules it again after processing
the request, outside the queue lock. When provisioning changes, the
controller marks every CPU-owned slot visible during the ring scan, even
beyond an incomplete descriptor. A second bitmap identifies completions
present when the OMCC opened. Those frames are always discarded, even
after another revision on the same GEM. Both bitmaps stay in CPU memory.
NAPI clears each mark as it validates, wipes and recycles the slot. A completion
still owned by the device when its slot is sampled cannot be dated by
software. The board owner must verify the cutover on the
physical ring. The driver rechecks the revision of each CPU copy and
clears each consumed buffer before returning ownership.

The periodic watchdog can recover a completion when no IRQ arrived. After
checking the optical state, frame progress, switch, RX layout and service
routes it checks the head of an armed ring. A completed descriptor goes
through normal NAPI scheduling. Only a latched management event is
acknowledged. A full queue stays masked until space becomes available.

After an empty poll the controller unmasks the source and checks both the
latch and the next descriptor. A completion racing the unmask is polled
even if the device did not latch an interrupt. Repeated empty replays or
a bus error stop the session through the RTNL worker. Shutdown disables
dispatch under the same lock, drains and removes the poller, then requires
the fence before releasing the binding. The
Linux guest runs the same registers on a simulated GMAC interrupt.

On automatic session loss the controller withdraws Ethernet, clears the
in-memory activation, allocations, MIB, retry history and service VLANs,
and reports a fault in O1. It retains the epoch, generation floor and
last TX cookie to reject late work. A new attachment still requires
independent optical qualification. The guest models a successful reset
of its own management CAM and interrupt latch. The board's reset and
table retention behavior require measurement.

The TX ring stores the skb, DMA mapping, generation and completion cookie in CPU
memory. A zero cookie selects Ethernet and requires both routing words
to be clear. A nonzero cookie requires a validated management route and
a 48-byte baseline frame or a length-checked extended frame on a capable
binding. The driver maps the buffer and publishes OWN last.
Reclaim stops at the first device-owned slot and unmaps using the saved
address, even if the descriptor address changed. A full ring leaves one
slot empty. Only a stopped engine with callbacks fenced can discard the
ring. The [GMAC overlay](../../openwrt/gpon/gmac.patch) now implements management TX on the
same physical ring as Ethernet. Only Ethernet is active on the UF-WIFI.
There is no board scheduler to certify the framing or open the stream.

For PON data and OMCI only, the owner must qualify a TX mode that preserves the command and routing words when returning OWN. After the DMA read barrier, reclaim compares the address, segment and end flags, length, CRC mode and all three routing words against CPU state. A mismatch rejects the completion. Data records a fault and a discard and blocks further submissions on that binding. An active management completion reports failure to the controller. A revoked slot cannot notify a new owner. The copper path retains its existing checks. The physical writeback format is still unknown.

Before processing a management request and before submitting a reply, the controller checks the shared registers, reservation and pending replies. It holds the GMAC lock and then the queue lock in completion order. A CPU-only index maps the last eight controller cookies to their occupied positions. The audit checks count, order, epoch, SID, GEM, cookie and buffer length without dereferencing the DMA payload. It also runs during supervision. The [host and MIPS tests](../../tests/driver/test_omcc_tx.c) exercise wrap at every tail position with zero to eight replies, including the last possible 64-bit cookie.

Ethernet slots with a nonzero generation belong to the PON. The generation
is never put on the wire. The binding is installed before publication.
Under the GMAC TX lock the driver checks the owner, generation, service,
exact SID tag and customer VLAN. It rechecks liveness after mapping.
Unbind revokes the callback before teardown. A retired slot keeps the
mapping without retaining a pointer to its old owner. One reclaim pass
samples the clock and the service once for all its PON slots. Finished
frames are freed after the lock is released. Neither management
nor a replacement data grant can bind over outstanding data slots.

The scheduler must specify `data_timeout_ms` for the interval from posting
to reclaim. Only the guest supplies a test value. The oldest PON descriptor
has the earliest deadline even when copper traffic precedes it on the ring.
Posting, reclaim and service verification check this deadline. Expiry,
an altered completion address or a failed TX command blocks further
submissions from that generation. Reclamation still requires OWN to clear
or a fenced engine stop. The driver counts these events separately from
LAN and OMCI traffic. A valid descriptor return cannot prove delivery.

Before programming the new management mapping or acknowledging
Configure_Port-ID, the controller calls `rtl9607c_gmac_reserve` while
the stream is closed. The management TX device must be the attached
conduit. The GMAC checks its netdev operations before accessing private
data. A shared ring must have eight free descriptors. With the binding
active, the Ethernet stop and wake checks leave room for every outstanding
software slot that has yet to post. An OMCI completion makes space for
another OMCI reply even when Ethernet is waiting. Each post checks the
controller, epoch, SID, GEM and increasing cookie against the binding.
`rtl9607c_gmac_submit` allocates and copies the reply outside the lock.
Under the Ethernet TX lock it rechecks the link and controller health
before publishing the descriptor. All producers use the same timer
and TX poll command, a direct write of the running command word. The stop
path clears that word under the TX lock before halting the engines, so a
late producer gets `-ENETDOWN` and cannot start them again. If this command fails, the descriptor stays posted
and the controller stops the session without retrying.

The owner serializes binding, posting and completion with the TX lock.
Reclaim invokes `complete_omcc` under that lock after unmapping. The
callback may take the controller queue lock. The controller drops that
lock before invoking the owner. On session loss the owner must inhibit
the physical route. The controller then calls `rtl9607c_gmac_release`
to detach the callback. The automatic scheduler also detaches at
`NETDEV_GOING_DOWN`, before the GMAC cancels pending frames. Unbind returns
`-EINPROGRESS` if old descriptors still need reclaim. Their mappings
remain valid until the device releases them, and the ring refuses a new
binding in the meantime. Ethernet can continue. Detaching the callback
alone cannot stop physical DMA or inhibit the transmitter.

The [virtual device](../../tests/vm/guest_dma.h) uses eight coherent RX buffers of
2,048 bytes with a two-byte test offset and streaming TX mappings. A synthetic producer supplies
RX data and returns ownership of TX slots. The test interleaves eight
OMCI replies and seven LAN frames in a 16-entry ring. It verifies that a
ninth reply waits, checks every payload after unmapping and retires a
late reply between LAN submissions at shutdown. The guest also checks all 4,096 raw 12-bit RX
lengths, a changed DMA address and a completion behind a busy slot.
There is no physical descriptor fetch in this test. The management
channel, RX alignment and FCS handling still need validation on the board.

The controller has two eight-slot software queues for OMCC. An extended
request larger than the inline buffer gets its own bounded copy. Drain and
shutdown both clear and free it. A
NAPI producer can call `enqueue_omcc` after validating a completed hardware
descriptor and synchronizing its buffer. The driver copies the frame and its
metadata under a spinlock. The first pending entry schedules a kernel worker. It processes up to eight
frames per pass through `drain_omcc` under RTNL. If the lock is busy, the
worker retries after one tick so that detachment can cancel it without
waiting for RTNL. A full RX queue reports `-ENOSPC` to the poller. A full TX queue
leaves the oldest RX entry pending until a completion makes room and
reschedules the worker. The VM test releases RTNL and waits for the ninth
reply without manually draining the pending request.

A Set can change the data service while the other priority has a request
in the software queue or a completed RX2 descriptor. On the same open OMCC,
Get, Get Next, Get All Alarms, MIB Upload and their continuations retain
their deadlines and use the parser's usual MIB and snapshot checks. RX2 can
also queue a request during the Set itself, before the worker publishes the
new revision. The worker rechecks the session, revision, SID and GEM after
dequeue and counts each `-ESTALE` rejection. Disconnecting the OMCC clears
the queue even if the next assignment uses the same GEM.

For a delayed write, RX2 consults the transaction identifiers saved at the
revision change. Under RTNL, the worker checks the current cached response
again immediately before dispatch. A matching transaction gets that same
response without another write. A new write or one whose response has been
replaced stays at the old revision and is refused. The
[duplex test](../../tests/driver/test_omcc_duplex.c) exercises both priority
levels, cache eviction, a stalled descriptor and reuse of a management port.

The owner supplies a positive `rx_timeout_ms`. RX uses monotonic deadlines
starting at admission, first backpressure or watchdog detection, whichever
comes first. Retrying the same held descriptor and moving it into the CPU
queue preserve its deadline. Expiration of a held or queued request latches
a channel failure. The delayed worker or watchdog fences the session.
The guest's long timeout is a test setting. Physical limits require timing
measurements on the board.

Each TX submission carries a 64-bit cookie. The queue owner copies the
reply before returning and calls `complete_omcc` in posting order, including
from NAPI or hard IRQ. An IRQ-safe spinlock protects slot retirement. A
completion can arrive before submit returns. Duplicate, stale and out-of-order
cookies cannot retire another frame. The queue owner must supply a positive
`completion_timeout_ms` based on its hardware contract. Each slot receives a
monotonic deadline at posting. The first failure or late completion is latched
until the route is fenced. RX admission checks the oldest TX deadline under
the same lock before copying a new request. An expired slot rejects the
request and schedules teardown even if no completion interrupt arrives.
The worker takes RTNL to stop the session. The
existing watchdog checks the oldest pending deadline even in the absence of
traffic. Its polling interval and RTNL contention can delay cleanup.
The guest's five-minute test allowance is only for emulation. Fault tests
seed a single pending slot with a controlled deadline to avoid sleeping. After the owner fences DMA, closing
the route clears the software queues without resetting the cookie counter.
Neither queue contains a DMA address or replaces hardware ownership checks.

The [guest](../../tests/vm/fixture.c) tests wraparound, delayed completion, saturation,
replayed Get requests and clearing pending frames at shutdown. Physical use
still needs a verified GMAC management descriptor format and a board owner
that routes the dedicated SID, synchronizes completed buffers and fences
DMA. The pinned rtl960x_gmac.c disables CPU tag removal and passes Ethernet
frames to DSA. The ApolloPro tag describes the stream, but the Ethernet path
alone does not establish the framing or trap reason for management SDUs. The
kernel exposes no OMCI injector to userspace.

The [service handler](../../openwrt/gpon/rtl9607c_service.h) accepts T-CONT Alloc-ID Set and Create, Set and Delete on a single bidirectional GEM CTP, GAL Ethernet profile and bridged GEM interworking termination point. Both GPON unassigned values (`0x00ff` and `0xffff`) release the T-CONT. The interworking instance references an existing CTP and GAL profile. Delete it first. Until the OLT sets the T-CONT over OMCI, it uses the first Alloc-ID assigned over PLOAM, as the stock software does. A Set stays in force until a MIB Reset, even if it names no allocation. An ONU-G administrative lock prevents data service. A service change retires the old mapping before returning the reply.
