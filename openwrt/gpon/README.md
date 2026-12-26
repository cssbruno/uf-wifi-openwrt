# RTL9607C GPON monitor and native ONU driver

The [Linux driver](rtl9607c_gpon.c) adds six on-demand debugfs queries to the [RTL960x DSA switch driver](dsa.patch). It uses the existing switch regmap. The [decoder](rtl9607c_gpon.h) accepts only the expected chip revision and a fixed set of fields. It has no write method, arbitrary register input or periodic polling loop.

The [device tree](../uf-wifi.dts) selects read-only monitoring and keeps port 5 out of the Ethernet bridge. The [kernel patch](linux.patch) checks the reserved GPIO mask and removes generic register dumps and manual pin selection. GPIO reservations do not establish the voltage or physical state of the optical transmitter. Keep the fiber disconnected.

## Native ONU identity

The [ONU driver](rtl9607c_onu.c) is built into the **OpenWrt RAM image**. It uses Linux networking and the RTL9607C switch register map. It needs no Ubiquiti firmware, SSH connection, stock kernel modules or vendor utilities. Keep the fiber disconnected. This build has no optical activation or forwarding path.

Run these commands on the private **board console** after a [RAM boot](../README.md#3-prepare-a-bench-session). Turn off terminal logging and local echo first. Enter only the identifiers assigned to this unit by the technician.

```sh
uf-gpon identity set
uf-gpon identity status
uf-gpon identity test
```

1. Enter the ONU serial as four ASCII letters or digits followed by eight hexadecimal digits. The vendor prefix is case-sensitive.
2. Enter the `pon0` Ethernet MAC as six colon-separated hex pairs. Use an unused, nonzero unicast address. The console checks for addresses reserved by local profiles. The driver checks existing Ethernet interfaces.
3. Expect `serial=configured mac=configured` in the status. The test uses that serial to simulate assignment, ranging, signal loss and recovery. **No request goes to an OLT.**

Use `uf-gpon identity set serial` or `uf-gpon identity set mac` to change just one field. Use `uf-gpon identity restore` to remove the serial and return to this boot's random MAC. Rebooting reloads the last saved profile and discards unsaved edits. The factory identity, inventory tag, local bridge, Ethernet WAN and Wi-Fi profiles stay unchanged.

The editor submits both fields in one write to the administrator-only `/sys/class/net/pon0/onu_identity` and checks the result against driver readback and the Linux MAC. Status omits both values. Linux still exposes the interface address through normal networking tools. If a write or readback fails, keep the fiber disconnected and check `uf-gpon identity status` and `uf-gpon init-check` before retrying.

The driver requires the expected chip and MAC revisions, a down interface, stable lane 0 mode `0x1f` and both reset bits clear for edits. The physical RAM build keeps `pon0` down and outside the bridge. The monitor checks the physical controller on demand. Identity edits and local loopback make no register writes. The flag `driver_tx=disabled` describes the software only. The physical transmitter state is unverified.

### Edit from the bench PC

The [USB editor](native_id.py) can run the same commands from the PC. Use the verified `UF_SERIAL` adapter from the [bench setup](../README.md#3-prepare-a-bench-session), close any terminal connected to it and start from the matching OpenWrt RAM shell. Run the following from this repository's root.

```sh
python3 -B openwrt/gpon/native_id.py status
python3 -B openwrt/gpon/native_id.py set
python3 -B openwrt/gpon/native_id.py test
```

The editor checks the board and driver before prompting. It validates both entries locally and waits for each hidden prompt on the device. It never puts the identifiers in a shell command or report. Use `set serial`, `set mac` or `restore` for individual changes or a return to boot defaults. The USB editor does not fall back to stock firmware. Only the persistent save operation restarts the board.

### Save on the installed unit

Apply session changes in [LuCI](https://192.168.58.1/) on the directly connected management LAN. To persist the active serial, WAN MAC and mode over the verified serial console, run `python3 -B openwrt/gpon/native_id.py save`. Keep USB and power connected and fiber disconnected through confirmation. The [writer](persistent.py) checks the board layout and installed firmware in U-Boot, stages the record in memory and compares the written bytes. It then checks the profile after an automatic boot from the verified active bank. The rest of the initramfs remains volatile.

The [profile reader](onu_storage.h) checks two 64-byte headers in separate 64 KiB sectors at NOR offsets `0x1fa0000` and `0x1fb0000`. These offsets fall in the unused tail of the second rootfs on this specific layout. Replacing that partition can erase the profiles. A record contains a version marker, big-endian generation, mode, length, identity edit and CRC32. Linux reads the newest valid generation without combining records. A torn record causes a fallback or an invalid state and blocks automatic writes. The driver reports only state and generation in `pon0/onu_storage`. Both records are readable with physical access. Use `restore`, `profile auto` and `save` in sequence to remove both copies. Do not disconnect power during a write.

Cancel with Ctrl+C before entering the final value to leave both fields unchanged. If you lose the USB connection after submitting the final entry, run `status` when the connection returns. The driver may have committed the pair before the acknowledgement reached the PC.

### OLT mode

Open LuCI with `python3 -B openwrt/gpon/native_id.py prepare`. Under **OLT mode**, select **Automatic** or **Bench only** and click **Apply mode**. This changes RAM only. The USB tool reads the selection back from `pon0/onu_profile`. A legacy kernel shows the selector as unavailable.

The command line accepts `profile` to read, `profile auto` to accept a qualified controller session, and `profile bench` to reject new sessions while retaining local tests. Auto is the default when no saved mode exists. A mode change requires an idle interface and lane, invalidates the old session and leaves both identifiers intact. The identity restore action does not change the mode. Neither mode initializes optics. The mode is independent of the driver's internal choice of explicit or hardware-scheduled grants.

### GPON WAN VLAN and passive detection

The [LuCI controller](../luci/ufgpon.uc) accepts up to eight optional VLAN IDs in 1–4083. LuCI, the worker and the host parser reject incomplete samples, repeated tags, counters outside the unsigned 32-bit range and IDs reserved by DSA. The [worker](../luci/vlans) reconciles these with up to eight detected tags every five seconds. It always retains the boot-owned VLAN 600. Automatic mode removes inactive learned interfaces when service ends. Manual mode ignores new observations. Neither mode probes the network or assigns an internet service. The status view separates received frames from the list of devices confirmed through sysfs and the Linux VLAN table.

Fixed addresses, forwarded ports, paused devices and name servers of the [fiber image for bank 1](../README.md#fiber-image-for-bank-1) live above this driver, in nftables and dnsmasq. They change no grant, VLAN or queue. Frames of a forwarded port meet the same checks of generation and VLAN as all others.

The worker records the interface index of each device it creates in RAM. On removal it compares the index, the parent, the VLAN table entry and the interface flags. An interface that has been replaced under the old name with a different index is left alone. Index checks and the final `ip link del` command are separate operations. Avoid concurrent edits to managed interfaces.

Under RTNL the driver records IPv4 left on each direct 802.1Q upper of a retiring grant, including a closed interface and VID 0 for native service. A later grant cannot reopen a marked upper. The last address deletion or registration of an empty replacement clears the corresponding mark. Residual IPv4 on the parent blocks a new native grant before queue reservation. Tagged service can continue on clean VLANs. The driver does not delete addresses or keep a copy of their values. An administrative down/up within the same grant leaves static configuration usable. See `stale` in the [WAN reading](../../docs/bench/BENCH-GUIDE.md#wan-on-vlan-600). The WAN diagnostic reports only VID 600. The residual address check covers IPv4.

The network profile assigns `gpon_wan` to `pon0.600` with no layer 3 protocol or automatic activation. The boot script creates the 802.1Q device without opening the lower link. It never joins the LAN bridge. The [driver](rtl9607c_onu.c) counts tags in the receive path after checking the data stream, service lifetime, switch framing and VLAN grant. Loopback and transmitted packets do not enter the detector. It keeps up to eight distinct VIDs and saturating counters for one binding. Allowed untagged or priority-only frames count separately. Additional permitted VIDs count as `other`. Rejected frames never reach the detector. Detaching the service hides old observations and each new binding starts empty.

`python3 -B openwrt/gpon/native_id.py vlan` reads the Linux VLAN table and the separate `onu_vlans` sample. A tag identifies received traffic only. The tool never probes an external network, assigns a different VLAN or infers a service type from a VID.

### Registration request handling

The [channel](rtl9607c_channel.h) handles directed Request_Password messages after a validated O5 transition and a completed FIFO dequeue. The owner supplies a session-bound credential and an atomic scheduler for a batch of three replies, as specified in [ITU-T G.984.3, section 9.2 and appendix VI](https://www.itu.int/rec/T-REC-G.984.3-201401-I/en). The handler rechecks the session, ONU-ID, controller and output qualifiers after loading. It clears the transient buffers and does not replay uncertain submissions. This request is separate from reaching O5, OLT authorization and provisioning the data service.

Only the isolated [virtual owner](../../tests/vm/fixture.c) provides these callbacks with a synthetic value. The UF-WIFI has no physical scheduler or provisioned credential source. The local profile never stores or derives a PLOAM password. LuCI can stage a ten-byte test value in a separate 0600 file under /tmp. No physical scheduler reads the file. There is no live registration or OLT acceptance result.

### Check the controller and test the serial

Run `uf-gpon activation-check` to inspect the **physical controller** on the bench with fiber disconnected. The driver checks the chip, reset and lane before reading clock and burst controls. A changing sample fails the check. The command hides the identifiers.

| Output | Meaning |
| --- | --- |
| `lane=off` or `reset=unconfirmed` | The lane is off or the GPON MAC has not completed reset. The driver skips downstream state. |
| `digital_controls=unavailable` | Reset is active or another lane mode is selected. The driver skips the additional reads. |
| `clock_stop=1`, `override125=1` or `burst_override=1` | A clock stop or override is selected. These values do not measure clock lock or optical output. |
| `controller_state_code` | A single controller field sampled only with GPON selected, reset complete and the clock stop bit clear. Even a value of 5 cannot prove registration. |

Expect exit code **2** after a valid reading because this firmware cannot register. A failed or inconsistent read returns 1. This command never runs a simulation or changes the controller.

Run `uf-gpon identity test` to exercise the **protocol in RAM**. The [activation code](onu_activation.c) consumes complete synthetic PLOAM messages and bandwidth grants with CRC-8. It checks the serial, ONU-ID, grant timing and main-path ranging delay. The [serial codec](onu_identity.h) keeps the Ethernet MAC separate from the eight serial bytes. Each run has its own state and leaves the driver profile and hardware untouched.

The implementation covers a subset of [ITU-T G.984.3, clauses 8.1.3.6, 9 and 10](https://www.itu.int/rec/dologin_pub.asp?id=T-REC-G.984.3-201401-I%21%21PDF-E&lang=e&type=items). It models a 1.24416 Gbit/s upstream with a single 13-byte allocation, simulated elapsed time and a caller-supplied delay. It rejects grants requiring FEC or bandwidth reports. The [host tests](../../tests/driver/test_activation.c) also cover deactivation, emergency stop, re-enable and both timeout paths.

### Read the GTC channel

From the host run `python3 -B openwrt/gpon/native_id.py channel` over the verified USB console. This command reads the lane and reset status before and after the check. An idle board returns exit code 2 with the lane and reset flags. If the controller is accessible, the command reads three snapshots and reports counter increments across a 30-bit wrap. It returns 2 for a stationary counter, a changing controller state or a failed configuration check. Malformed data, a backward counter or a change in availability aborts the check.

For one snapshot on the RAM console, run `cat /sys/class/net/pon0/onu_channel`. Expect `channel=unavailable` with the lane off, clock stopped or reset incomplete. An unstable snapshot returns a read error. The driver reads current status without removing messages or exposing the serial and ONU-ID.

| Field | Interpretation |
| --- | --- |
| `los`, `lof`, `lom` | Current loss alarms |
| `fec`, `us_fec` | Downstream and upstream FEC status |
| `normal_empty`, `urgent_empty` | Instantaneous upstream PLOAM queue flags. An empty queue cannot confirm delivery. |
| `suppression` | A value of 1 means the automatic optical suppression disable bit is clear. The physical transmitter state remains unknown. |
| `rx_crc`, `tx_checks` | Downstream CRC filter and sampled digital checks. Neither confirms a grant, physical output or registration. |

## Test RX and TX

**Local loopback on the board** requires the [RX/TX image](../../docs/bench/RESULTS.md#current-build) with the fiber disconnected. From the PC run `python3 -B openwrt/gpon/native_id.py rx-tx` with the serial terminal closed. Alternatively, use `cat /sys/class/net/pon0/onu_loopback` at the RAM console. Leave the interface down. Neither command needs a configured serial or a changed MAC.

The driver checks the idle state before and after processing three Ethernet frames, including a VLAN frame. It checks each outbound switch tag, substitutes an independent inbound tag, rejects a different stream and compares the recovered frame with the original. A pass reports three TX and three RX frames totaling 3,092 bytes each way. These counts are local to the test. It never queues the frames to a physical device or increments the interface's packet counters. The `optical_tx=0` field counts optical submissions by this test. It does not measure laser output.

**Packet sockets in a guest** exercise the full Linux transmit and receive paths. Follow the [virtual kernel instructions](../README.md#optional-virtual-kernel-test). The [guest fixture](../../tests/vm/fixture.c) supplies a simulated scheduler, switch register bus and Ethernet peer. The [packet test](../../tests/vm/traffic.c) checks frame contents, VLAN ID, interface counters, stream isolation and service expiry. The guest and MIPS image use the same controller implementation.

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

**PON data transmission** uses the [GMAC producer](rtl9607c_dma.h) directly from
`pon0` after the upper queue, VLAN admission, software checksum completion
and switch tagging. This avoids leaving a packet without its generation
in the lower qdisc during a service change. Copper traffic retains its
usual queue, except in the images that forward traffic, where
[gmac-queue.patch](gmac-queue.patch) removes it. On UF-WIFI the ordinary GMAC producer rejects ApolloPro TX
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

In the images that forward traffic, [pon-slow.patch](pon-slow.patch) fits the
share to the line. A returned frame shows how long the ring takes. The share
starts at 128 frames and grows while the sender finds no room. It shrinks, to
32 at least, when that time passes 100 ms ([pon-queue.patch](pon-queue.patch),
400 ms before). A frame over the share counts as
`busy`. Frames up to 160 bytes may go a quarter over it
([pon-short.patch](pon-short.patch)), so a call or a name lookup gets past an
upload. The one second limit then runs from the last returned frame and no
longer from the posting of the oldest one. Before, a line below 6.3 Mbit/s
missed it whenever the share filled up, which closed the service.

A copper frame reclaims finished descriptors itself only when fewer than a
quarter of the ring is left. NAPI, the TX interrupt and the 10 ms timer do it
otherwise, outside the lock hold of each frame. `rx_over_errors` of `eth0`
counts the interrupts that report a full RX ring. The switch port has no flow
control, so such frames are lost. The hardware miss counters are not read,
because their behavior on this chip is unknown.

### Controller integration

The [native controller](rtl9607c_controller.c) belongs to the DSA switch. The board and guest both register the controller and its `pon0` interface through `rtl9607c_controller_register`. Registration leaves all queues untouched. The [scheduler interface](rtl9607c_controller.h) requires an exclusive lower device and a complete set of operations before the first synchronized session can start. The UF-WIFI board has no such scheduler attached. There is no userspace interface to supply these events.

The [GTC channel](rtl9607c_channel.h) starts a new activation on an exclusive controller's `begin` event in O2. It takes the serial from the current `pon0` profile. Restoring or changing the serial retires that session. A controller must hold RTNL for the start and serialize the remaining events with service changes. Its monotonic clock bounds the activation timeout across O3 and O4. The timestamp of the overhead read starts the existing ten-second TO1 window. The parser arms it before staging the serial template. In automatic mode the pending O5 proposal keeps that deadline until the MAC readback and the final line check after resume. A late result retires the session without publishing O5.

On `receive`, the driver checks framing alarms, the CRC filter and the queue head around the six data words. The empty flag determines availability. A previous dequeue can leave the request level high. The controller acknowledges removal with a low level followed by a rising edge. Failure at either stage invalidates the session.

At the transition from O2 to O3, `prepare` stages the [automatic serial template](rtl9607c_ploam.h) with an unassigned ID and zero delay. The controller accepts one of two ways to schedule the reply. The following two modes cannot be active together.

#### Native RX and TX

The [RTL9607C RX/TX driver](rtl9607c_rxtx.c) is built into the RAM kernel. In automatic mode the board driver must use the mapped switch IRQ and supply the verified slot byte order and the line operations specified in [uf_optics](rtl9607c_controller.h). The owner calls `start` with a new session number only after synchronization in O2. It must keep an independent hardware interlock active. Registration and identity edits never start the transport.

The threaded interrupt handler samples [downstream events](https://jameywine.github.io/realtek-registers/RTL9607C/register/GPON_GTC_DS_INTR_DLT/) and upstream alarms. It checks the receive filters on both sides of a FIFO read, consumes the extra CRC slot and handles up to 32 messages per pass. A phase change ends the pass. The driver stages the six words of the serial response in the [automatic PLOAM slot](https://jameywine.github.io/realtek-registers/RTL9607C/register/GPON_GTC_US_PLOAM_IND/). The MAC owns the burst timing. Request history helps correlate assignments and ranging messages. It cannot authorize a software transmission or prove delivery.

The optional [receiver](rtl9607c_receiver.c) implements the `qualify` check for a board owner. The [profile](rtl9607c_receiver.h) requires measured normal optical and CDR levels, enable, polarity and filter bits, the expected digital burst settings and a maximum sample duration. The owner supplies fresh reference, lock, signal, module alarm and TX inhibit feedback without I²C traffic. Supply feedback remains a separate controller check. Initialization holds TX inhibited. A running session needs the switch IRQ originally assigned to the controller.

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

#### Switch interrupt on the UF-WIFI

The [board tree](../uf-wifi.dts) names the switch interrupt. The [Linux binding proposal](https://lore.landau.one/lkml/20261213174812.54542-2-adilov@disroot.org/T/) identifies GIC shared input 15 as level high. Linux assigns the IRQ number at runtime. This is the switch interrupt, separate from the optical module GPIO. The [switch IRQ driver](rtl9607c_irq.c) leaves all sources unchanged at probe. In a qualified GTC session the driver enables the GPON source only after the child masks are ready, acknowledges only that source and closes the gate on shutdown. The [register catalogue](https://jameywine.github.io/realtek-registers/RTL9607C/) documents the switch interrupt block.

With fiber unplugged and one LAN connection, run `uf-gpon irq-status` on the RAM console. The `uf-gpon irq-test` command temporarily unmasks only the link-change interrupt for up to 500 ms and verifies that the mask returns to zero. It requires an idle lane, no attached scheduler and no other interrupt owner. An already latched link event can trigger the handler. The test leaves the latch intact, so repeated passes do not count distinct cable connections. They cannot verify GPON event delivery or laser timing.

The host command `./onu-id bench` checks that the counter advances once, confirms the original mask and idle state, then exercises local Ethernet frames. It runs simulated activation if the profile has a serial. It leaves profile settings unchanged.

#### Explicit grants in the guest

On `grant`, the driver checks the session, ticket, frame counter, allocation, flags, CRC and time window. Each response goes to the controller's `submit` callback. The controller must check the grant and deadline again atomically on acceptance. An uncertain completion blocks further use of that session. The [guest](../../tests/vm/fixture.c) implements these callbacks in memory. This mode rejects upstream FEC during activation.

#### Authorized queue routes

The board scheduler supplies a fixed array of [routes](rtl9607c_data.h) that remains valid through detach. Each route binds a T-CONT instance, GEM CTP instance, both OMCI queue pointers and traffic descriptors to a pair of SIDs and an exact VLAN policy. The selected route supplies the CAM slot and the data decoder. These two outputs cannot break a tie. The [controller](rtl9607c_controller.c) refuses duplicate keys, management SIDs and invalid traffic types before attaching. It requires the existing management slot for an implicit allocation and a different slot for an extra allocation. Data GEM and Alloc-ID still come from the current OLT assignment.

A new offer outside the approved routes leaves the valid service in place. A conflicting replay of an active generation still expires it. The controller saves the selected layout with the generation and resolves it again on each service lookup. A new provisioned path must not overwrite the hardware observation of a draining generation.

A fixed route names the CTP instance that the OLT will choose, so it fits one known profile. An owner that cannot know it in advance uses the optional [provisioning layer](#provisioning-from-a-plan), which replaces a single route before each offer.

The [ONU driver](rtl9607c_onu.c) rejects a different register map, slot or traffic type before the first CAM access. The mandatory `read_queues` callback receives only its private context and an output buffer. It must independently read the reserved layout, epoch, revision, generation and both gate states and both engine idle indicators under RTNL. Each direction reports 0 or 1 independently. A closed gate can still have outstanding work. These indicators cover the data scheduler. The shared GMAC separately tracks pending CPU reclaim. Keep the reservation pinned until `release`.

| Stage | Required observation |
| --- | --- |
| Immediately after reservation | Exact route with RX and TX disabled and drained |
| After installation and GMAC binding | Same route, still gated and drained before reading the two CAMs |
| After checking the CAMs, RX and TX words, VLANs and GMAC rings again | Revalidate the assignment and GEM status, then require both gates closed and both engines idle immediately before publication |
| After publication, on refresh and during live checks | Same route with RX and TX enabled, both idle indicators valid under any load |
| After quiescing, before releasing table entries | Retired route with both directions disabled and drained |

A failed stop, an uncertain final read or a lost GMAC binding blocks the bank and retains the table state. An uncertain CAM operation also blocks the bank, even if the scheduler releases its reservation. A rejection before the first CAM command skips CAM removal. The [guest](../../tests/vm/tables.h) supplies three test routes and separate staged and reserved observations. The physical queue owner, gate feedback and approved service routes are still missing. No route from the guest is built into the RAM image.

#### GPON data queue adapter

The optional [scheduler adapter](rtl9607c_qmap.h) implements the register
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
[reader](#binding-the-data-queues-to-rx2). The adapter uses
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

#### Binding the data queues to RX2

The optional [RX2 owner](rtl9607c_rx2.c) accepts a
[`struct uf_rx2_profile`](rtl9607c_rx2.h) via `uf_rx2_attach_queues`.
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

The optional [data reader](rtl9607c_data_feedback.h) takes a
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
[drains](rtl9607c_drain.h) the physical queue once. `drain` still sets how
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

[queue_profile.py](queue_profile.py) compares a local profile, a v3 queue
cycle and a service binding. Run the [offline example](../../docs/bench/PREPARATION.md)
before reviewing the board-specific values. The [synthetic table](../../tests/vm/queue-profile.json)
repeats each route with its active and parked selectors. The
[shared tests](../../tests/driver/test_shared.py) compile the guest declarations for PC and
MIPS and check every selected pair against that table. The guest replay
also checks the full route list before exporting measurements. None of
these records programs the device.

[olt_profile.py](olt_profile.py) checks a [sanitized plan](olt-profile.json)
against the OMCI sequence, the scheduler and optional OLT, ONU and WAN
observations. Follow the [offline steps](../../docs/bench/PREPARATION.md) to compare
the [fictional service](../examples/olt-profile.json) with its first DHCPv4
grant. The checker reports partial MIB uploads and rejects a different
route even if both endpoints agree. It computes thresholds from the
original packet counts, bytes and nanoseconds. Use `--qemu-capture` with
the original host header and guest console to reconstruct all three
exports together in memory. The plan describes expected behavior. Only
a lab test can establish the actual registration method or service.

#### Service provisioning

The netdevice notifier rejects links from the PON parent or its VLANs to a Linux bridge, stacked VLANs, service tags and DSA-reserved VIDs. A customer interface can exist before it has a grant. Opening it requires a live assignment. The boot and learned VLANs use loose binding so that a parent restart leaves them down. Linux also leaves an already opened loose-bound device up on a parent stop. The ONU stop path therefore closes each active direct VLAN of the retiring grant, including VID 0 for a native grant. It looks up the VLAN by protocol and ID under RCU and closes it under RTNL outside the read section. It preserves the device and its configured addresses. A subsequent service must explicitly open the loose-bound interface again.

Each stream carries a [VLAN grant](rtl9607c_data.h) with up to 17 strictly increasing customer VIDs in 1–4083 and an explicit native flag for untagged frames and VID 0. The pinned DSA driver reserves 4084–4094 for internal use. An empty grant is invalid and changing a grant requires a new service generation. Creating a LuCI interface grants no traffic. The driver checks VLAN device activation and applies the same policy to RX and TX, including hardware tag metadata. Stacked tags, 802.1ad and unprovisioned VIDs are dropped. The virtual scheduler supplies the grant. When the inventory describes the subscriber side, the [bridge model](#subscriber-side-model) derives the VLANs from provisioning and `offer` refuses any other set with `-EACCES`. The [provisioning layer](#provisioning-from-a-plan) can build the offer from that result. The port mode still has to be qualified on the actual switch.

The [DSA integration](vlan.patch) uses the pinned driver's one-word VLAN table API. Binding the callbacks performs no table access. An exclusive owner must already have enabled ingress filtering on port 5, global filtering, PVID 0 on port 5 and KEEP egress on ports 5 and 9. The controller checks these settings without changing them. The default LAN setup alone does not satisfy this precondition. Before automatic power-up the controller checks all 4,096 entries for an existing port 5 member or untag bit, including reserved VIDs.

After the scheduler reserves and drains data streams, installation compares the selected rows with the current LAN shadow. A regular VID with no LAN members gets CPU membership and IVL for the duration of the grant. A native grant adds port 5 to VID 0 while preserving the standalone CPU and copper ports. The transaction checks the complete changed word after each write and checks the full grant again before and after publication. DSA retains the PON membership when a bridge change rebuilds a regular VLAN. PON membership stays outside the LAN ownership and untag arrays.

On withdrawal the controller waits for quiescence, then walks the rows in reverse and computes the LAN state from the current DSA configuration. A lost completion can leave a changed row even when the write returned an error. Removal reads back the result, preserves foreign changes and blocks further service when cleanup is uncertain. The watchdog verifies the whole active grant and checks 32 more table entries per pass. A full rotation takes 128 successful passes. The audit is periodic and cannot replace hardware isolation.

The [start path](rtl9607c_rxtx.c) checks the shared GMAC immediately before lane preparation, after rechecking the optical profile following reset, and after VLAN and IRQ preflight. Each check confirms the original conduit, management RX ring and poller. It reads the eight Ethernet configuration registers twice and rejects stale PON or management reservations and pending transfers. A failure records `dma` in phase 0, requests shutdown and prevents a new epoch. These reads leave LAN traffic and IRQ status alone. They cannot establish clock stability or prove copper continuity.

After the inhibited lane reset the controller repeats all five VLAN port checks and the full 4,096-row scan. It checks the supply, TX inhibit and startup deadline before every batch of 32 rows and after the last one. An unexpected port or row aborts startup without rewriting the switch. The controller rechecks the isolation masks and idle switch IRQ before opening a new epoch.

The [switch transaction](rtl9607c_tables.c) reads 11 isolation masks under RTNL and refuses an existing path to PON. With the management gate closed, it changes only the two directions between PON port 5 and CPU port 9. It verifies the masks, preserves LAN forwarding and attempts both cleanup writes after a failure. Unconfirmed closure blocks a new attachment. The automatic watchdog checks isolation and the active management mapping, RX layout and forward progress of the 30-bit superframe counter. A wrap is valid. A stall stops the session, and so does a second backward jump in a row. One jump is allowed, because an OLT may start its counter again. In the router images, [frame-sync.patch](frame-sync.patch) skips this comparison while the MAC reports loss of multiframe sync (LOM) with a good signal, because G.984.3 keeps such an ONU in service. The first counter after it is a new reference. After 10 s the counter must run again, whatever the alarm says, so a receiver that hangs still restarts. The [fuzz test](../../tests/driver/test_fuzz.py) covers both. These paths require an exclusive scheduler and run only on the synthetic register bus in tests.

In O5, the [service handler](rtl9607c_service.h) decodes Assign_Alloc-ID and Configure_Port-ID and builds an acknowledgement for each accepted copy. The implementation follows [ITU-T G.984.3, clauses 5.5 and 9.2](https://www.itu.int/rec/T-REC-G.984.3-201401-I/en). The scheduler applies the change. The controller stages six 16-bit words in the urgent PLOAM queue and checks the O5 state, both ONU-ID fields, alarms, queue selection and capacity before enqueueing. Both [archived kernels](../../tests/factory/check_init.py) use the urgent queue for this reply. Only the hardware scheduler can use an upstream transmission opportunity. A queue error invalidates the session. Deactivation clears the assignments. Replacing the management channel or losing the active allocation invalidates the Ethernet mapping. If the urgent queue is full, the controller waits up to about 1 ms. Then it drops that copy without any side effect, and the next copy gets another chance. A withdrawal does not wait: it takes effect at once, and the next copy gets the acknowledgement. A new management port in place of a live one still ends the session without room.

A withdrawn Alloc-ID can go to another ONU as soon as the OLT reads the acknowledgement. The controller therefore closes the service on it first and acknowledges afterwards. If that closure is not confirmed, there is no acknowledgement and the session ends.

An OLT sends each activation message three times and broadcasts others that an ONU may not need. The [receive loop](rtl9607c_rxtx.c) drops repeated, foreign, malformed and unsupported messages in every phase once the FIFO has moved on. They no longer end the session. An assignment that nobody asked for, a bus error or a channel fault still does. A transition can leave messages in the FIFO that raise no new event. The interrupt thread repeats its pass up to four times for them, then the watchdog continues at once.

Two orders of the OLT have their own cause in `onu_guard`. Deactivate_ONU-ID ends the session as `deactivated`. Disable_Serial_Number ends it as `disabled`. Every later start then goes to O7: the receiver runs with the laser blocked, and only the message of the OLT that lifts the order brings the ONU back to O2. Neither the session owner nor a new attachment can end that silence. In the router images, [disabled-serial.patch](disabled-serial.patch) ties that order to the serial number that it named, so a corrected number registers without a restart of the router.

A new Ranging_Time in O5 changes only the response delay. The laser stays unblocked, as in the factory driver, because an OLT may give up an ONU that misses four frames.

The [key exchange](rtl9607c_keys.h) answers Request_Key and Key_Switching_Time in O5. It is off unless the scheduler sets `key_exchange`, and the board has no scheduler yet. For each request the controller makes a random 16-byte key, writes it to the inactive slot of the key engine and only then queues the two Encryption_Key fragments, three times over. A new key moves the previous switch time into the past. The switch time is written once, read back and compared with the superframe counter. Every valid copy is acknowledged, and a copy whose reply does not fit the queue leaves the switch in place for the next one. A time that has passed, or a switch without a new key, gets no answer. A key that was only half announced is dropped, and the OLT asks again. An engine that does not respond ends the session. Upstream traffic is never encrypted in GPON, so only reception uses the key.

The register sequence comes from odi-oss and matches the [archived kernels](../../tests/factory/check_init.py). The [host and MIPS tests](../../tests/driver/test_keys.c) check the bytes, the order of the writes, repeated and late messages and every bus fault. The [guest](../../tests/vm/guest_keys.h) runs the exchange through the real controller and interrupt thread. No test decrypts a frame, and no real OLT has asked for a key. [Related projects](../../docs/RELATED-PROJECTS.md) lists what is still missing.

The [maintenance messages](rtl9607c_oam.h) follow G.984.3, clauses 9.2.3 and 9.2.4. They are active only with a complete scheduler that owns the optics:

- **Encrypted_Port-ID** sets the AES bit of the port and is then acknowledged. The management stream changes in place. For the port in use, the controller closes the service and refuses an offer that contradicts the OLT. A port keeps the owner's setting until the OLT states one. A MIB Reset does not clear it.
- **BER_Interval** is acknowledged. A worker reads the block error counter once per interval and sends a Remote Error Indication with a four-bit sequence number. If the reply queue is full, the count goes into the next report. A repeated request does not restart the interval. Zero stops the reports.
- **Change_Power_Level** gets no reply and changes nothing.
- **Assign_Alloc-ID with the default Alloc-ID** is acknowledged without a table write, because the management route already owns that allocation. Withdrawing it is ignored.

The [host and MIPS tests](../../tests/driver/test_oam.c) check the bytes, copies, malformed messages and bus faults. The [guest](../../tests/vm/guest_oam.h) runs the same messages through the controller, its tables and its worker.

#### Shared GMAC rings

The [GMAC overlay](gmac.patch) supplies a read-only register adapter for the [ring checks](rtl9607c_dma.h). While holding RTNL the controller checks address ranges, then makes two passes over eight fields. Each pass compares the following stable settings with the running driver's DMA allocations and descriptor format.

| Register | Required setting in the pinned driver |
| --- | --- |
| IO_CMD, IO_CMD1 | Short descriptors, RX and TX running, Apollo format and RX ring 1 enabled |
| CMD, CPUTAGCR | In-band DSA tags preserved, hardware RX tag extraction off |
| RXFDP, TXFDP1 | Exact RX and TX descriptor bases |
| RXCDO_AND_SIZE, RXCPU_DES_NUM | Both split encodings of the RX descriptor count minus one |

Moving offsets, poll bits and flow-control settings are outside these masks. A failed read or changed setting blocks use by the PON controller. Checks run at attachment, reservation, service setup and supervision, including both sides of the management ACK. The multi-ring bit and the ring 2 bit of IO_CMD1 are outside these masks too, so a running ring 2 does not disturb this check. These registers say nothing about the state of ring 2.

For an explicit diagnostic, `uf-gpon gmac` reads the single `uf_gmac_rings` network attribute. This requires CAP_NET_ADMIN. Only a state is returned, without addresses. The [guest faults](../../tests/vm/guest_shared.h) use simulated registers. The [host and MIPS test](../../tests/driver/test_shared.py) uses the compiled driver's constants and the same adapter with a RAM array.

The [management ring harness](../../tests/driver/test_omcc_ring.c) extracts the controller functions from the source that matches the compiled overlay. On both CPUs it injects a late completion at each slot of every supported ring size, checks individual readback bits and confirms that device ownership, poller activity or a failed fence prevents reclamation. It verifies the descriptor and buffer contents before and after a successful fence. The memory barrier hooks model ordering points only. Physical ordering and coherence still require tests on the board.

The same runner checks the [MIPS I²C predicate](../../tests/driver/test_optical_route.c) with synthetic device properties and the [logical profile transfer](../../tests/driver/test_profile.c) with four synthetic banks. The Linux guest exercises actual client and adapter references using a virtual bus.

#### Management GEM and OMCI

The [isolated management session](../../tests/vm/guest_mib.h) starts after the last
virtual data service has stopped. It acquires the management stream in
a new O5 and issues the [42 planned transactions](../examples/omci-sequence.json)
through RX2, NAPI, the controller, GMAC TX and descriptor completion.
Each request is repeated with the same transaction identifier. The
controller must return an identical reply, keep the same frozen snapshot,
leave its inactivity clock alone and make no additional path commit.

The [guest inventory checks](../../tests/vm/guest_mib_values.h) compare 368 bytes
in 11 Gets and 21 upload rows to the lab fixture. The [exporter](omci_history.py)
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
[offline descriptor format](../omci_descriptors.py). Each successive group
of four records is RX and TX for the original, then RX and TX for its retry.
The [decoder](descriptor_history.py) compares each group to the request
plan, verifies end-of-ring bits and checks the management SID. The earlier
illustrative four-record file has a different session and remains separate.

The [LOS observer](../../tests/vm/guest_signal.h) only runs in the guest. It takes
timestamps from the same clock as the traffic report and saves interrupt
values already read by the driver. The [timeline checker](signal_history.py)
matches the five sampled superframes, the session change, the route
withdrawal and the next ready interface. Use `--signal signal.json` on
the same invocation that exports the traffic and recoveries. The virtual
restart request does not establish when light returned. The separate
[power comparison](optical_series.py) takes two local records with clock
uncertainty and documented tolerances. Its examples use fictional readings.
Use `--instrument` alone to check a [meter worksheet](instrument.json)
before observations, or add it to the paired comparison to check calibration
dates, instrument range, uncertainty and minimum capture duration. The
[example](../examples/instrument.json) describes a fictional meter. Its range
and timing margins refer only to the supplied instrument specifications.

In automatic mode the [controller](rtl9607c_controller.c) handles Configure_Port-ID under RTNL. The queue owner reserves one bidirectional management stream and the implicit T-CONT. The OLT supplies the management GEM port. On a changed assignment, the controller retires the old Ethernet service, drains the management rings, checks the [PON_OMCI_CFG selector](https://jameywine.github.io/realtek-registers/RTL9607C/register/PON_OMCI_CFG/) and verifies the existing implicit allocation. The [table code](rtl9607c_tables.c) programs a dedicated OMCI decoder and an upstream GEM mapping. The gate opens only after the assignment acknowledgement has been queued and the mapping has passed readback. An Ethernet service cannot take the management SID in either direction.

After staging the last ACK word for a new management stream, the controller checks the switch path, the VLAN ports and a batch of 32 rows, the OMCI decoder, GEM, GMAC reservation, RX layout, all RX descriptors and the masked interrupt source. The check runs again after enqueue and before opening the stream. A failure in the first check prevents enqueue. On a failure in the second check, the session stops with the gate closed. Software cannot withdraw an ACK already placed in the hardware queue.

Ring 2 starts once and then runs until the GMAC stops, so frames can also arrive between two sessions. A worker in the GMAC drops those unread. The controller checks the buffer address, size and end marker of every descriptor, even beyond the first empty slot. Before the first start it also requires both metadata words to be clear. Frames that completed before the new session opens are marked stale and never answered. After opening, a completion can be legitimate and NAPI handles it normally. The periodic check compares the live GMAC TX reservation with the session under the producer lock. It takes this lock separately from the OMCC queue lock.

The `receive_omcc` entry takes a reassembled G.984 OMCI frame and its descriptor metadata. It checks the session, revision, management stream, GEM port, [I.363.5 CRC](https://www.itu.int/rec/T-REC-I.363.5-199608-I/en) and ONU-ID. A baseline message has 48 bytes, and the GMAC may report 48 or 52. The driver accepts both and ignores the last four. What bytes 44 to 47 hold on this chip is unknown. If all four are zero, the driver takes the CRC as not delivered. Any other wrong value rejects the message. Only the reserved management queue can accept a reply. Invalid requests produce no queue submission. A changed hardware mapping or uncertain submission stops the session. The separate `omci` entry returning a reply to its caller is available only to the explicit scheduler.

The [descriptor helpers](rtl9607c_data.h) interpret CPU-native option words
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

The [GMAC overlay](gmac.patch) checks the size and offsets of each
[DMA descriptor](rtl9607c_dma.h) against the pinned driver. RX waits for
the device to clear OWN, checks the mapped address, segment flags and
buffer bounds, then unmaps the accepted buffer before handing it to
the network stack. Rearming restores the CPU's saved address and clears
the tag words. The LAN retains the in-band DSA tag and the original
Ethernet length and FCS rules. Short LAN frames never enter OMCI.

The sideband management path uses a dedicated coherent RX ring. The
[controller](rtl9607c_controller.c) requests a count, stride and offset
from `rtl9607c_gmac_prepare_rx` on the attached GMAC. The GMAC allocates
descriptors and payloads once on its own DMA device, checks both 32-bit
ranges and refuses a different layout or a ring still in use. Extended
operation requires an explicit capability and room for 1,980 bytes after
the offset. The stock ring has 1,600 bytes per buffer, so it can only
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

The [GMAC overlay](gmac.patch) provides one management NAPI slot on the
conduit. The GMAC interrupt handler checks that slot and separately services
Ethernet, including on a simultaneous interrupt. An unused slot never reads
a management register. The [controller](rtl9607c_controller.c) attaches the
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

#### What ring 2 and the OMCC need from the chip

[rtl9607c_queues.h](rtl9607c_queues.h) holds every known value for ring 2,
its interrupt and steering, OMCI frames and the PON transmit scheduler. The
driver and the virtual device both use it. Each value has one label.

| Label | Meaning |
| --- | --- |
| STOCK | Read in the kernel or the OMCI program of stock firmware v4.0.4 |
| SDK | Only in the public Realtek code for a sister board |
| GUESS | A deduction that no source states |

Nobody has measured any of them on a board. The driver starts ring 2 and the
OMCC only under these conditions. A value here enables nothing by itself.

| Condition | What the driver checks | Label |
| --- | --- | --- |
| Descriptor format and ring 1 | IO_CMD1 (0x1438) bits 29, 28 and 16 set, bit 30 clear | STOCK |
| More than one ring | IO_CMD1 bit 25 set | STOCK |
| One interrupt bit per ring | CONFIG (0x4c) bit 24 set | STOCK |
| Ring 2 enable | IO_CMD1 bit 17 agrees with what the driver did since the last GMAC stop | STOCK |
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
- Bytes 44 to 47 of a received message are the CRC, or zero if the chip
  removed it.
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

#### GMAC RX2 ownership

The optional [RX2 owner](rtl9607c_rx2.c) binds these operations to the
GMAC platform device. Build it once for all controllers sharing a driver.
It has no probe hook. The passive RAM image does not link it. See the
[interface](rtl9607c_rx2.h) and [virtual owner](../../tests/vm/guest_rx2.h).

The ring memory belongs to the GMAC. It allocates once, on the first
`uf_rx2_acquire`, and keeps the memory until the device goes away. Between two
sessions the [worker](rtl9607c_dma.h) drops completed frames every 10 ms, up
to 64 per pass, so that a full ring 2 cannot hold up the LAN. The ring only
goes out of service after a confirmed full stop. Without that confirmation the
memory is leaked with a kernel warning. It is never freed under a ring that
could still write.

A descriptor whose address or end marker changed stops the worker and keeps
the ring out of service until the next GMAC stop. A GMAC reset by somebody
else clears bit 17 behind the driver. The next check sees that, closes the
session and stays closed until the full stop.

The guest's `--gmac` export has the counters of the same run. Version 9 has
`txstream` and `rxkept` in place of the status bits of older guests, plus new
versions of the rows that changed with them. Versions 1 through 8 remain
readable with their original capture headers.

1. Reserve the management classifier, the dedicated ring and its interrupt
   cause. Take the masks, the map and the route from
   [rtl9607c_queues.h](rtl9607c_queues.h) and confirm them on the board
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
   The [GMAC allocation record](rtl9607c_gmac_rx.h) survives unbind and
   rejects replaced pointers or geometry before reading memory, even if
   the substitution predates the first successful claim.
   The adapter looks up platform IRQ 0, its IRQ data and the named
   32-bit regmap on the DMA parent. The separately compiled
   [GMAC owner overlay](gmac-owner.patch) publishes a registration after
   request_irq succeeds. At stop it gives RX2 one opportunity to release
   the claim before revoking that registration under the poller lock and
   stopping hardware. The [RX2 reference](rtl9607c_gmac_irq.h)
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

The [GMAC owner overlay](gmac-owner.patch) also prepares the shared part for
ring 2. At open it sets the interrupt split and the seven map words before
the engines start, and it adds the multi-ring bit to the first IO_CMD1 write.
It leaves ring 2 itself off. Its handler also serves LAN events in ISR1 bit 0.
At stop it follows the stock order. It clears both command words and both
masks, clears both latches, lets the handlers finish and waits 10 µs. Then it
reads the four words back, and only zeros return the ring. Only a build that
applies this overlay changes these registers. The passive image does not.

The optional GMAC still revokes the IRQ and stops its hardware on error.
There is no delayed release on a later registration. Keep the original
controller, callbacks and storage alive on uncertain shutdown. A successful
automatic unbind clears the caller's RX2 binding, restores the original
gate profile and leaves the allocation with the GMAC. The status client
has a separate lifetime. Acquire RX2 again after reopen with a fresh
profile. The build links the GMAC overlay and the board adapters in
`work/uf-wifi-build/board-check.o` outside the RAM image.

The [upstream controls](rtl9607c_omcc_gate.h) operate on the dedicated
OMCC stream under RTNL outside the two GMAC spinlocks. Choose exactly
one form in `struct uf_rx2_service`. The board can provide `tx.set` and
`tx.sense`, and optionally `tx.flush`, with `upstream` unset. They must leave
copper and data streams untouched, and `tx.sense` must report admission and
rest as two values of 0 or 1. Or leave all three unset and supply a
[`struct uf_omcc_sid`](rtl9607c_qmap.h) in `upstream`. The driver then uses the
registers of the chip.

| Step | With `upstream` |
| --- | --- |
| Admitted | The `PON_SIDVALID` bit of the SID, read back on its own |
| Close | Clear the bit. No reply can be posted any more |
| Drain | [One drain command](rtl9607c_drain.h) for the physical queue, up to 10,000 polls |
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

The [optional ring 2 adapter](rtl9607c_rx_ring.h) implements
`rx_publish` and `rx_readback` for the second ring.
The [MIPS check](../../tests/driver/test_rx_ring.c) pins the offsets and ROK2 interrupt
enable to the GMAC header. The passive image does not use the adapter.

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

The [optional admission adapter](rtl9607c_rx_gate.h) sets the ring 2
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
reads it back with the mode and the map. Later openings find it set and only
change the driver's own admission.

From the write on, the driver treats the ring as running, whatever the write
reported. Only a readback of zero or the full stop undoes that. Closing never
writes a register, so it cannot fail to revoke admission. It still reports an
error if the enable bit disagrees with the driver's record, and that prevents
reopening. Closing does not depend on the priority map and must precede the
fence. The board still owns classification, TX gating
and hardware interlocks. The [guest](../../tests/vm/guest_rx_gate.h) checks the
unrelated bits and tests changes to the live priority map.

The [optional IRQ adapter](rtl9607c_rx_irq.h) implements the first three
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

The [MIPS build](../build.sh) checks the register definitions against
the pinned driver and compiles the adapter separately. The RAM monitor
does not link it. The [guest](../../tests/vm/guest_rx_irq.h) uses synthetic register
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
beyond an incomplete descriptor. The bitmap stays in CPU memory and clears
one slot at a time as NAPI validates, wipes and recycles it. A completion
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
ring. The [GMAC overlay](gmac.patch) now implements management TX on the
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
reply without manually draining the pending request. Processing
rechecks the session and service revision after dequeue.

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

The [service handler](rtl9607c_service.h) accepts T-CONT Alloc-ID Set and Create, Set and Delete on a single bidirectional GEM CTP, GAL Ethernet profile and bridged GEM interworking termination point. Both GPON unassigned values (`0x00ff` and `0xffff`) release the T-CONT. The interworking instance references an existing CTP and GAL profile. Delete it first. Until the OLT sets the T-CONT over OMCI, it uses the first Alloc-ID assigned over PLOAM, as the stock software does. A Set stays in force until a MIB Reset, even if it names no allocation. An ONU-G administrative lock prevents data service. A service change retires the old mapping before returning the reply.

#### Common baseline profile

The [MIB handler](rtl9607c_mib.h) implements a subset of [ITU-T G.988](https://www.itu.int/rec/T-REC-G.988-202211-I/en), table 8-1, clauses 9.1, 9.2, 11.2, A.2, A.3 and I.1. The test scheduler supplies a synthetic inventory covering the nine mandatory G.984 classes plus GAL Ethernet. The controller copies a validated inventory at attach. Without one, it omits the cardholder, software and ANI records, restricts ONU-G and ONU2-G attributes and disables extended messages. The physical owner still needs a verified inventory and service profile.

| Managed entity | Attributes in the test profile |
| --- | --- |
| ONU data (2) | MIB data sync, including Set and wrap from 255 to 1 |
| Cardholder (5) | Integrated slot, actual and expected plug-in unit type |
| Software image (7) | Two read-only versions, validity, active and committed flags |
| ONU-G (256) | Vendor, version, serial, traffic management, battery backup and admin state |
| ONU2-G (257) | Equipment ID, OMCC version, security, queue, scheduler and GEM capabilities |
| T-CONT (262) | Allocation, deprecated value and null policy |
| ANI-G (263) | Reporting, T-CONT count, block size and signal thresholds |
| GEM interworking TP (266) | CTP, interworking option (1, or 5 with a subscriber side), bridge or mapper, user port, GAL and loopback state |
| GEM port network CTP (268) | Current port, T-CONT, direction, queue and descriptor pointers |
| GAL Ethernet profile (272) | Maximum GEM payload size |

The T-CONT allocation and GEM creation may arrive in either order. Get reports unsupported attributes separately. Upload freezes the mutable fields. Baseline Upload Next splits large records at attribute boundaries. Extended replies include the attribute length. The sequence expires after a minute of inactivity. Reset clears the mapping and sync while retaining PLOAM allocations and the management channel. The software image records provide inventory only. No download, activation, commit or flash write is implemented.

#### Subscriber side model

The [bridge model](rtl9607c_bridge.h) covers what an OLT usually creates after the GEM port. It follows the managed entity definitions in [G.988](https://www.itu.int/rec/T-REC-G.988/en), clauses 9.2, 9.3, 9.5 and 9.12, and has no list of OLT brands. The unit keeps its own identity. No vendor-specific entity is offered or expected. Without this side of the inventory the handler answers exactly as before. No board supplies it yet, so the current images do not offer these entities to an OLT.

The owner turns the model on by adding to `struct uf_mib_profile` an Ethernet UNI, a virtual Ethernet interface or both, with a list of up to 32 priority queues. Each entry has an instance, a related port, a priority and a size. The driver never guesses these values. It rejects repeated instances, a list without an upstream queue, a queue on a different T-CONT, traffic schedulers and traffic descriptors.

| Managed entity | What the OLT can do |
| --- | --- |
| PPTP Ethernet UNI (11) | Read the port and lock it. A maximum frame size of 1518 to 1522 bytes |
| MAC bridge service profile (45) | Create one bridge without spanning tree |
| MAC bridge port configuration data (47) | Create two ports. One names a UNI (type 1 or 11), the other a mapper or GEM interworking TP (type 3 or 5) |
| VLAN tagging filter data (84) | Filter the port on the GEM side, up to 12 VIDs |
| 802.1p mapper (130) | Create one. All eight priorities must name the same GEM interworking TP |
| OLT-G (131) | Identify itself. The driver stores the text and never acts on it |
| Extended VLAN tagging (171) | Create one for the bridge port or the UNI, up to 12 rows, with Get Next |
| UNI-G (264) | Read and lock either UNI |
| Priority queue (277) | Read the declared queues. Change the weight and the back pressure setting |
| Virtual Ethernet interface point (329) | Read and lock it |

The entities may arrive in any order. A pointer to one that is still missing is accepted and the service stays closed. When the set is complete the driver derives one of two results. An exact grant comes from a VID list in the filter or from tagging rules that discard everything else. An open one, without such a list, lets the owner choose the VLANs, minus those that the rules rewrite or discard. Any lock in ONU-G, UNI-G, the Ethernet UNI or the virtual interface closes the service.

`pon0` always shows the tag used on the PON. A rule that adds VID 600 to untagged frames therefore grants VID 600, and Linux adds the tag through `pon0.600`. The driver rewrites no frame. The local network does not need to use the tag that the rule expects on the UNI.

Anything the driver cannot honor is refused in the reply to the command that asks for it, with the attribute mask when the message has one. The reasons are listed below.

| Result | When |
| --- | --- |
| 1, processing error | The one bridge, filter, mapper or tagging entity, both ports or all 12 rows are in use. Get Next without a recent Get |
| 2, not supported | An action such as Test, Reboot, software download or Set table |
| 3, parameter error | Spanning tree, two UNIs in one bridge, a filter on the UNI side, tagging on the GEM side, VLAN filters by priority or TCI, VIDs above 4083, a fixed priority, a priority copied from DSCP, two tags, an Ethertype filter, a downstream mode other than the inverse, or a port speed or loopback setting that is not the default |
| 4, unknown entity | Multicast (281, 309 to 311), traffic descriptor (280), traffic scheduler (278), IP host (134), circuit pack (6), VoIP, performance history and all others |
| 5, unknown instance | A UNI, queue or created entity that does not exist |
| 7, already exists | Create with an instance in use |
| 9, attribute failed | An optional attribute that the driver does not have. The others in the same Set are applied |

A mapper with a null pointer in one priority asks for those frames to be discarded. This driver has one GEM port for all priorities, so the service waits until the eight pointers match. The default row for frames with two tags is accepted although `pon0` always drops stacked tags. Learning, unknown address handling, the bridge timers, queue weights and back pressure are stored and have no effect with two ports and one GEM port.

Accepting these entities does not add features to the hardware path. There is still one T-CONT, one GEM port and one service. There are no alarms, attribute change notifications, multicast, clock from Sync Time or software download. ONU2-G does not report its connectivity capabilities. An OLT that depends on one of them will stop at a refusal. Interoperability with any OLT remains untested.

`/sys/class/net/pon0/onu_provision` shows the result to an administrator, with or without a live service. The `handoff` field is `none` (no GEM port or no subscriber side), `waiting`, `exact` or `any`. `untagged` tells whether frames without a tag may pass. With `any`, `vlans` lists the VIDs left out. The attribute has no serial, address or message content.

The [bridge tests](../../tests/driver/test_omci_bridge.h) use invented identifiers and run on the PC and on MIPS. They cover the three common sequences in both message formats, all 720 orders of six steps, truncated messages, reserved values, instance and table limits, reset and resynchronization. Each request is sent twice. Every create, delete or set that succeeds advances the MIB counter once, also when it repeats the present values, because the OLT counts it the same way. The copy never does. For 800 random filters and rule sets, the derived VLANs are compared with a separate frame model. The guest checks that a different offer is refused without disturbing the live service.

#### Several connections

Many OLTs create one GEM connection per service, each with its own T-CONT, mapper, bridge port and VLAN filter, plus one for multicast. The [connection model](rtl9607c_links.h) keeps them all in the MIB and hands one to the driver. It is off unless the owner sets `tconts` in `struct uf_mib_profile` to the number of T-CONTs, up to eight, and lists upstream queues for each. Without `tconts` every reply stays as described above.

The owner names the VLAN it wants in `service_vid`. Zero means untagged frames, and in the router images also the only VLAN that the OLT names, if there is no untagged service ([auto-vlan.patch](auto-vlan.patch)). Then the service opens 3 seconds after the last change instead of 0.2, because the first of several services also looks like the only one. A connection is selected when the MIB grants that VLAN to it. The virtual interface is asked before the Ethernet port. Some OLTs list the VLAN in the filter of the GEM side but let the tagging table of the subscriber port discard it, because they expect the router in the ONU to add the tag. That filter is then enough, for this one VLAN. If two connections qualify, none is taken and the service stays closed.

There is room for 12 GEM ports, 4 GAL profiles, 48 bridge entities and 2 tagging tables. A Create beyond that gets result 1. A tagging row for one priority or Ethertype is stored and answered, so that the OLT can finish, but it grants nothing. The VLAN it names stays closed to later rows, unless the row is for a priority that `pon0` never sends. Changing a connection that is not selected never interrupts the service. Each T-CONT follows the assignment order until the OLT sets it.

The router images add [alloc-ids.patch](alloc-ids.patch). A T-CONT that the OLT never sets keeps its Alloc-ID until that one is withdrawn, so the others do not move. Losing the Alloc-ID of the service stops it and keeps the MIB. The next assignment opens it again without a new provisioning. A new Alloc-ID for another service, or a Set of a value that `pon0` does not use, leaves the traffic running. A withdrawal for another service still reopens it. With [port-tcont.patch](port-tcont.patch) a Set may also move an existing GEM port to another T-CONT, and the service opens again on that Alloc-ID.

With `tconts` the handler also accepts what recorded OLTs send for every ONU: downstream-only GEM ports, the multicast interworking TP (281) with bridge port type 6, spanning tree, battery monitoring, a zero queue weight, a filter VID filled in later and rows for stacked tags. These are stored. Multicast is not forwarded, there is no battery, and `pon0` still drops stacked tags.

The router images add [olt-answers.patch](olt-answers.patch), because recorded OLTs also send what the original headers refuse. With `tconts` only:

| Request | Original answer | Router images |
| --- | --- | --- |
| Traffic descriptor (280) and a GEM port that names one | 4 and 3, no service | Stored. The OLT polices its own rates |
| GEM port with a queue of another T-CONT or an unknown queue | 3, no service | Accepted. The service has one queue |
| 802.1p mapper with several GEM ports or empty priorities | Accepted, but the service never opened | The GEM port of priority 0, or the only one there is |
| Ethernet frame size above 1522 in the same Set as the unlock | 3, the port stays locked | Accepted. `pon0` keeps its 1500-byte MTU |
| Scheduler pointer of a queue (277), Set with no attribute | 3 | Stored, 0 |
| Cardholder (5) and circuit pack (6) of each slot | 5 and 4 | Listed for the Ethernet, virtual and PON slots. A lock of a whole slot is refused |
| PON interface (263) as 0x8001 | 5 | Same as instance 1, and listed as 0x8001 |
| Multicast profiles (309, 310, 311) | 4 | Stored. Multicast is not forwarded |

The upload no longer lists an Ethernet or virtual port twice after the OLT writes to it. None of this grants a VLAN. The filter and the tagging table decide as before.

[port-filter.patch](port-filter.patch) covers rules in other places, again with `tconts` only. A VLAN filter on the subscriber port narrows the grant to what both filters list. A tagging table on the port of the GEM side has no equivalent here, so that connection gives no service, unless the table passes every frame as it is. A filter that lists a VID above 4083 is stored, and that VID gets no grant. Before, the first two were stored and ignored, and the refused filter made its connection look open to any VLAN.

The 802.1p priority has patches of its own, [priority.patch](priority.patch) for the model and [priority-tx.patch](priority-tx.patch) for the driver. The owner states a priority from 1 to 7 in the order, `laser-on vlan=600 priority=5`, or none. If the tagging table of the OLT writes a priority into the VLAN, that one counts. The driver then writes it into each frame, because the flow table of Linux forgets the priority of a VLAN. Without a statement a frame keeps what Linux gave it. With several connections, a mapper with one GEM port per priority leads to the port of the priority in use, and a row for one priority counts only if the service has it. The [test](../../tests/driver/test_priority.c) covers these choices and the bytes of the frame.

The owner receives every assignment through `apply()` and gives each Alloc-ID a T-CONT of its own, before the acknowledgement. The T-CONTs without a service send idle frames and an empty queue report. Otherwise the ONU would stay silent in upstream time that the OLT granted to it. The default Alloc-ID, which equals the ONU-ID, enters the table in the same step as the ONU-ID.

Any user can read `/sys/class/net/pon0/onu_offers` in the router images ([onu-offers.patch](onu-offers.patch)). It says what the OLT configured, also while no service opens, so that a page can name the VLANs to a person who does not know theirs:

```
offers=v1 connections=5 open=0 vlans=110,120,130,140,150 lost=-
```

`connections` counts the GEM ports in both directions that lead to a bridge port, without multicast. `vlans` lists the VLANs that their filters name, or the tagging tables where there is no filter. `open` counts the bridge ports that name none. `lost` lists the GEM ports of the service's mapper for priorities that the service does not have. Frames from the OLT on those ports are not received, and the kernel log names each once per session. An empty list is `-`. Without a line in O5 the whole answer is `offers=unavailable`. The [collector](rtl9607c_offers.h) only reads. It grants nothing, and the choice of the service never looks at it.

Frames that an OLT sends on a separate broadcast GEM port are not received. The driver names that port once in the kernel log. The IPv4 client therefore asks for DHCP answers to its own MAC address, and PPPoE answers always go there. An operator that broadcasts them anyway cannot be used yet.

The [connection tests](../../tests/driver/test_omci_links.h) use invented identifiers. They cover five services plus multicast, random command orders, assignments that arrive late, ambiguous configurations, full tables and random commands in both message formats. In a separate check on the PC, the four sessions recorded by [odi-oss](../../docs/RELATED-PROJECTS.md) end with the expected connection in the router images. Without the patch above two of them end with none, and a third lacks two of its five services.

The [fuzz test](../../tests/driver/test_fuzz.py) sends damaged and random PLOAM messages, OMCI frames of both formats and tagging rows to the driver, across resets and new sessions. It takes its corpus from the other protocol tests and uses fixed seeds. A second model of the ONU, written from the standards, decides what each message may do. A message it rejects must change nothing: no state, no key, no table and no laser block or release. The laser control and the registers are models on the PC, so this says nothing about real light.

It found that a tagging row this ONU cannot follow could leave a later row open, although the OLT's table never reaches that row. [tag-rows.patch](tag-rows.patch) closes it in the router images. The recorded passive image keeps the original header.

#### Provisioning from a plan

The optional [provisioning layer](rtl9607c_provision.c) turns what the OLT configures into offers. The board owner describes the hardware once in a [data plan](rtl9607c_plan.h):

| Member | Meaning |
| --- | --- |
| `slot` | T-CONT slots for data, each with its queue position in the group of eight. An Alloc-ID takes the first free one and keeps it until it is withdrawn |
| `queue` | Downstream queues of the inventory and their selectors. A queue that is not listed takes the one with ID 0 |
| `rx_sid`, `tx_sid`, `traffic` | The one pair of streams for `pon0` |
| `shared_us` | Queue for data on the management T-CONT, or `~0U` to refuse such a service |
| `vlans`, `bare` | VLANs to use where the OLT states none |
| `settle_ms`, `retry_ms`, `retries` | Quiet time after a change, the pause between attempts and the attempts in one round. A round that opens nothing is followed by another after 30 pauses, so a connected line never stays without service for good |

1. Pass the row from `uf_provision_row()` to `uf_rx2_attach_queues`. It names no real connection.
2. Forward `apply`, `revised`, `claim`, `drop` and the queue stage to the functions of the layer.
3. After each committed change the worker waits `settle_ms`. It replaces the row with `uf_rx2_route()` and calls `offer`.
4. After detach call `uf_provision_stop()`.

`uf_rx2_route()` works only while no service is reserved, live or running, and the new row passes every check of the attachment. The controller, the queue adapter and the GMAC still verify the offer on their own. One Alloc-ID more than the plan has slots is acknowledged and gets no service. It gets the first slot that a withdrawal frees. The reservation of a slot is bookkeeping only. The table entry of a service does not come and go with it: an assigned Alloc-ID is in the table from its acknowledgement on, so its T-CONT answers grants with idle frames until a service uses it.

The [host and MIPS tests](../../tests/driver/test_provision.c) cover 20,000 random assignments over three slots, repeated revisions, every retry and each reason to refuse. In the [guest](../../tests/vm/guest_plan.h) the last recovery gets its service from the plan instead of the fixed routes. The board has no plan yet, because its slots, queues and timings are not measured.

#### Extended messages and recovery

Device identifier 0x0a uses a 48-byte frame. Identifier 0x0b uses a 10-byte header, up to 1,966 content bytes and four CRC bytes. Extended Create includes the execution mask only on parameter errors. Extended Set includes both masks only for failed or unknown attributes. A successful Create or Set has a one-byte result. The extended format is opt-in. The physical GMAC leaves the capability off. [Protocol tests](../../tests/driver/test_channel.c) check fixed CRC vectors, truncated frames, partial masks, frozen uploads and a conflict in the last content byte. The [channel](rtl9607c_channel.h) retains independent replies for both baseline priorities and for the extended format. Only an exact retry returns the saved result without applying changes again. Replacing the management port or leaving O5 clears the history.

Before `reserve`, a pending PON data mapping returns `-EAGAIN` without changing the CAM or VLANs. The scheduler can also return `-EAGAIN` from `reserve` on contention before it changes hardware. The controller returns `-EINPROGRESS` and retries after 50, 100 and 200 ms. Each attempt rechecks the generation, session, mapping and lower link. Repeated offers cannot extend the retry budget. Exhaustion retires the generation. Detach cancels pending work. No optical restart or uncertain write is retried.

#### Reading a provisioned service

The controller checks the data RX attribute at the RX stream index and the TX GEM at the TX stream index. These direct reads run after publication before carrier, on a repeated offer, around OMCI operations and in the periodic watchdog. No CAM command runs against a published data entry. An inconsistent offer retires its generation. Closing it cannot revoke a newer offer. A fault in the watchdog or management checks stops the session. After the scheduler quiesces the streams, removal verifies ownership before clearing either CAM entry. An uncertain result requests quarantine. The separate VLAN readbacks cover the active grant. The direct checks cannot attest to the full CAM contents. Hardware behavior remains unverified.

`uf-gpon binding` reads the administrator-only `/sys/class/net/pon0/onu_binding` attribute. The snapshot uses RTNL, checks the resolved service against the active binding and rechecks liveness before returning. It performs no hardware reads. In automatic mode the management queue must be accepting the same session, SID and management GEM. A detached or inactive service reports `binding=unavailable`. The line contains no subscriber serial, MAC address, SLID, key or OMCI payload.

The [offline checker](../offline.py) takes `--olt openwrt/examples/olt.json --onu openwrt/examples/onu.status` from the repository root. The synthetic ONU record comes from the guest. Epoch, revision and generation are local to the ONU. The operator must match readings from the same service and time. The OMCI field records the wire format of the last committed path change. Reads and cached retries leave it unchanged. Encryption defaults to unknown and requires a separate scheduler observation for the current generation. Capability flags and a configured key ring cannot establish it. Unknown encryption makes the comparison incomplete even if the OLT reports clear traffic. The virtual GEM device supplies an independent clear indication for the recovery trials. No board backend supplies this observation yet.

A provider claiming a known state must implement `read_encryption`. The reader fills an independent sample bound to the epoch, revision, generation, ONU-ID, Alloc-ID, GEM and RX/TX SIDs. The [driver](rtl9607c_onu.c) checks the live generation on both sides of that read. It compares the sample after programming, again after the gated CAM and GMAC checks, after publication before carrier, and during revalidation. A missing reader permits only an explicitly unknown state. Sysfs never calls the reader.

The optional [GEM reader](rtl9607c_gem.h) uses the exclusive [queue mapping](rtl9607c_qmap.h) under RTNL. The owner pins the scheduler, callbacks, routes and status source through release. Its callback must return fresh, complete data engine observations with a CLOCK_BOOTTIME timestamp in nanoseconds taken during each call. It receives no expected service values. The owner supplies a measured upper bound for the whole operation. The check can reject a late return but cannot interrupt a stalled bus transfer.

The reader checks the gated or live queues on both sides of two observations. Between the observations it reads the RX decoder and TX GEM directly, then repeats in reverse order. Those words establish the traffic type and GEM association only. The reader makes no CAM request and writes no register. Both samples must identify the same reservation, agree on clear or active status and finish before the deadline. An unknown indication returns `-ENODATA`. A failure leaves the output untouched. The ONU driver compares the observed state against the offer. The MIPS build checks the reader as a separate object and leaves it out of the passive image.

The RX2 owner can call `uf_rx2_measure_gem` under RTNL for a fresh measurement while a reservation is published. The result carries the observed engine state and four CLOCK_BOOTTIME timestamps in ns. A failure leaves the caller's buffer unchanged. A known state that disagrees with policy remains visible to the caller for comparison. The operation grants no access. The passive image has no board-specific engine reader. Reading `onu_binding` makes no hardware request.

The optional `--gem FILE` argument to `test_vm.py` exports the three timed readbacks after supply, isolation and supervision failures. The [checker](gem_history.py) matches each measurement to the recovered grant and to the interval from route withdrawal to the next IP readiness report. These comparisons use a guest that never suspends. Older captures can still be replayed without this export. See the [service series example](../examples/service-series.json) and [comparison guide](../../docs/bench/PREPARATION.md) for a separate test of aligned OLT and ONU records.

The [guest](../../tests/vm/fixture.c) injects 15 distinct readback faults in each of four phases and rejects the retired generations. It separately checks an absent reader, an active indication and a change in the simulated engine during service. The [virtual status source](../../tests/vm/tables.h) additionally exercises 24 failed queue reads, eight direct read errors or changes and six invalid timestamps on a live path. The host requires the resulting `gemstatus=v1` line at the corresponding checkpoint before exporting data. Its five-second allowance is specific to emulation. These checks do not exercise a physical encryption engine. The [profile comparison](../omci_profile.py) checks request structure against ten classes and a declared inventory. See the [bench guide](../../docs/bench/BENCH-GUIDE.md#omci-profile-before-the-bench) for its scope.

LuCI reads `/sys/class/net/pon0/onu_service` for the phase, management state, MIB counter, queue occupancy and data binding. Inconsistent snapshots show no reading. These tests do not establish optical power, authentication, traffic encryption, that a particular operator's service fits the [subscriber side model](#subscriber-side-model) or interoperability with a physical OLT.

### OLT profile visibility

The archived UF-WIFI web applications for 4.0.4 and 4.11.1 both contain four OLT profiles. Both read the `vendorSelection` capability from the device feature data and default it to off when missing. Initialization returns before adding the GPON menu if the flag is off. The web server binaries contain the corresponding feature and profile field names. This establishes a software condition for displaying the menu. These files do not establish the running flag value, an optical hardware restriction or successful interoperation with a particular OLT.

To repeat the check from this repository using the original PC's local archives in the parent directory, run the command below. It checks both archived firmware slots. It reads no live device, runs no vendor executable and never changes settings.

```sh
python3 -B tests/factory/check_init.py --archive-root .. --stock --profiles
```

The native driver has no dependency on this UI or an OLT brand list. Its [subscriber side model](#subscriber-side-model) follows the standard entities and refuses what it cannot carry. Ubiquiti's [third-party OLT guide](https://help.uisp.com/hc/en-us/articles/22591874267671-UISP-Fiber-Supported-Third-Party-OLTs) excludes the UF-WIFI from its tested scope. Its [UF-WIFI guide](https://help.uisp.com/hc/en-us/articles/22591891011351-UISP-Fiber-Configuring-the-UFiber-WiFi-ONU-UF-WIFI) describes controller-side configuration of the Ethernet ports and VLANs. An actual interoperability test needs the site's OLT model, software release and approved service configuration.

## Stock firmware identity editor

The standalone [onu-id](onu-id) script runs only in an authenticated administrative shell on **stock UF-WIFI v4.0.4.1137-c37.190905.1243**. It is separate from the read-only Linux monitor and is excluded from the OpenWrt image. Keep the fiber disconnected. Use the values assigned to this unit by the technician responsible for the OLT.

Place the script in a private RAM directory on the stock unit and use a private console with logging off. From that directory, run `sh onu-id status`, then `sh onu-id set` to edit both fields. Values are entered at hidden prompts. Use `sh onu-id set serial` or `sh onu-id set mac` for one field.

* The first prompt sets the GPON driver's ONU serial. Enter the four vendor characters followed by eight hexadecimal digits representing the four vendor-specific bytes in [ITU-T G.984.3](https://www.itu.int/rec/T-REC-G.984.3/en).
* The second prompt sets the Linux `pon0` interface MAC. Enter six colon-separated hexadecimal pairs. The address must be unicast and unused on the unit. LAN, Wi-Fi and the inventory tag are independent.

The editor requires O1, RX reported as `-inf` and `pon0` down. It never initiates activation. It checks readback after each change and attempts rollback on failure. `sh onu-id status` reports `verified` for a matching override, `no override` for an unmanaged field, `unavailable` for an unreadable field or `changed externally` for drift. It keeps originals in an owner-only record in `/var/run` for this boot. Run `sh onu-id restore` to restore all edited fields. If rollback cannot be confirmed, leave the fiber disconnected and reboot.

The editor makes no flash changes. The stock software may reset volatile values. Offline tests used simulated Realtek responses. A local readback cannot confirm the serial sent on the fiber, acceptance by the OLT or forwarding through `pon0`.

## Reading the output

Use the verified RAM console with the fiber disconnected and Wi-Fi off. The driver reads only on request. It rejects all-ones bus responses before applying any bit masks, including on the verification reads. The largest counter value with the reserved bits clear remains valid.

| Board command | Result |
| --- | --- |
| `uf-gpon dma` | Read the administrator-only `onu_dma` snapshot of OMCC queue counters since controller creation |
| `uf-gpon ingress` | Read the administrator-only `onu_ingress` snapshot of accepted, stale, inactive and rejected PON frames on the in-band Ethernet ring |
| `uf-gpon data` | Read the administrator-only `onu_data` snapshot of posted, completed, discarded and pending PON TX descriptors, full queue events and errors since GMAC ring allocation |
| `uf-gpon gtc` | Read cumulative automatic O5 entries, TO1 expirations, events handled by polling and interrupt route failures from `onu_gtc` |
| `uf-gpon guard` | Read the protection state, last monitored trip, phase and cumulative count for this controller |
| `uf-gpon binding` | Read the active data service without subscriber credentials |
| `uf-gpon wan` | Count IPv4 addresses on the local 802.1Q upper for VID 600 and read its ifindex, permission, service generation, administrative state, carrier and stale IPv4 block. Requires network administration privileges. |
| `uf-gpon irq-status` | Check the switch IRQ number, polarity, mask and successful test count |
| `uf-gpon irq-test` | Test the switch interrupt using the LAN link latch with the GPON lane off |
| `uf-gpon activation-check` | Read the profile status, lane, reset, clock and burst settings, and controller state when available |
| `uf-gpon identity test` | Test the configured serial in a separate simulated session |
| `uf-gpon diagnose` | Human-readable MAC, port 5 and reset summary. Downstream fields appear only after a coherent, ready reading |
| `uf-gpon snapshot` | One JSON sample using the same decoder as the local service |
| `uf-gpon ports` | Raw port masks from the driver |
| `uf-gpon status` | Raw MAC and reset fields from the driver |
| `uf-gpon init-check` | Read lane 0 mode and reset flags from the board. This never starts or resets the MAC |
| `uf-gpon pin-check` | Read GPIO routing, direction and data for pins 2 and 4 only |
| `uf-gpon clock-check` | Read 125 MHz, 155 MHz, GMII and interface clock controls, resets and burst inversion |
| `uf-gpon tx-check` | Read burst overrides, TX disable timing, output enables, signal detect and loss-input configuration |
| `uf-gpon test-reset` | Exercise controller initialization, reset and downstream decoding against a RAM register model |
| `uf-gpon serve` | Run the optional local ubus service in the foreground until interrupted |

For `diagnose` and `snapshot`, exit status 0 means a complete reading, 2 means an unsupported revision or unconfirmed reset, and 1 means the driver data was missing or inconsistent. Exit status 0 makes no claim about internet access.

| Field | Interpretation |
| --- | --- |
| `active`, `link`, `forced` | Port masks for logical ports 0–3 and 5. A forced link bit does not establish optical synchronization |
| `version` | GPON MAC revision. The tested unit returned `0x11110320` |
| `rst_done`, `soft_rst` | Bits 8 and 0 of `GPON_RESET`. The expected ready combination is 1 and 0 |
| `ready`, `valid` | Reset readiness and consistency of the sampled fields. Neither confirms service |
| `state_code` | Four-bit ONU state field. It can be software-controlled |
| `opt_raw`, `cdr_raw` | Raw optical loss and clock recovery inputs. These are flags, not optical power measurements |
| `opt_en`, `cdr_en`, `opt_pol`, `cdr_pol`, `filter` | Enable, polarity and filter fields observed in hardware |
| `superframe` | A 30-bit counter. One reading cannot establish traffic |

### Check the startup state

Run `uf-gpon init-check` at the board console or use the following command on the host for three verified samples. Keep the fiber disconnected and Wi-Fi off.

```sh
python3 -B openwrt/gpon/guarded.py status --init-check --save
```

The driver verifies the chip and MAC revisions. It reads the five low bits of the first [SDS_CFG register](https://jameywine.github.io/realtek-registers/RTL9607C/register/SDS_CFG/) twice, with a GPON reset reading before and after. The driver rejects a bus error, an all-ones word or a change in the observed bits. The host compares the reset flags with each direct MAC reading. Normal status and ubus queries skip the extra mode read.

| Observation | What it establishes |
| --- | --- |
| `sds0_mode=0x1f` | The lane mode selector is off. Check mode preparation before investigating the MAC reset loop |
| `sds0_mode=0x08` | The selector is set to GPON. The lane clock and analog state remain unknown |
| Any other selector value | It differs from the mode used by the two factory GPON paths. Leave the lane untouched |
| `soft_rst=1` | A software reset request is active |
| `rst_done=0 soft_rst=0` | Reset completion is unconfirmed and the software reset request is inactive |

The console check exits with 0 only for mode 8 with reset done and software reset released. It returns 2 for other valid observations and 1 on missing or invalid data. The host also applies the consistency checks below. No result verifies optical power, transmission, registration or subscriber traffic.

### Clock and transmitter checks

Use the [host collector](controls.py) with the verified RAM image, Wi-Fi disabled and fiber disconnected. The first command reads the Linux clock rates, selector, reset and switch status, pin routing and GPIO bank fields. The second adds the SerDes digital configuration. Both commands leave all control bits unchanged.

```sh
python3 -B openwrt/gpon/controls.py --save
python3 -B openwrt/gpon/controls.py --digital --save
```

Each invocation checks the board, pin reservations, link count and hashes of the console tool, service and RAM test. It checks the test executable without running it. The collector compares three samples with the initial lane, MAC reset and switch state. A changed baseline, bad command status, incomplete data or invalid field stops the check. A difference between otherwise valid samples sets `stable` to false. With `--save`, the collector stores only parsed fields and image provenance under `private/reports/`.

The host exits with status **2** even when all readings agree. The physical reference, lane clock lock and transmitter inhibition remain unverified. An error returns 1. Each individual console query returns 0 on a successful read. None of these commands initiates a reset, claims a GPIO or starts GPON.

| Report section | How to read the fields |
| --- | --- |
| `linux_hz` | The [Linux clock framework](https://docs.kernel.org/driver-api/clk.html) reports the configured oscillator, CPU, memory and bus rates. The running device tree supplies the 25 MHz reference. These rates cannot establish GPON PLL lock |
| `pins` | Per pin, `gpio` is the routing bit, `dir` is the bank direction (1 means output) and `data` is the bank data bit. With GPIO routing clear, the direction and data fields do not describe the peripheral output |
| `clock_control` | `stop` is the clock-stop setting. `force125`, `force155`, `force_gmii` and `force_clk` are override selectors. Their paired values cannot establish frequency or lock. The `rstb` fields describe reset controls. `txdis_sel` selects TX disable. `ben_cfg_inv` is the interface's `CFG_BEN_INV` field |
| `tx_control` outputs | `txdis_oe` and `ben_oe` are output-enable fields. `txdis_inv`, `ben_inv` and `txsd_inv` are inversion controls, with `ben_inv` reporting `CFG_FRC_BEN_INV`. The two-bit `txdis_force` and `txsd_force` fields configure overrides for TX disable and optical signal detect |
| `tx_control` burst settings | `ben_force_mode` and `ben_force_value` come from [FORCE_BEN](https://github.com/jameywine/realtek-registers/blob/8da7fc70581e0d0be1adb1dde863e67c0b48692d/regfieldlist-rtl9607c.csv#L1443-L1445), a separate register from `ben_oe`. The value bit alone cannot establish an override. `ben_sync`, `ben_pdown`, `ben_pdown_inv` and `silent_ini` describe burst timing and power-down configuration. `txdis_delay` is a three-bit code with unconfirmed units |
| `tx_control` input overrides | `opt_los_force` selects the optical loss override. `opt_los_value` is its configured value. `opt_los_inv` and `cdr_los_inv` are inversion settings. Check these before interpreting any subsequent loss indication |

The [GPIO patch](linux.patch) uses the existing bank reader for direction and data only. It checks that pins 2 and 4 are reserved and rejects inconsistent samples. The switch queries check the chip revision, lane and reset before and after each group. They reject a reset in progress, an unexpected lane assignment or an all-ones bus response.

The clock query reads `WSDS_DIG_00` and `WSDS_DIG_1D`. The transmitter query reads `FORCE_BEN`, `WSDS_DIG_02`, `WSDS_DIG_03` and `WSDS_DIG_18` in that order, then in reverse. A change in any of the 22 selected bits invalidates the entire query. The host compares clock and pin readings on both sides of each transmitter query. The analog page, indirect commands and PON network processor registers remain excluded. A stable digital configuration cannot prove that the laser is off.

An unclaimed pin can retain bootloader settings. The [Linux GPIO documentation](https://docs.kernel.org/driver-api/gpio/intro.html) explains why the signal may be inverted between a GPIO controller and the device. A zero in the data field cannot by itself establish whether the transmitter is disabled.

### Compare the hardware across a simulation

```sh
python3 -B openwrt/gpon/controls.py --observe-simulation --save
```

This command includes the digital checks. The host records three samples, runs the pinned CPU-only test and records three more. It skips the test on an unstable baseline or when the burst override is selected, regardless of the value bit. It requires all parsed settings and controller readings to match. A mismatch returns status 1. A successful comparison still returns status 2 because the three physical conditions remain unverified. Samples can miss transitions between reads. Never treat this comparison as continuous monitoring of optical output.

### Three-sample check from the host

[guarded.py](guarded.py) verifies the image and running board before reading three samples. The [serial helper](serial_test.py) checks for changes in the reset bits, state code, raw loss inputs, polarity, enables and filter settings. For short captures it computes adjacent superframe differences modulo 2³⁰, accounting for counter wrap. A jump of half the range or more is ambiguous. Intermittent advances, ambiguous jumps and changing signal fields return status 2. A stationary counter alone can still accompany a complete reset reading. None of these patterns proves traffic.

The [ubus service](ufiber.uc) ships in the same RAM image. It starts only on request and publishes `ufiber.status` locally without a network listener or ONU identifier. Use `--ubus load` once to verify its checksum, start it and compare its response to the last direct reading. Use `--ubus check` if it is already running. No service code is copied over the serial connection.

The [bench readings](../../docs/bench/RESULTS.md) showed `RST_DONE=0` and `SOFT_RST=0`. No software reset was requested and completion was unconfirmed. The reader stopped before accessing downstream optical fields. The cause remains unknown.

## Initialization research

The [register map check](../../tests/factory/check_map.py), [startup analysis](../../tests/factory/check_init.py) and [optical module check](../../tests/factory/check_europa.py) inspect local files without executing vendor binaries. The original investigation used firmware 4.11.1 and two identical 4.0.4 slots from a private backup. The duplicate slots count as one observation. None of these external files are needed for the build.

The [PLOAM codec](rtl9607c_ploam.h) runs in the driver's local activation test and in controller events. Both archived kernels use six 16-bit values for the first twelve octets of a PLOAM message. The first byte of each pair occupies the high eight bits. The checker verifies the field layout and the loops for upstream automatic messages and downstream reads. The codec validates the outgoing frame CRC before packing. On receive, the channel requires a controller that drops messages with bad CRCs. The six values alone cannot prove message integrity. The read-only board binding leaves both hardware queues untouched.

- The factory control flow selects PON mode before initializing the MAC. An error path skips MAC initialization. On both releases the checker matches the array descriptor, lane index 0, field width, off and GPON selections, field write calls, delay slots and shared failure branch in both preparation paths.
- Two SerDes preparation paths reference switch and SerDes reset fields. The code includes two 10 ms waits and a poll at 200 µs intervals for up to 1,000 attempts. The electrical role of `FEP_V2ANALOG` remains unverified.
- In both versions, both SerDes paths increment the counter in the branch delay slot. A first positive poll at 1–999 clears the [125 MHz override selector](https://github.com/jameywine/realtek-registers/blob/8da7fc70581e0d0be1adb1dde863e67c0b48692d/regfieldlist-rtl9607c.csv#L1315) (`force125`, bit 4). A first positive on poll 1,000 skips this operation, as does exhausting the loop with zero readings. The [offline checker](../../tests/factory/check_init.py) verifies the field descriptor, zero argument, read-error branch and shared continuation. An already clear selector cannot establish whether this branch ran or the clock locked.
- In both lane helpers the early, late and exhausted cases reach the same [PON_INBW_LBOUND](https://github.com/jameywine/realtek-registers/blob/8da7fc70581e0d0be1adb1dde863e67c0b48692d/regfieldlist-rtl9607c.csv#L7238) field operation. The factory helper returns the result of that last call. An exhausted poll can therefore produce a success return even though the 125 MHz selector was never cleared. A failed register read or a failed selector change follows a separate error path. The checker verifies both MIPS delay slots and the common return sequence.
- Both factory paths pass 0 for the burst power-down enable and 2 for the TX disable delay code between the off and GPON selections. After GPON selection they reference the transmit and receive interface resets and burst output enable, then pass 0 for burst force mode before polling. The checker verifies the three arguments, including their delay-slot stores and common error branches. These operations occur at different stages. Comparing an idle board with those arguments helps locate differences but cannot identify a safe register sequence.
- The factory module parameters identify GPIO 4 as TXPWR, GPIO 2 as TXDIS, GPIO 8 as an interrupt and I²C bus 0. The RTL8290 helper requests mode 1, GPIO enable 1 and data 0 on both pins. The PON mode path also uses those arguments for pin 4. These are software arguments in the archived code. They do not reveal board polarity, startup state or physical inhibition.
- The MAC routine requests and releases reset, then checks completion up to 65,535 times. Both factory setters range-check the input and pass the original value to the reset field helper. This is a sample count. It gives no safe timing guarantee.

A separate exploratory reader once lost the serial console before returning any sample. The last register reached was unknown. That reader is excluded from this project. The current monitor uses only the fixed queries described above.

### Identify the driver selected by the factory script

The optional [metadata check](optics_metadata.py) reads a local backup and the factory startup script on the PC. Run the following command only if these three local files are available under the repository root.

- `work/uf-wifi-build/public-kernel.bin` contains the 4.11.1 uncompressed kernel.
- `work/uf-wifi-build/onu.squashfs` contains the corresponding read-only root filesystem.
- `private/stock-v4.0.4/UF-WIFI-32MiB-nor.bin` contains the private 32 MiB device backup. Keep it out of version control.

```sh
python3 -B tests/factory/check_init.py --stock --europa --optics-metadata
```

The checker validates the script hash and examines the [JFFS2 metadata](https://github.com/torvalds/linux/blob/master/include/uapi/linux/jffs2.h) of the config and hardware partitions. It skips file contents and rejects unsupported layouts, bad metadata checksums, unresolved entries and disagreements between the two partitions. The observed filenames select `europa_drv_8290.ko` in the 4.11.1 script. This comparison predicts the software branch for the archived filenames. It cannot prove the fitted optical chip revision, the calibration values, or the driver currently loaded by a different firmware. The script and modules are never executed.

### Factory optical profile

The [native reader](rtl8290_profile.h) runs at probe time on the UF-WIFI when the read-only device tree property is set, the lane is off and both reset bits are clear. It uses two fixed NOR ranges. It reads each 4 KiB block twice per pass to catch unstable reads. A temporary 240 KiB buffer holds one partition at a time. Before parsing each block on the second pass the driver compares it byte for byte with the first pass, including erased space. A change returns `-EAGAIN` and leaves the output empty. The kernel wipes the workspace on release. It resolves the latest root directory entry for `europa.data`, checks node and data CRCs and accepts only one complete zlib fragment per partition. A live `rtl8290b.data` entry prevents selection of this layout.

Each file must decompress to exactly 1,600 bytes. When the files match and the A4 length is valid, the driver keeps A0, A2, A4 and the three APC fields in private memory. Failed checks leave the profile unavailable. The driver exports only the result through `/sys/class/net/pon0/onu_optics`, `uf-gpon optics` and LuCI. Even `state=matched` reports `calibration=unverified`. The reader never writes to NOR or the transceiver. It has no path to enable TX.

Run the C reader against synthetic images or compare it with the independent Python reader on a local 32 MiB backup. The second command uses a private file outside the repository.

```sh
python3 -B tests/driver/test_europa.py
python3 -B tests/driver/test_europa.py --backup ../private/stock-v4.0.4/UF-WIFI-32MiB-nor.bin
```

### RTL8290 power-on checks

The archive checker matches both status comparisons in the 4.0.4 module and
both 4.11.1 modules. Each status byte is sampled twice, in reverse order on
the second pass. Before requesting power the controller references the
registered client and its matching adapter, checks the 0x55 address and
byte-read capability and tries the segment lock without transferring data.
MIPS requires the enabled SDA0 channel to belong to the RTL9607C switch
master at 0xb4 with SCL0. If the client has a device-tree node, its parent,
availability and address must also match. The owner serializes removal
with the entire attachment. References protect object lifetime only.
Every failed acquisition unwinds its references. Shutdown drops them even
when power removal is uncertain.

Each group of four status bytes uses one nonblocking segment acquisition.
The locked transfer is fixed to SMBus byte-data reads. A busy segment,
positive completion code, inconsistent sample or negative result aborts
the attempt. The inhibit and supply callbacks must never access the bus.
The controller does not retry, probe or scan. The owner's timing budget
must cover adapter timeouts and arbitration retries within a transaction.
The build checks the object imports and the fixed read command and sequence.
On the UF-WIFI the masters remain disabled and no
client is provided. The host tests use a synthetic status source. The
guest registers a virtual Linux I²C adapter and a dummy client. Its SMBus
callback rejects writes, other addresses, reordered commands and reads
while the IRQ route is open or the transport is running. It checks four
invalid bindings, contention during acquisition and each of the six
status passes, 24 invalid byte completions and four short stages.

Both masks must match before and after staging. Inconsistent samples return
EAGAIN. A bus failure preserves the underlying error. These are startup
indicators only. They cannot identify the chip, verify optical output or
substitute for the independent lock and TX inhibit checks.

### Optional I²C0 status client

The [status owner](rtl8290_status.c) is a separate MIPS object with
[an explicit board profile](rtl8290_status.h). The RAM monitor does
not link it. It has no platform probe, automatic discovery or address
scan. Reserving the client issues no optical transaction. Enabling the
master itself has side effects. The pinned bus driver enables its clock
and sets an extension bit at probe. Adapter registration precedes this
last write. The owner must wait for a fully initialized master and
serialize master removal with the entire reservation.

1. Verify the revision, wiring, independent inhibit, startup limits and
   meaning of both status bytes. Supply the actual switch device, an
   exact channel firmware node, address and qualified clock rates.
   The only supported candidate is the existing reader at `0x55` on
   I²C0. The channel must specify its frequency. The ten-bit divider
   must represent the requested ratio exactly. The MIPS path also
   checks the live clock rate, the single SDA0 channel, the default
   I²C0 pin group and absence of a second enabled master.
2. In process context outside RTNL, pass a zeroed claim to
   `uf_status_reserve`. The Linux lookup may also match a parent node,
   so the owner checks channel identity separately. The I²C core
   reserves one dummy client at the fixed address. Any collision fails.
   Do not supply a pre-existing client or a duplicated claim.
3. Under RTNL, call `uf_status_bind` with the controller and its
   calibration target. With the RX2 owner, use `uf_rx2_attach` as
   described above. It calls `uf_status_attach` with the optical scheduler.
   Other receive implementations must pass their own management
   operations to `uf_status_attach`.
   Keep the target private. The attachment rechecks the route and then
   calls the ordinary controller, which pins its own references, tests
   the segment and checks inhibition and power before status reads.
4. After controller detach call `uf_status_unbind` under RTNL. Leave the
   claim intact if this fails. Call `uf_status_release` outside RTNL,
   before removing the adapter or its provider module. A client already
   removed by the bus is reported as `-ENODEV` after dropping the retained
   references. Releasing a client does not reset a latched power fault.

The [route test](../../tests/driver/test_status_route.c) runs the MIPS checks with synthetic
firmware nodes and clock references. The [guest](../../tests/vm/guest_status_bus.h)
uses Linux software nodes, the I²C core and a virtual bus. Only the
guest build selects `UF_STATUS_GUEST`. Neither test supplies a physical
board profile or enables the masters in the published device tree.

### Optional GPIO supply backend

[The supply backend](rtl9607c_supply_gpio.h) accepts four distinct GPIO descriptors from a board owner with exclusive lifetime control. The two outputs request TX inhibition and supply power. Two separate inputs must report physical inhibition and supply state. The backend never requests lines by number, changes pin directions or releases TX. The owner must verify electrical independence, line assignments, polarities, timing and fail-safe behavior for the actual revision. Neither the archived script nor the virtual chip identifies this wiring.

1. Provide a zeroed `struct uf_supply_gpio` in the board context. Request already qualified descriptors, prove the assembly is off and inhibited, then call `uf_gpio_bind` under the owner's serialization. Pass each expected polarity explicitly. An absent, duplicate, wrongly directed, sleepable or polarity-mismatched line fails before any command. Preserve the descriptors and configuration through detach and all callbacks.
2. Use `uf_gpio_inhibited` in the calibration guard and `uf_gpio_powered` in the supply guard. The owner must resolve its context even at the initial off check, before the controller copies the optics operations. Do not use an output latch as input. Forward `power` to `uf_gpio_power` with the controller's absolute boot-time startup deadline. The controller must still call shutdown on any failure, including a write that changed the supply despite returning an error.
3. Call `uf_gpio_assert_inhibit` on hold and immediately on halt. The first command or feedback error stays latched for this binding, including when the halt callback has no return value. Shutdown still sends the cutoff request. The owner remains responsible for stopping DMA, gating the data path and maintaining the independent electrical interlock. Never recycle the binding after a failed shutdown.
4. Derive `rise_us`, `fall_us` and `poll_us` from measured limits. The first two bound the individual power callbacks. The third limits the requested wait between feedback checks. A sample reaching its deadline fails. The existing startup, settling, total shutdown and supervision checks also apply. Linux scheduling can delay the actual wait.

[The MIPS build](../build.sh) compiles a standalone object and checks its GPIO imports while excluding it from the monitor. [The shared tests](../../tests/driver/test_supply_gpio.c) use a synthetic clock and pins. [The guest](../../tests/vm/guest_gpio.h) registers an isolated Linux GPIO chip and connects the feedback and power operations to the virtual controller. Its callbacks model synchronous edges. The monitor still reserves its optical pins and has no board binding.

The [calibration fixture](../../tests/vm/guest_calibration.h) calls `uf_gpio_calibration_check` for each sample around approval and each transfer. A successful power acknowledgement records the original startup deadline. The check reads inhibition, power and inhibition again. It rejects late observations, a clock moving backwards and any change to the deadline. Halt, cutoff or a failed sample invalidates the remaining checks for that startup. The host and MIPS tests use synthetic pins for all 16 polarity combinations. Physical line assignments, delays and calibration limits remain unknown.

### Order to keep the line up

The optional [session owner](rtl9607c_session.c) attaches, waits for the receiver and starts, then repeats this after a failure. Only the [line owner](#one-owner-for-the-whole-line) uses it. The order must come from there through `uf_session_order()`, never from a probe or an opened interface.

| Rule | Behavior |
| --- | --- |
| Everyday causes | Those the owner lists in `retry`, within timeout, signal, frame, OMCC, activation, watchdog, deactivated and data service. The wait doubles from `first_ms` to `max_ms` |
| Order of the OLT to stay silent | A restart may follow, but it only listens until the OLT lifts the order |
| Any other fault | Such as a burst alarm, the supply, the lane or a laser chip that does not answer. The line is confirmed dark first. The wait doubles from `rest_first_ms` to `rest_max_ms`, 5 s to 60 s in the fiber image, because a laser with a real fault may disturb other customers on the same fiber |
| End of the order | An unconfirmed shutdown, a blocked reservation, a line attached by someone else or the limit of restarts |
| Two counts | Starts without light do not raise the wait after a fault. The restarts shown on the page count both |
| Count of the waits | Returns to zero after `stable_ms` in O5 |
| Withdrawal | Detaches the controller and cancels the pending work before it returns |

A bus error can leave the isolation of the switch ports unconfirmed, and then no session starts. The next opening of the fiber line ([rtl9607c_fiber.c](rtl9607c_fiber.c)) clears both directions again and releases them only after a correct reading of all ports. The [test](../../tests/driver/test_fiber_isolation.py) breaks every transfer of the separation in turn. Before, only a restart of the router helped.

The data path of the last service can also stay reserved, because its queue did not empty within 50 ms or a transfer was lost. The session then ends. When the line is closed for the next order, [rtl9607c_rx2.c](rtl9607c_rx2.c) finishes that stop. By then the controller is detached and the laser confirmed dark. It separates the switch ports, closes the stream, waits for the frames of the GMAC, empties the queue, parks the stream, takes the VLANs back and reads the whole VLAN table. Only if every step is confirmed can the line open again. Otherwise everything stays reserved and the next close repeats it. The [test](../../tests/driver/test_settle.py) loses transfers at every step of the stop and of the release.

The bus of the laser chip can also be silent for longer than all tries of a stop, about 25 ms. The chip then keeps its laser enabled behind the two pins, and no later reading finds it off. The close therefore switches the chip off and resets it once more, but only while both pins read off. The line is free only when the chip itself then reads dark. The [test](../../tests/driver/test_outage.py) silences the bus for 0 to 120 ms. This expects a chip that answers while its supply pin is off, and only a board can confirm that.

A start without light, or with a loss still latched from before, is recorded as `signal`. The owner may then try again. The same holds when the light goes away between two checks of the start. While the line runs, the owner looks five times per second, so it notices within 0.2 s that the controller went dark. None of these members has a default. The [host test](../../tests/driver/test_session.c) runs the real worker on a simulated clock. The [guest](../../tests/vm/guest_session.h) loses the light, gets the same service back and then withdraws the order.

### One owner for the whole line

The [line owner](rtl9607c_uplink.h) joins the pieces described in this document: pins, supply, RTL8290, lane, MAC, OMCI stream, data path, provisioning and session. It supplies every callback that they ask for. Only the [fiber image](#fiber-image) links it.

| Call | What it does |
| --- | --- |
| `uf_uplink_missing()` | Lists the board values that are still absent, as ten separate bits |
| `uf_uplink_open()` | Refuses with `-ENODATA` and names each absent group before it touches a pin. Otherwise it claims everything and leaves the line dark |
| `uf_uplink_order()` | Up powers the optics and registers with the OLT. Down is final until the next order |
| `uf_uplink_close()` | Undoes the steps in reverse. After an error the rest stays held and dark, and the call may be repeated |

**GPIO 2 goes low in one place, `uf_uplink_resume()`.** It first checks that the controller runs and holds a staged state without a trip, that the feedback reads inhibited and powered, and that the burst settings of the transmitter are the expected ones. Every other path ends with GPIO 2 high.

The owner also writes what the MAC needs to register and what no other piece wrote:

1. Before each start, the [packet buffer](rtl9607c_ponip.c) of the PON: two areas of 1 MiB in DRAM, the transmit scheduler, the SID of OMCI, one queue for each T-CONT of the plan and port 5 of the switch. Every stream stays closed until its own gate opens it.
2. After the reset, the [MAC settings](rtl9607c_mac.h) under their write key, the two messages that the MAC sends by itself, and the release of the burst override and of the forced 125 MHz clock. The lane gets a second reset in GPON mode.
3. The step from O1 to O2, taken only once downstream frames arrive before `frames_ms`. Without frames, or while the lane reports no ready flag or loses it again, the start ends with the cause `signal`, so the session owner may retry.
4. The burst header and the response delay before each state change. The pre-assigned delay applies in O3 and O4 only. What did not change is not written again, so O3 to O4 costs no access.
5. The [lane values](rtl9607c_serdes.h) of revision 2, which the factory code selects for this chip. One that reads back otherwise is logged and tolerated, as the factory never reads them. The lane mode and the burst override must stay. A packet buffer or MAC setting that is refused names its register in the log.

The [timing test](../../tests/driver/test_mac.c), the [lane test](../../tests/driver/test_lane.c) and the [owner test](../../tests/driver/test_uplink.c) run on the host and as MIPS programs. The owner test fails each call of the opening, the closing and the lane preparation once. The [guest](../../tests/vm/guest_uplink.h) takes the owner from refusal through O5, two losses of light and the closing. `check_mac.py` interprets the factory kernel and compares its MAC words, messages, lane fields, burst headers and delays with these files. `check_ponip.py` does the same for the packet buffer: 11,736 bits in 529 words agree, whatever the registers held before. The [buffer test](../../tests/driver/test_ponip.c) refuses each access once.

Known differences from the factory driver:

- It also resets the whole switch at the start of the lane. That would cut Ethernet, so this driver leaves it out.
- It changes four flow control limits of the switch (0x23200 to 0x2320c) in GPON mode. This driver keeps the values of the LAN. That may cost speed, not registration.
- After a loss of light in O5 it waits in O6 for the OLT to call the ONU back. This driver goes dark and registers again, which takes longer.
- It adjusts the laser in ways that depend on the bench: the current limits, a repeated offset calibration, the power report to the OLT and the shutdown of the chip. They are not copied, because nobody has measured their effect.

- `uf_uplink_close()` works with the GMAC open. While a mapping or an interrupt of the PON is still pending it returns `-EBUSY`.
- Without light each attempt holds RTNL for up to `frames_ms`. Keep that value small.

### Values from the factory driver

The [board description](rtl9607c_fiber.c) fills in every value that the line owner asks for. The factory modules supply them, so none waits for a measurement on the bench.

| Group | Value | Source |
| --- | --- | --- |
| Laser chip | Reset, profile, offset calibration, burst mode and temperature steps in [rtl8290_start.h](rtl8290_start.h) | Laser module |
| Light signal | Alarm active high. The bare level of the input is logged when it changes and decides nothing, because nobody has read it here with light | Laser and GPON modules |
| Line | Most significant bit first, SID 127 and T-CONT 31 for OMCI | GPON module |
| Bus | I2C0 at 100 kHz, chip identity `0x8290`. A failed byte is asked again up to four times over 3 ms, except the reset. For the readiness bytes, see [ready-retry.patch](ready-retry.patch) | Laser module and the test on the board |
| Queues and T-CONTs | 8 T-CONTs with 8 queues each | GPON module |
| Time limits | Ours. The factory has none | Wide compared with the factory waits |

[check_start.py](../../tests/factory/check_start.py) interprets the factory laser module on the PC and compares every register change and wait of eight start-ups with `rtl8290_start.h`, for firmware 4.11.1 and 4.0.4. It uses invented calibration data. One order differs from the factory: GPIO 2 keeps the transmitter blocked during the whole start of the chip. The effect on its offset calibration is not tested on the board.

### Fiber image

`bash openwrt/build.sh --fiber` builds the RAM router with the line owner and one [switch](rtl9607c_panel.c). See [how to use it](../README.md#fiber-image). The build of every other image fails if any of these objects is linked.

The switch is the file `uf_fiber` in debugfs, readable and writable by root only. It accepts two orders, `laser-on vlan=N` and `laser-off`, and refuses any other text. `laser-on` may end with ` password=` and ten bytes in hexadecimal. A stop that cannot be confirmed keeps the line reserved and dark. Before the first transfer the driver selects the pins of the I2C bus of the laser chip. The bus can probe before the pin controller, and a kernel without modules then ignores the missing pins, so the chip reads as zeros. [i2c.patch](i2c.patch) also makes the bus wait before it first looks for the end of a transfer, and takes the end and the missing answer from one reading. The [test](../../tests/driver/test_panel.c) checks the parser character by character and every failure of the owner.

A read gives one line, also while a start or a stop holds RTNL for seconds:

```
fiber=v1 state=waiting error=0 ended=0 restarts=3 releases=0 registration=1 last=signal
```

`error` is the answer to the last order and `ended` the error that ended it. `last` is the cause of the last failed attempt since that order, in the words of `onu_guard`: `signal` is a line without light, and `none` a stop without a recorded cause. It stays while the next attempt runs. Only another order in progress makes the read fail, with `EBUSY`.

### Laser pins of the UF-WIFI

The [pin owner](rtl9607c_ufwifi.h) knows the three pins of the rev. A board. Only the [fiber image](#fiber-image) links it.

| Pin | Name in the device | Off level | Evidence |
| --- | --- | --- | --- |
| GPIO 2 | `txdis`, active high | High | The RTL8290 follows it on the board |
| GPIO 4 | `txpwr`, active low | High | Factory name and two public Realtek sources. Its cutoff is not measured |
| GPIO 30 | `chip`, active high | Released | The RTL8290 answers only while it is high |

1. `uf_ufwifi_claim()` drives GPIO 2 and GPIO 4 high, reads both back and only then connects the pads to the GPIO block. After a failure they stay high.
2. `uf_ufwifi_chip()` wakes the RTL8290 only while both laser pins read off. The waits are those of the [test on the board](../../docs/bench/LASER-PINS.md).
3. `uf_ufwifi_supply()` describes the wiring for the supply backend. It returns `-ENODATA` while `uf_ufwifi_missing()` still lists a value.
4. `uf_ufwifi_release()` lets the chip sleep and leaves both laser pins driven high.

**No function here drives GPIO 2 low, so this code cannot let the laser transmit.** The board has no input that reports the result instead of the command. The RTL8290 answers instead: it reads the transmit block at its own input, and its status shows whether the transmitter is off, blocked or open. The [board description](#values-from-the-factory-driver) supplies this witness and the times. Nobody has measured the light itself.

The recorded images reserve these pins, so gpiolib refuses the claim there. The [tree of the fiber image](../fiber/uf-wifi-fiber.dts) names them and drops that reservation. The [host and MIPS tests](../../tests/driver/test_ufwifi.c) fail every single access once. The [guest](../../tests/vm/guest_ufwifi.h) claims virtual pads through the real gpiolib and regmap.

### Supervising optical startup

An automatic scheduler must supply a positive `startup_timeout_ms`. The controller starts a boot-time clock deadline immediately before requesting power. The interval covers the initial profile transfer, the wait between attach and start, the checks on both sides of lane preparation and IRQ setup. The five-minute allowance in the diskless guest only accommodates emulation. The board has no assigned timeout.

The same owner must specify positive `settle_us` and `shutdown_timeout_us`. The minimum settling interval must fit strictly inside the startup limit. Before requesting power the controller checks TX inhibition on both sides of the off indication. Settling starts only after the first independent on indication. Each sleep requests at most 1000 µs before the next check of both signals. Scheduler latency may extend the sleep. The final check and the startup deadline still apply. No profile transaction runs during the wait. The synchronous path holds RTNL, so the owner must bound the wait and provide an electrical interlock between samples.

The watchdog starts when attachment succeeds, even before an IRQ exists. It checks TX inhibition and independent supply feedback while the owner has yet to start. Its next check uses the shorter of 50 ms and the remaining startup interval, rounded to kernel ticks. The start path also tests the deadline synchronously. After IRQ setup the regular watchdog takes over. The fast `powered` and `inhibited` callbacks must use independent feedback without optical I²C transactions. A stalled callback or scheduling latency can delay shutdown. The owner must bound individual operations and provide independent hardware protection.

RTNL may be held elsewhere for longer than the supervision limit. The watchdog and the interrupt thread wait for it at most 20 ms at a time. If the limit has expired meanwhile, they call the optional `cut` callback, which only asserts the inhibit and needs no lock. The [board owner](rtl9607c_board.c) connects it to the inhibit output. The complete shutdown, its two readbacks and the record still follow under RTNL. While a worker cannot run at all, only the hardware can turn off the light. A check that meets this inhibit in the middle records `watchdog` and not a wrong receiver reading, so a restart may follow.

An automatic scheduler must also provide a positive `supervision_timeout_ms`. Entry into O2 arms this deadline in boot time. The watchdog aims to run at least twice within the interval, subject to kernel tick resolution and the existing 50 ms and TO1 limits. Only a full pass with frame progress, successful GTC dispatch and valid paths may renew it. IRQs and traffic cannot extend the interval.

The GMAC service check and OMCC queue admission read the atomic deadline without RTNL. On expiry the first observer latches it until shutdown. The worker records `last=watchdog` and the phase when it can run. These checks cannot cancel work already admitted or revoke DMA ownership. The five-minute guest interval has no physical timing significance.

On shutdown the controller starts its cutoff timer before closing admission and masking the interrupt. A staged attachment can also fail before admission. The controller halts the line first, before it waits for any queue or worker, and `pon0` closes after that. It checks TX inhibition and requests power removal even after a failed check or an expired deadline. It requires two independent off readings with another inhibit check between them. An error or a final reading later than the cutoff limit blocks further attachments, including the explicit scheduler, for the controller lifetime. The timer detects a late return and cannot preempt a stalled operation. The [host and MIPS checks](../../tests/driver/test_supply.c) use a simulated clock to exercise both boundaries. Detach cancels pending work even when no IRQ was requested.

The administrator-only `onu_guard` attribute reads controller memory under RTNL. `idle`, `prepared`, `running` and `blocked` describe supervision. The first monitored failure in each attempt updates `last`, `phase` and the saturating `trips` count. Phase 0 denotes a check outside the running session. A second fault during shutdown can set `blocked` while retaining the initiating cause. A new session preserves the previous observation until another trip. The fields contain no identities, measurements or credential material. They do not prove optical output or registration.

### Europa staging at optical attachment

The [controller](rtl9607c_controller.c) requires a closed switch path, TX inhibition and independent confirmation that power is off before taking ownership. It checks power after enabling the supply and after applying the profile. The [start path](rtl9607c_rxtx.c) rechecks power, isolation and the staged data, calls `prepare_lane` under inhibition, then verifies the result before starting an epoch. A busy switch IRQ or wrong polarity triggers shutdown without taking ownership of the IRQ. Shutdown attempts power removal even after a failed inhibit check. Unconfirmed shutdown blocks further optical attachments for this controller.

Attaching an optical scheduler on any architecture requires a board-supplied
`uf_eu_target`. The controller passes the matching factory profile to
`uf_eu_apply` before publishing the conduit. No application occurs at probe.
The owner must already hold a hardware TX inhibit, maintain exclusive control
and validate the actual chip revision and board limits. The synchronous
status callbacks return zero on success. Both `stage` and `readback` must
return exact logical counts of 256, 256, 125 and 3 bytes respectively or a
negative errno. A short or oversized stage fails before the next bank.
The backend must translate A0, A2, A4 and APC inputs into its
own operations. These arrays are not an I²C register map.

The backend must support independent, non-destructive readback. The driver
compares A0, A2, A4 and APC with the profile, then reads the four banks
again in reverse order. This catches a change to A0 while the first pass
is visiting later banks. The two scans do not guarantee an atomic snapshot.
The transaction checks inhibition, supply feedback and the deadline at 22 boundaries, including before
each status byte, each stage, each readback and at completion. Before
readback every destination byte is set to the complement of its expected
value. A missing byte therefore fails even if the backend claims success. The owner must invalidate partial state on abort,
keep emission inhibited and requalify the line independently on every start.
Passing the comparison does not establish power, lock or calibration.

For calibration the controller retains only the readback, supply and inhibit checks,
context and status client. The owner must keep these and the separate
line control callbacks valid until
detach. Immediately before lane preparation and again after it, the controller repeats
the two status passes and both profile scans without calling any staging
operation. Each recheck has 18 guard checks. The second finishes before the
controller requests the interrupt. Once running, the inhibit callback
must provide fast hardware feedback without using the optical I²C bus.
Detaching before start or failing the recheck calls the owner's halt
operation. A failed start cannot retry with the same staged state.

Two memory backends exercise this path. The host test in test_europa.c
accepts a private NOR backup. The diskless VM in vm/fixture.c uses only
synthetic NOR, injects inhibit loss during each of eight status reads on
successive attempts, then corrupts the final APC byte. A separate attempt
changes the last byte of A0 between the two scans. The guest checks
that the conduit stays detached and start fails, then retries with clean
readback before running the IRQ and traffic tests. The physical UF-WIFI
still lacks a transceiver backend. Neither test qualifies laser output.

### Optional volatile calibration adapter

The [calibration adapter](rtl8290_calibration.h) implements `uf_eu_target` for
a revision whose owner has confirmed a byte-preserving layout with independent
readback. A board requiring arithmetic conversion, undocumented writes or
nonvolatile programming needs a different backend. No physical layout is
provided. The RAM kernel contains no instance of this adapter.

1. Under exclusive ownership, call `uf_cal_bind` on a zeroed adapter and a
   zeroed target before binding the status client. Keep both alive through
   detach. The adapter copies the layout and callbacks. Validation requires
   ordered coverage of A0, A2, A4 and APC, with lengths 256, 256, 125 and 3.
   Each span selects a bounded window and a byte offset. Destinations may
   be discontinuous but must be disjoint. Window IDs are local to the owner.
2. Supply fast independent inhibition feedback, approval of the profile and
   revision, and a sampling callback that enforces the startup deadline.
   The adapter checks the observed revision and both interlocks before and
   after approval, then before and after every successful transfer. It
   splits spans at page boundaries and the owner's byte limit. The transfer
   callbacks must return the exact byte count or an error.
3. A changed input, a short transfer, a changed revision or missing feedback
   stops progress. The private input copy is wiped on failure and after the
   final successful write. The controller compares independent reads in
   both orders. Only a new attachment can stage again. On abort, the owner
   invalidates the destination through `discard`. On halt, the owner must
   invalidate the volatile destination and call `uf_cal_retire`, even if
   the profile was accepted. The adapter has no hardware enable command.

The [guest-only layout](../../tests/vm/calibration_map.h) interleaves two banks across
four RAM windows. The [fixture](../../tests/vm/guest_calibration.h) compares all 640
bytes directly against the source, checks 384 untouched bytes, exercises
14 faults and checks cleanup after shutdown. Run [test_calibration.c](../../tests/driver/test_calibration.c)
through `test_shared.py` for host and MIPS coverage. No test establishes the
revision, wiring, current limits, calibration or optical power of a board.

### Transceiver control and calibration

The [transceiver adapter](rtl8290_transceiver.h) couples the GPIO supply to
the volatile calibration transaction. The diskless guest uses it on every
automatic start. The MIPS build checks its kernel imports separately and
keeps it out of the passive images. The [board map](transceiver-map.json)
still has no confirmed electrical measurements or component revision.

1. The exclusive board owner supplies a bound, idle GPIO backend, a verified
   volatile layout, a minimum settling interval and a separate, immutable
   reference for this unit and revision. Keep these and the factory input
   alive through detach. Call `uf_trx_bind` on zeroed storage before
   reserving the status client. A supply can belong to only one adapter.
2. In the power callback, pass the controller's factory profile and
   absolute startup deadline to `uf_trx_start`. It rejects an aliased
   reference or any difference in the 640 logical bytes before requesting
   power. The first confirmed supply feedback starts the quiet interval.
   The controller must still check `powered` and wait for settling.
3. The owner provides independent revision and interlock observations and
   validates component limits in `approve`. The adapter checks the source
   against the same reference and brackets each observation with fresh GPIO
   checks. The controller compares actual destination reads before and after
   lane reset. No readback is synthesized from the reference.
4. Call `uf_trx_halt` first in the halt callback. It requests inhibition and
   discards any active profile. The owner's bounded `discard` must work
   after a lost acknowledgement and with the status bus unavailable.
   `uf_trx_stop` requests cutoff even on error. Failure to confirm discard,
   inhibition or cutoff blocks reuse. The controller separately verifies
   shutdown twice. The adapter has no operation to release TX.

[The integration tests](../../tests/driver/test_transceiver.c) exercise all 16 polarities,
each possible single-byte position, an early transfer, lost acknowledgements,
source and destination drift together, and a failed discard. Run them from
the repository root with `bash tests/run.sh`. Only the guest supplies
the synthetic reference, window mapping and virtual GPIO chip for Linux.
The two copies of the factory file alone cannot qualify a reference.

### Offline RX telemetry correction

Run [the RX comparison](rx_calibration.py) on an existing record of a
receiver with TX inhibited. It needs no OLT session or TX readings.

```sh
python3 -B openwrt/gpon/rx_calibration.py openwrt/examples/rx-calibration.json
```

The [example](../examples/rx-calibration.json) is fictional. Use local labels,
an instrument certificate valid on the observation date, and decimal strings
in dBm or dB. Times are nanoseconds on one aligned monotonic clock.
`uncertainty_ns` bounds each timestamp including clock alignment.
`uncertainty_db` must cover the uncertainty of the comparison at the same
reference point. Use the instrument's RX range, uncertainty floor and
minimum guaranteed window. Each window must contain the ONU reading even
at the stated timing uncertainty. Missing observations stop the calculation.

Supply 4 to 64 pairs, with at least two distinguishable levels in each
phase. The `adjustment` phase fits one additive correction. For every pair,
subtract the ONU reading from the reference and expand the difference
by its uncertainty. The midpoint of the two outermost endpoints minimizes
the largest possible absolute error. The later `validation` samples never
enter the fit and must stay inside its observed range. Both phases must
meet the declared tolerance without increasing their maximum errors.
Exit 0 reports the offset for these records only, 1 withholds it on a
failed comparison, and 2 rejects invalid input. The tool never changes
APC, writes to the device or certifies a physical calibration.

### Joining the transceiver, DMA and controller

The optional [board owner](rtl9607c_board.h) joins one bound transceiver, one
RX2 reservation and one controller. It supplies the controller's `power`,
`powered` and `halt` callbacks. It contains no register, pin, stream number or
timing, and the RAM image does not link it.

1. Bind the supply, the transceiver and the status client. Then acquire RX2.
2. Fill `struct uf_board_config` with the measured timings, the PLOAM bit order
   and the four lane hooks. Leave `calibration`, `irq`, `power`, `powered` and
   `halt` empty. `uf_board_bind` refuses a part that belongs to another
   controller, and timings shorter than the transceiver or supply limits.
3. Call `uf_board_attach` with the OMCC service, the scheduler and the queue
   profile. Leave `scheduler.optics` and `scheduler.management` empty.
4. After controller detach call `uf_board_unbind`. Then release RX2, the status
   client and the pins in that order.

On every stop the owner inhibits TX, closes both management DMA directions and
only then removes power. An unconfirmed DMA stop never delays the cutoff. It
blocks the next attachment and the unbind. The next attachment observes the
engine again and powers the module only after a confirmed stop. The controller
still fences and releases DMA memory by its existing rules.

The [PC and MIPS test](../../tests/driver/test_board.c) uses the real transceiver and supply code
with a model of RX2 and the controller. In the [guest](../../tests/vm/guest_board.h) the
three scheduler recoveries run through this owner. After the final stop the
console holds one `board=v1` record. Neither test provides evidence about the board. The
physical integration still needs the values listed in [PREPARATION](../../docs/bench/PREPARATION.md).

### Why a zero TX reading is inconclusive

The [optical module checker](../../tests/factory/check_europa.py) links the stock `_rtl8290_is_tx_disabled` helper to the same 276-byte function body in both 4.11.1 modules. It verifies the paired MIPS relocations, helper call and branches in the RTL8290 power getter. One branch stores zero in both output slots and returns success after a software disable decision. Another path calls a register setter. The DDMI transmit-power routine also calls a setter. Running these routines as passive measurements could change the hardware.

The checker reads existing files on the PC. It never loads the modules or contacts the optical chip. These findings apply to the identified RTL8290 routines. They do not identify the fitted chip revision or establish the state of the emitter on this board. The RAM image leaves I²C disabled.

## Testing the reset writer

The optional [lane adapter](rtl9607c_lane.c) connects the controller's independent supply and inhibit feedback to the [writer's guard](reset_writer.h). Its callers are the diskless guest and the [line owner](rtl9607c_uplink.c). Under RTNL it copies the owner's hooks and original deadlines. Each wait receives the earliest of the current phase cutoff, the reset budget and the controller's original startup deadline. The controller checks supply and TX inhibition before and after each successful observation or hook. An observation must carry a CLOCK_BOOTTIME timestamp from within that call. The guard includes the final feedback time in the cutoff. A changed startup deadline, failed interlock or stale sample stops the attempt. The adapter requires a completed reset in O2. The controller still checks the profile, isolation, DMA and line before beginning an epoch.

The [PC and MIPS test](../../tests/driver/test_lane.c) exercises the adapter, the controller's supply check and the real writer with a RAM regmap. Each build rejects ten faults at each of 28 observations and four faults at each of six hook calls. With the burst gate held and no lock evidence, it repeats the same faults at 26 observations and six hook calls. The tests check the effect of retrying the stopped transaction, the limit passed to each hook and all 16 MAC state codes. In the Linux guest, seven faults are injected at each of four points, after the clock update, assertion, release and final GTC read. The guest checks the recorded clock and reset effects and rejects a separate O1 result. The [replay check](../../tests/vm/test_vm.py) requires a single ordered `laneguard=v1` summary.

The diskless [guest](../../tests/vm/guest_lane.h) runs the writer on a separate memory-backed Linux regmap during `prepare_lane`. It checks power feedback, reference and lock, the clock update and both MAC reset writes. It injects a lost supply acknowledgement, failed readback, reference loss, failure at each write and missing lock after a positive poll. It also tests the two IRQ preconditions and a lost shutdown acknowledgement followed by a rejected attachment. It expires each of the five phase deadlines independently, including a deadline with reset asserted. The virtual controller must cut power, withhold the epoch and refuse a second start on the same attachment. Only the guest module links this implementation to the controller.

The [writer](reset_writer.c) implements the 125 MHz override release and the MAC reset with Linux regmap calls. The [build](../build.sh) compiles the source against the pinned MIPS kernel headers as a separate object. It also compiles the lane adapter separately and rejects a kernel containing `uf_lane_prepare`, `uf_init_mac`, `uf_clock_handoff` or `uf_reset_mac`. The running driver remains read-only. There is no device binding, register editor, boot hook or ubus reset method.

All readers using [uf_word](rtl9607c_gpon.h) require a zero return and a fresh word. Each read starts with the invalid all-ones sentinel. The caller receives a value only after a successful check. The [host and MIPS tests](../../tests/driver/test_core.c) inject empty reads and positive return codes at all 75 positions across three sequences, including the last read of the assignment check.

The [RAM test](../../tests/driver/test_reset.c) compiles the **same writer** with a [memory-backed regmap](../../tests/driver/test_regmap.h). It starts at the observed `RST_DONE=0`, `SOFT_RST=0` combination. Only the test supplies the board-specific lane preparation, wait and finish callbacks. It simulates an off lane followed by GPON selection, a positive observation on the second poll, a separately confirmed lane lock, clock override release and MAC reset completion. The controller verifies mode before entering the poll, during the poll, before reset and after downstream decoding. It returns a sample only after the final interlock check succeeds.

There is no physical implementation of the lane callbacks. The test never writes the shared switch reset, analog configuration, transmitter pins or I²C bus. The live startup check never reads the analog poll register. The simulated lane flag is a control-flow input and cannot establish clock lock.

### Startup with the burst gate held

The board starts with the burst override selected and its value 0. On 23 December 2026 a test on the board completed the MAC reset in that state. The writer now accepts it and follows the same register sequence.

- It keeps the 125 MHz override selected. The only updates it makes are setting and clearing `SOFT_RST`.
- `RST_DONE` may already be set after lane 0 enters GPON mode. The reset request must clear it, and a new completion must follow.
- Lane lock is not required for the MAC reset. The writer records this waiver itself and rejects an observer that supplies it. The [receiver check](rtl9607c_receiver.c) still requires reference and lock before an epoch.
- Both output enables must be clear. Any change to the transmitter fields or the clock word stops the attempt.

A selected override with value 1 is always refused. With the override off, the lock requirement and clock handoff described below still apply. Isolation, transmitter inhibition and a verified reference are required in both cases.

The [board-state test](../../tests/driver/test_held.c) covers this sequence with the real writer and a RAM regmap. The RAM test packaged in the recorded image predates it. `UF_PACKAGED_TEST` in [build_reset.sh](build_reset.sh) keeps that binary unchanged until the next image is recorded.

This sequence has not run on the board through this writer. There is still no physical implementation of the lane callbacks.

### Run the tests

1. Run `bash tests/run.sh` on the host to exercise the sequence and failure cases without a board.
2. Build the image and run the [MIPS suite](../README.md#optional-mips-emulation). It runs the packaged `uf-gpon test-reset` command with both synthetic driver files absent, then checks the status service separately.
3. On the verified RAM console with fiber disconnected, use `uf-gpon test-reset`. Expect a zero exit status and the three messages `UF RESET SIM ONLY`, `UF INIT SIM ONLY` and `UF SIM ONLY`. In the simulation output, `lane=2` counts polls on lane 0. A failure terminates the test. No extra arguments are accepted.
4. For a separate hardware observation, keep Wi-Fi disabled and run `python3 -B openwrt/gpon/replay_reset.py` from the configured host. It verifies the [test hash](reset.sha256), checks the three success messages and exit marker once in order, and compares reset bits and switch masks before and after the memory test. A change triggers an error. An unchanged reading cannot prove physical transmitter inhibition.

### What the writer checks

| Stage | Pass condition | Failure handling |
| --- | --- | --- |
| Preparation | Expected model and MAC revision, isolation, transmitter inhibition, verified clock, mode and lane observations, monotonic time within deadline | Stop before writing if a prerequisite is missing |
| Lane preparation | Start from off or GPON. Confirm GPON selection, observe the poll flag before the last attempt and run the completion hook | Refuse takeover of other lane modes, failed hooks, mode drift and late responses before touching the MAC reset bit |
| Assertion | Only the software reset bit changes. Readback confirms assertion and cleared completion | Reject pre-existing reset, already-ready hardware, lost writes and stale completion |
| Release | The same bit clears. Subsequent reads show reset released | Stop on a failed transaction, contradictory readback or lost interlock |
| Completion | A fresh completion arrives within the poll and time limits | Reject all-ones responses, backward time, read errors and timeout |
| Downstream | The decoder reports a coherent synthetic state, loss inputs and superframe counter | The test fails if the decoder reads downstream data before readiness |

When the 125 MHz override is selected and its value is high, the RAM test clears the selector with one masked update. It leaves the value bit and all other bits intact. If the selector is already clear, the controller skips this update. A stopped clock, a forced low value, an unstable word or missing independent evidence prevents the handoff.

Before lane preparation the controller records a paired transmitter baseline and rejects a selected burst override unless its value is 0 and both output enables are clear. Every subsequent guard check compares the same 22 bits against that baseline. The controller checks the entire 125 MHz control word twice before and after the handoff. It repeats the comparison at every subsequent guard check, including the interval between reset assertion and release and the final downstream read. A changed field stops the transaction and withholds the result. Independent evidence of transmitter inhibition and clock lock is still mandatory.

The [owner](reset_writer.h) supplies five nonzero absolute deadlines in order, using the same monotonic time base as the overall deadline. They cover lane selection, polling, clock handoff through assertion, release, and completion. The earlier of the current cutoff and the overall deadline applies, including to each wait callback. Repeated polls never restart the clock. A completion bit already present in the first verified release sample counts once.

All three updates require a positive change indication from `regmap_update_bits_check` as well as a valid readback. Two additional observations of the asserted state bracket a fresh pair of lane mode reads before release. Missing read output and unexpected positive bus results stop the attempt. This tests the contract of the memory backend. The physical bus and timing still need independent validation.

The two masked MAC reset updates remain separate from the clock transaction. [Transaction state](reset_writer.h) tracks clock and MAC changes independently if the bus loses an acknowledgement. The writer never retries or performs an unconditional cleanup write. A failure after assertion could leave a physical MAC in reset. A real binding needs exclusive switch ownership, continuously verified interlocks, a validated timing policy and a recovery procedure for that case.

The [state machine](reset_flow.h) checks the input reference throughout the transaction. After a positive lane poll it requires a separate lock observation before the finish callback and at every subsequent check through result delivery. The test supplies no lock at startup. Losing lock after a successful poll stops the transaction even when the reference remains valid. Only the RAM test supplies synthetic evidence.

The controller stops at SerDes poll 1,000 even on a first positive reading. The separate MAC loop accepts completion on its last allowed sample. The tests cover 39 missing-condition cases, 35 out-of-order cases, reference or transmitter interlock loss, lane lock loss and deadline expiry, including immediately before accepting completion. The suite injects changes to all 32 clock bits and 22 transmitter bits throughout the simulated transaction. It checks that no later update runs after a detected change or a lost acknowledgement. Synthetic ticks do not define a hardware delay.

### Remaining bench work

The six earlier [digital samples](../../docs/bench/RESULTS.md#clock-and-transmitter-readings) and the three samples on the [native ONU build](../../docs/bench/RESULTS.md#native-onu-identity) show lane 0 off, with both MAC reset flags clear. The two GPIO routes were clear even though both bank data bits were high. Both the 125 MHz override and burst override were selected. The monitor has no validated GPON PLL lock indication. Keep the subscriber fiber on the provider modem. Before connecting the initialization code to hardware, establish the following on a suitable bench.

1. Verify the revision-specific transmitter power and disable circuit. Independently confirm transmitter inhibition throughout startup. An unplugged fiber and reserved GPIOs cannot establish this.
2. Validate the reference clock, lane preparation, timing and shared switch dependencies. Establish how to recover safely from an interrupted reset. The mode selector alone cannot confirm any of these.
3. With independent checks in place, verify the selected mode, observed reset transition and subsequent stable downstream readings. Compare copper links and errors with the pre-test baseline.

Optical synchronization, registration, OMCI provisioning and GEM forwarding require separate validation on an isolated optical bench with a test OLT. The RAM test does not implement those services.

## References

The [RTL9607C register list](https://github.com/jameywine/realtek-registers/blob/main/reglist-rtl9607c.csv) and [field definitions](https://github.com/jameywine/realtek-registers/blob/main/regfieldlist-rtl9607c.csv) document the switch-relative layout. The [GPON version](https://jameywine.github.io/realtek-registers/RTL9607C/register/GPON_VERSION/), [loss-of-signal fields](https://jameywine.github.io/realtek-registers/RTL9607C/register/GPON_GTC_DS_LOS_CFG_STS/) and [superframe counter](https://jameywine.github.io/realtek-registers/RTL9607C/register/GPON_GTC_DS_SUPERFRAME_CNT/) describe the fields queried by the monitor. The [reference implementation for another RTL9607C board](https://github.com/BPI-SINOVOIP/BPI-RT2/blob/main/rtk_openwrt/target/linux/realtek_bb/files-5.10/drivers/net/ethernet/realtek/rtl86900/sdk/src/dal/rtl9607c/dal_rtl9607c_gpon.c#L534-L571) separates reset requests from completion checks. Board wiring is specific to each device.
