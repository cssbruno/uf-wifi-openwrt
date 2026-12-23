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

Apply session changes in [LuCI](https://192.168.58.1/) on the directly connected management LAN. To persist the active serial, WAN MAC and mode over the verified serial console, run `python3 -B openwrt/gpon/native_id.py salvar`. Keep USB and power connected and fiber disconnected through confirmation. The [writer](persistent.py) checks the board layout and installed firmware in U-Boot, stages the record in memory and compares the written bytes. It then checks the profile after an automatic boot from the verified active bank. The rest of the initramfs remains volatile.

The [profile reader](onu_storage.h) checks two 64-byte headers in separate 64 KiB sectors at NOR offsets `0x1fa0000` and `0x1fb0000`. These offsets fall in the unused tail of the second rootfs on this specific layout. Replacing that partition can erase the profiles. A record contains a version marker, big-endian generation, mode, length, identity edit and CRC32. Linux reads the newest valid generation without combining records. A torn record causes a fallback or an invalid state and blocks automatic writes. The driver reports only state and generation in `pon0/onu_storage`. Both records are readable with physical access. Use `restore`, `perfil auto` and `salvar` in sequence to remove both copies. Do not disconnect power during a write.

Cancel with Ctrl+C before entering the final value to leave both fields unchanged. If you lose the USB connection after submitting the final entry, run `status` when the connection returns. The driver may have committed the pair before the acknowledgement reached the PC.

### OLT mode

Open LuCI with `python3 -B openwrt/gpon/native_id.py preparar`. Under **Modo da OLT**, select **Automático** or **Somente bancada** and click **Aplicar modo**. This changes RAM only. The USB tool reads the selection back from `pon0/onu_profile`. A legacy kernel shows the selector as unavailable.

The command line accepts `perfil` to read, `perfil auto` to accept a qualified controller session, and `perfil bench` to reject new sessions while retaining local tests. Auto is the default when no saved mode exists. A mode change requires an idle interface and lane, invalidates the old session and leaves both identifiers intact. The identity restore action does not change the mode. Neither mode initializes optics. The mode is independent of the driver's internal choice of explicit or hardware-scheduled grants.

### GPON WAN VLAN and passive detection

The [LuCI controller](../luci/ufgpon.uc) accepts up to eight optional VLAN IDs in 1–4083. LuCI, the worker and the host parser reject incomplete samples, repeated tags, counters outside the unsigned 32-bit range and IDs reserved by DSA. The [worker](../luci/vlans) reconciles these with up to eight detected tags every five seconds. It always retains the boot-owned VLAN 600. Automatic mode removes inactive learned interfaces when service ends. Manual mode ignores new observations. Neither mode probes the network or assigns an internet service. The status view separates received frames from the list of devices confirmed through sysfs and the Linux VLAN table.

The worker records the interface index of each device it creates in RAM. On removal it compares the index, the parent, the VLAN table entry and the interface flags. An interface that has been replaced under the old name with a different index is left alone. Index checks and the final `ip link del` command are separate operations. Avoid concurrent edits to managed interfaces.

Under RTNL the driver records IPv4 left on each direct 802.1Q upper of a retiring grant, including a closed interface and VID 0 for native service. A later grant cannot reopen a marked upper. The last address deletion or registration of an empty replacement clears the corresponding mark. Residual IPv4 on the parent blocks a new native grant before queue reservation. Tagged service can continue on clean VLANs. The driver does not delete addresses or keep a copy of their values. An administrative down/up within the same grant leaves static configuration usable. See `stale` in the [WAN reading](../../docs/bench/BENCH-GUIDE.md#wan-on-vlan-600). The WAN diagnostic reports only VID 600. The residual address check covers IPv4.

The network profile assigns `gpon_wan` to `pon0.600` with no layer 3 protocol or automatic activation. The boot script creates the 802.1Q device without opening the lower link. It never joins the LAN bridge. The [driver](rtl9607c_onu.c) counts tags in the receive path after checking the data stream, service lifetime, switch framing and VLAN grant. Loopback and transmitted packets do not enter the detector. It keeps up to eight distinct VIDs and saturating counters for one binding. Allowed untagged or priority-only frames count separately. Additional permitted VIDs count as `other`. Rejected frames never reach the detector. Detaching the service hides old observations and each new binding starts empty.

`python3 -B openwrt/gpon/native_id.py vlan` reads the Linux VLAN table and the separate `onu_vlans` sample. A tag identifies received traffic only. The tool never probes an external network, assigns a different VLAN or infers a service type from a VID.

### Registration request handling

The [channel](rtl9607c_channel.h) handles directed Request_Password messages after a validated O5 transition and a completed FIFO dequeue. The owner supplies a session-bound credential and an atomic scheduler for a batch of three replies, as specified in [ITU-T G.984.3, section 9.2 and appendix VI](https://www.itu.int/rec/T-REC-G.984.3-201401-I/en). The handler rechecks the session, ONU-ID, controller and output qualifiers after loading. It clears the transient buffers and does not replay uncertain submissions. This request is separate from reaching O5, OLT authorization and provisioning the data service.

Only the isolated [virtual owner](vm/fixture.c) provides these callbacks with a synthetic value. The UF-WIFI has no physical scheduler or provisioned credential source. The local profile never stores or derives a PLOAM password. LuCI can stage a ten-byte test value in a separate 0600 file under /tmp. No physical scheduler reads the file. There is no live registration or OLT acceptance result.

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

The implementation covers a subset of [ITU-T G.984.3, clauses 8.1.3.6, 9 and 10](https://www.itu.int/rec/dologin_pub.asp?id=T-REC-G.984.3-201401-I%21%21PDF-E&lang=e&type=items). It models a 1.24416 Gbit/s upstream with a single 13-byte allocation, simulated elapsed time and a caller-supplied delay. It rejects grants requiring FEC or bandwidth reports. The [host tests](test_activation.c) also cover deactivation, emergency stop, re-enable and both timeout paths.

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

**Packet sockets in a guest** exercise the full Linux transmit and receive paths. Follow the [virtual kernel instructions](../README.md#optional-virtual-kernel-test). The [guest fixture](vm/fixture.c) supplies a simulated scheduler, switch register bus and Ethernet peer. The [packet test](vm/traffic.c) checks frame contents, VLAN ID, interface counters, stream isolation and service expiry. The guest and MIPS image use the same controller implementation.

**PON data reception** uses the in-band Ethernet ring. The GMAC scans
all 1,024 ownership bits under the binding lock before publishing a
new data grant. A CPU-only bitmap marks completed slots even beyond
an unfinished descriptor. Rearm clears the slot under the same lock,
including on the error path. A marked copper frame still takes the
normal DSA and GRO path. A marked frame from port 5 cannot enter a
new service even if both directional SIDs and the VID are reused.
This requires the real scheduler to stop and drain the old stream
before publication. An ownership bit alone cannot date a frame that
the device has yet to finish.

NAPI checks address, segment flags, end marker and length before
classifying the unmapped buffer. A port 5 frame must have a live
attachment, valid reason, RX SID, size and authorized VLAN. The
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
usual queue. On UF-WIFI the ordinary GMAC producer rejects ApolloPro TX
masks containing port 5, including mixed PON and copper destinations.
The [guest](vm/guest_data.h) returns OWN and unmaps the buffer before
handing accepted traffic to its internal Ethernet peer.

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

The [CPU tests](test_receiver.c) exercise all 128 combinations of the seven optical and CDR fields against synthetic profiles. They inject missing or invalid reads, delays and changes on either side. The [guest](vm/guest_activation.h) also injects LOS, LOF and LOM as transient deltas while current status remains clear. Each alarm must stop O2 through both delivery paths while preserving the pending copper link event. The guest profile and fixture timings are synthetic. The RAM monitor does not link the receiver.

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

The host command `./onu-id bancada` checks that the counter advances once, confirms the original mask and idle state, then exercises local Ethernet frames. It runs simulated activation if the profile has a serial. It leaves profile settings unchanged.

#### Explicit grants in the guest

On `grant`, the driver checks the session, ticket, frame counter, allocation, flags, CRC and time window. Each response goes to the controller's `submit` callback. The controller must check the grant and deadline again atomically on acceptance. An uncertain completion blocks further use of that session. The [guest](vm/fixture.c) implements these callbacks in memory. This mode rejects upstream FEC during activation.

#### Authorized queue routes

The board scheduler supplies a fixed array of [routes](rtl9607c_data.h) that remains valid through detach. Each route binds a T-CONT instance, GEM CTP instance, both OMCI queue pointers and traffic descriptors to a pair of SIDs and an exact VLAN policy. The selected route supplies the CAM slot and the data decoder. These two outputs cannot break a tie. The [controller](rtl9607c_controller.c) refuses duplicate keys, management SIDs and invalid traffic types before attaching. It requires the existing management slot for an implicit allocation and a different slot for an extra allocation. Data GEM and Alloc-ID still come from the current OLT assignment.

A new offer outside the approved routes leaves the valid service in place. A conflicting replay of an active generation still expires it. The controller saves the selected layout with the generation and resolves it again on each service lookup. A new provisioned path must not overwrite the hardware observation of a draining generation.

The [ONU driver](rtl9607c_onu.c) rejects a different register map, slot or traffic type before the first CAM access. The mandatory `read_queues` callback receives only its private context and an output buffer. It must independently read the reserved layout, epoch, revision, generation and both gate states and both engine idle indicators under RTNL. Each direction reports 0 or 1 independently. A closed gate can still have outstanding work. These indicators cover the data scheduler. The shared GMAC separately tracks pending CPU reclaim. Keep the reservation pinned until `release`.

| Stage | Required observation |
| --- | --- |
| Immediately after reservation | Exact route with RX and TX disabled and drained |
| After installation and GMAC binding | Same route, still gated and drained before reading the two CAMs |
| After checking the CAMs, RX and TX words, VLANs and GMAC rings again | Revalidate the assignment and GEM status, then require both gates closed and both engines idle immediately before publication |
| After publication, on refresh and during live checks | Same route with RX and TX enabled, both idle indicators valid under any load |
| After quiescing, before releasing table entries | Retired route with both directions disabled and drained |

A failed stop, an uncertain final read or a lost GMAC binding blocks the bank and retains the table state. An uncertain CAM operation also blocks the bank, even if the scheduler releases its reservation. A rejection before the first CAM command skips CAM removal. The [guest](vm/tables.h) supplies three test routes and separate staged and reserved observations. The physical queue owner, gate feedback and approved service routes are still missing. No route from the guest is built into the RAM image.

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

Supply one immutable pair of local queue numbers and inactive selector
values per approved route. Keep ownership through release. The observer
must return the independently staged OMCI mapping and generation, both
admission states and actual RX and TX idle feedback. The adapter
checks the selected hardware path against this observation. The two
selector registers alone cannot attest to the OMCI entities. The board
must supply a separate downstream gate. The adapter uses
[SID validity](https://github.com/BPI-SINOVOIP/BPI-RT2/blob/main/rtk_openwrt/target/linux/realtek_bb/files-5.10/drivers/net/ethernet/realtek/rtl86900/sdk/src/dal/rtl9607c/dal_rtl9607c_ponmac.c#L7723-L7739)
for TX only under the explicit exclusive profile.

On publication, RX opens first. An expired grant or failed response
closes both gates before returning the original error. The normal
provider cleanup then verifies the stopped path without another write.
Release restores downstream then upstream, checking each intermediate
state. A lost reservation or restoration write blocks reuse until reset.
The [isolated bus](vm/guest_qmap.h) checks packed words independently.
The [host and MIPS tests](test_qmap.c) also cover the last selector in
each word, all slots, missing feedback and retirement errors.

An owner can opt into bounded draining with `drain.poll_us` and
`drain.timeout_us`. Leave both zero for the immediate check. Otherwise
use a positive interval and a deadline strictly longer than two intervals.
The clock starts before the TX and RX close commands. They run once each.
Each subsequent observation verifies both gates closed, the original
route, its generation, the T-CONT and both selectors. An initially idle
path incurs no extra sleep. After any busy sample, both engines must be
idle twice in a row, at least one interval apart. Renewed activity resets
the count. The provider still checks again before releasing the tables.

Only valid busy bits permit waiting. A callback error (including
`-EBUSY`), a changed binding or a missed deadline blocks reuse. Waits
under RTNL require either full shutdown or sufficient time left in the
existing supervision window. They never prolong supervision. Bound the
device methods independently since the deadline cannot preempt a stalled
call. Qualify both timings and idle feedback on the target revision.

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
Use exactly one source for `read_queues`. Supply `observe` for the
complete independent sample or select the GMAC reader described below.
`receive` changes only
downstream admission. `gem` supplies the independent engine observation
and its timestamp within the qualified `interval_ns` window.
`drop` returns the claim after confirmed restoration or a refusal before
the first selector write. A failed return, an uncertain write or a
quarantined service prevents replacement and unbind. Retiring an old
lease does not need a new live grant. The callback path can retire
after IRQ stop. With the GMAC reader, keep RX2 and its IRQ registered
until the final observations and return of the data selectors.

The optional [data feedback reader](rtl9607c_data_feedback.h) takes a
`struct uf_data_feedback` in `data_feedback`, with `observe` unset.
Select `UF_DATA_FEEDBACK_DUPLEX` only for a qualified, uncached GMAC
word with non-destructive reads. It must atomically report both
seven-bit data SIDs, separate admission and idle signals per direction,
and an active-high valid bit. The status word must be distinct from
the RX2 state and format words and the OMCC TX status word. Select
active-low signals in `inverted`. No register is selected by default.

Provide a `stage` method that reads the reserved route, session epoch,
revision and generation independently of the offer. The method has to
work even after the service expires, through the final parked check.
The reader brackets one GMAC sample with two matching staging reads.
It rejects an invalid word, a foreign SID, an incomplete or changed
route, a different DMA parent or a missed `interval_ns` deadline.
The deadline bounds accepted observations. It cannot interrupt a
stalled callback. Neither source establishes GEM encryption state.

The [guest](vm/fixture.c) replaces the standalone scheduler callbacks
for the supply, isolation and watchdog recoveries. The console record
`queueowner=v1` covers those sessions and a pre-write abort. The
[data test](vm/guest_data_feedback.h) independently varies all four
signals while live and after quiesce. Only closed, idle RX and TX
can confirm the stopped generation. `datafeedback=v2` records the
results in the `--scheduler` export alongside the register history.
`queuedrain=v1` adds three stops with delayed RX, delayed TX and
simultaneous activity followed by a brief false idle. The guest checks
elapsed time, switch ownership and CAM entries at every sample. Its
1 ms interval and 5 s deadline are synthetic test parameters only.
The board still needs its own qualified profile and five device methods.

[queue_profile.py](queue_profile.py) compares a local profile, a v3 queue
cycle and a service binding. Run the [offline example](../../docs/bench/PREPARATION.md)
before reviewing the board-specific values. The [synthetic table](vm/queue-profile.json)
repeats each route with its active and parked selectors. The
[shared tests](test_shared.py) compile the guest declarations for PC and
MIPS and check every selected pair against that table. The guest replay
also checks the full route list before exporting measurements. None of
these records programs the device.

[olt_profile.py](olt_profile.py) checks a [sanitized plan](perfil-olt.json)
against the OMCI sequence, the scheduler and optional OLT, ONU and WAN
observations. Follow the [offline steps](../../docs/bench/PREPARATION.md) to compare
the [fictional service](exemplo-perfil-olt.json) with its first DHCPv4
grant. The checker reports partial MIB uploads and rejects a different
route even if both endpoints agree. It computes thresholds from the
original packet counts, bytes and nanoseconds. Use `--captura-qemu` with
the original host header and guest console to reconstruct all three
exports together in memory. The plan describes expected behavior. Only
a lab test can establish the actual registration method or service.

#### Service provisioning

The netdevice notifier rejects links from the PON parent or its VLANs to a Linux bridge, stacked VLANs, service tags and DSA-reserved VIDs. A customer interface can exist before it has a grant. Opening it requires a live assignment. The boot and learned VLANs use loose binding so that a parent restart leaves them down. Linux also leaves an already opened loose-bound device up on a parent stop. The ONU stop path therefore closes each active direct VLAN of the retiring grant, including VID 0 for a native grant. It looks up the VLAN by protocol and ID under RCU and closes it under RTNL outside the read section. It preserves the device and its configured addresses. A subsequent service must explicitly open the loose-bound interface again.

Each stream carries a [VLAN grant](rtl9607c_data.h) with up to 17 strictly increasing customer VIDs in 1–4083 and an explicit native flag for untagged frames and VID 0. The pinned DSA driver reserves 4084–4094 for internal use. An empty grant is invalid and changing a grant requires a new service generation. Creating a LuCI interface grants no traffic. The driver checks VLAN device activation and applies the same policy to RX and TX, including hardware tag metadata. Stacked tags, 802.1ad and unprovisioned VIDs are dropped. The virtual scheduler supplies the grant. A board scheduler still has to derive the grant from provisioning and qualify the port mode on the actual switch.

The [DSA integration](vlan.patch) uses the pinned driver's one-word VLAN table API. Binding the callbacks performs no table access. An exclusive owner must already have enabled ingress filtering on port 5, global filtering, PVID 0 on port 5 and KEEP egress on ports 5 and 9. The controller checks these settings without changing them. The default LAN setup alone does not satisfy this precondition. Before automatic power-up the controller checks all 4,096 entries for an existing port 5 member or untag bit, including reserved VIDs.

After the scheduler reserves and drains data streams, installation compares the selected rows with the current LAN shadow. A regular VID with no LAN members gets CPU membership and IVL for the duration of the grant. A native grant adds port 5 to VID 0 while preserving the standalone CPU and copper ports. The transaction checks the complete changed word after each write and checks the full grant again before and after publication. DSA retains the PON membership when a bridge change rebuilds a regular VLAN. PON membership stays outside the LAN ownership and untag arrays.

On withdrawal the controller waits for quiescence, then walks the rows in reverse and computes the LAN state from the current DSA configuration. A lost completion can leave a changed row even when the write returned an error. Removal reads back the result, preserves foreign changes and blocks further service when cleanup is uncertain. The watchdog verifies the whole active grant and checks 32 more table entries per pass. A full rotation takes 128 successful passes. The audit is periodic and cannot replace hardware isolation.

The [start path](rtl9607c_rxtx.c) checks the shared GMAC immediately before lane preparation, after rechecking the optical profile following reset, and after VLAN and IRQ preflight. Each check confirms the original conduit, management RX ring and poller. It reads the eight Ethernet configuration registers twice and rejects stale PON or management reservations and pending transfers. A failure records `dma` in phase 0, requests shutdown and prevents a new epoch. These reads leave LAN traffic and IRQ status alone. They cannot establish clock stability or prove copper continuity.

After the inhibited lane reset the controller repeats all five VLAN port checks and the full 4,096-row scan. It checks the supply, TX inhibit and startup deadline before every batch of 32 rows and after the last one. An unexpected port or row aborts startup without rewriting the switch. The controller rechecks the isolation masks and idle switch IRQ before opening a new epoch.

The [switch transaction](rtl9607c_tables.c) reads 11 isolation masks under RTNL and refuses an existing path to PON. With the management gate closed, it changes only the two directions between PON port 5 and CPU port 9. It verifies the masks, preserves LAN forwarding and attempts both cleanup writes after a failure. Unconfirmed closure blocks a new attachment. The automatic watchdog checks isolation and the active management mapping, RX layout and forward progress of the 30-bit superframe counter. A wrap is valid. A stall or backward jump stops the session. These paths require an exclusive scheduler and run only on the synthetic register bus in tests.

In O5, the [service handler](rtl9607c_service.h) decodes Assign_Alloc-ID and Configure_Port-ID and builds an acknowledgement for each accepted copy. The implementation follows [ITU-T G.984.3, clauses 5.5 and 9.2](https://www.itu.int/rec/T-REC-G.984.3-201401-I/en). The scheduler applies the change. The controller stages six 16-bit words in the urgent PLOAM queue and checks the O5 state, both ONU-ID fields, alarms, queue selection and capacity before enqueueing. Both [archived kernels](check_init.py) use the urgent queue for this reply. Only the hardware scheduler can use an upstream transmission opportunity. A queue error invalidates the session. Deactivation clears the assignments. Replacing the management channel or losing the active allocation invalidates the Ethernet mapping.

#### Shared GMAC rings

The [GMAC overlay](gmac.patch) supplies a read-only register adapter for the [ring checks](rtl9607c_dma.h). While holding RTNL the controller checks address ranges, then makes two passes over eight fields. Each pass compares the following stable settings with the running driver's DMA allocations and descriptor format.

| Register | Required setting in the pinned driver |
| --- | --- |
| IO_CMD, IO_CMD1 | Short descriptors, RX and TX running, Apollo format and RX ring 1 enabled |
| CMD, CPUTAGCR | In-band DSA tags preserved, hardware RX tag extraction off |
| RXFDP, TXFDP1 | Exact RX and TX descriptor bases |
| RXCDO_AND_SIZE, RXCPU_DES_NUM | Both split encodings of the RX descriptor count minus one |

Moving offsets, poll bits and flow-control settings are outside these masks. A failed read or changed setting blocks use by the PON controller. Checks run at attachment, reservation, service setup and supervision, including both sides of the management ACK. These registers cannot prove the separate OMCC engine is idle. The owner still has to fence it before releasing memory.

For an explicit diagnostic, `uf-gpon gmac` reads the single `uf_gmac_rings` network attribute. This requires CAP_NET_ADMIN. Only a state is returned, without addresses. The [guest faults](vm/guest_shared.h) use simulated registers. The [host and MIPS test](test_shared.py) uses the compiled driver's constants and the same adapter with a RAM array.

The [management ring harness](test_omcc_ring.c) extracts the controller functions from the source that matches the compiled overlay. On both CPUs it injects a late completion at each slot of every supported ring size, checks individual readback bits and confirms that device ownership, poller activity or a failed fence prevents reclamation. It verifies the descriptor and buffer contents before and after a successful fence. The memory barrier hooks model ordering points only. Physical ordering and coherence still require tests on the board.

The same runner checks the [MIPS I²C predicate](test_optical_route.c) with synthetic device properties and the [logical profile transfer](test_profile.c) with four synthetic banks. The Linux guest exercises actual client and adapter references using a virtual bus.

#### Management GEM and OMCI

The [isolated management session](vm/guest_mib.h) starts after the last
virtual data service has stopped. It acquires the management stream in
a new O5 and issues the [42 planned transactions](exemplo-sequencia-omci.json)
through RX2, NAPI, the controller, GMAC TX and descriptor completion.
Each request is repeated with the same transaction identifier. The
controller must return an identical reply, keep the same frozen snapshot,
leave its inactivity clock alone and make no additional path commit.

The [guest inventory checks](vm/guest_mib_values.h) compare 368 bytes
in 11 Gets and 21 upload rows to the lab fixture. The [exporter](omci_history.py)
records operation, mask, row identity, length, revision, MIB sync, queue
counters and elapsed microseconds without copying attribute values.
It checks message lengths and row order against the independent Python
sequence planner. A successful run has 84 RX admissions and 84 completed
transmissions, eight commits and a final sync of zero. The timings are
guest observations. The actual inventory and OLT profile are still unknown.

The [descriptor observer](vm/guest_descriptors.h) compares two live RX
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

The [LOS observer](vm/guest_signal.h) only runs in the guest. It takes
timestamps from the same clock as the traffic report and saves interrupt
values already read by the driver. The [timeline checker](signal_history.py)
matches the five sampled superframes, the session change, the route
withdrawal and the next ready interface. Use `--signal signal.json` on
the same invocation that exports the traffic and recoveries. The virtual
restart request does not establish when light returned. The separate
[power comparison](optical_series.py) takes two local records with clock
uncertainty and documented tolerances. Its examples use fictional readings.
Use `--instrumento` alone to check a [meter worksheet](instrumento.json)
before observations, or add it to the paired comparison to check calibration
dates, instrument range, uncertainty and minimum capture duration. The
[example](exemplo-instrumento.json) describes a fictional meter. Its range
and timing margins refer only to the supplied instrument specifications.

In automatic mode the [controller](rtl9607c_controller.c) handles Configure_Port-ID under RTNL. The queue owner reserves one bidirectional management stream and the implicit T-CONT. The OLT supplies the management GEM port. On a changed assignment, the controller retires the old Ethernet service, drains the management rings, checks the [PON_OMCI_CFG selector](https://jameywine.github.io/realtek-registers/RTL9607C/register/PON_OMCI_CFG/) and verifies the existing implicit allocation. The [table code](rtl9607c_tables.c) programs a dedicated OMCI decoder and an upstream GEM mapping. The gate opens only after the assignment acknowledgement has been queued and the mapping has passed readback. An Ethernet service cannot take the management SID in either direction.

After staging the last ACK word for a new management stream, the controller checks the switch path, the VLAN ports and a batch of 32 rows, the OMCI decoder, GEM, GMAC reservation, RX layout, all RX descriptors and the masked interrupt source. The check runs again after enqueue and before opening the stream. A failure in the first check prevents enqueue. On a failure in the second check, the session stops with the gate closed. Software cannot withdraw an ACK already placed in the hardware queue.

The owner must keep the RX engine from consuming the new ring while the stream is gated. The controller checks ownership, buffer address, size, the end marker and both cleared metadata words even beyond the first empty slot. It leaves a pending management latch alone. After opening, a completion can be legitimate and NAPI handles it normally. The periodic check compares the live GMAC TX reservation with the session under the producer lock. It takes this lock separately from the OMCC queue lock.

The `receive_omcc` entry takes a reassembled G.984 OMCI frame and its descriptor metadata. It checks the session, revision, management stream, GEM port, [I.363.5 CRC](https://www.itu.int/rec/T-REC-I.363.5-199608-I/en) and ONU-ID. Only the reserved management queue can accept a reply. Invalid requests produce no queue submission. A changed hardware mapping or uncertain submission stops the session. The separate `omci` entry returning a reply to its caller is available only to the explicit scheduler.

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

The [offline checker](check_init.py) follows the RX callback and the TX
wrapper in 4.0.4 and 4.11.1. The 9607 branch tests reason 229 at bits
21–28 of the receive metadata. The sender initializes a 20-byte structure
to zero, sets bits 20, 21 and 23 plus a seven-bit SID in the fourth word,
and passes 48 bytes to the NIC helper. This gives 0x00b00000 before adding
the SID. Bit 17 belongs to the separate Ethernet path. NIC argument 4 selects the last of five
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
the offset. Preparation writes no device registers. On assignment the
controller requires an idle engine and a drained poller through `rx_fenced`.
The controller then checks that the poller remains disabled and unowned
and calls `rx_state` under the slot lock. The dedicated gate must be closed,
the interrupt masked and the engine idle before a descriptor can change.
The controller checks the actual conduit and poller, the shared RX and
TX layout and the dedicated interrupt source at three points. It does so
before touching any descriptor, before publishing the DMA address and
after the two layout readbacks. Each check requires a closed gate, idle
engine, masked interrupt and no pending management event. A stale latch
is left for the source owner. The last two checks also inspect every
descriptor, including slots after a gap. Any failure once armed retains
the ring until a fresh fence succeeds.

With the route closed it arms each slot, issues `dma_wmb()` and calls
`rx_publish`. The owner must return the base, count, stride and offset
through an independent `rx_readback`. The controller checks this layout
after publication, on both sides of the acknowledgement, immediately after
the gate command and during periodic checks.
Only a successful gate opening and queue activation trigger the first
poll. The physical board still lacks the queue-specific register binding.

One serialized poller calls `poll_omcc` with a descriptor budget. It
stops at the first device-owned slot. Each consumed descriptor, including
a malformed one, uses one unit of budget. A changed address or end marker
stops polling and schedules session teardown. On retirement the controller
requires `rx_fenced` and the independent idle observation again before
issuing `dma_rmb()` and calling
`uf_gmac_omcc_rx_discard_fenced`. If the owner cannot confirm both conditions,
the allocation stays bound and mapped, even after a failed publication.
The next assignment cannot reuse a bound ring.

The [GMAC overlay](gmac.patch) provides one management NAPI slot on the
conduit. The GMAC interrupt handler checks that slot and separately services
Ethernet, including on a simultaneous interrupt. An unused slot never reads
a management register. The [controller](rtl9607c_controller.c) attaches the
poller under RTNL after publishing RX and before acknowledging the new
OMCC. A pending interrupt at attachment is treated as stale. The source
must be masked and idle. The board must supply four non-sleeping operations
for the dedicated source, all serialized by the GMAC slot lock with local
interrupts disabled.

| Operation | Contract |
| --- | --- |
| `rx_pending` | Return 0 for an unrelated interrupt, 1 for a management completion or a negative error |
| `rx_mask` | Change only the management mask and verify the new state |
| `rx_ack` | Acknowledge only a sampled management event, with the source already masked |
| `rx_state` | Read the dedicated gate, interrupt mask and engine idle indication without clearing events or trusting cached commands |

#### GMAC RX2 ownership

The optional [RX2 owner](rtl9607c_rx2.c) binds these operations to the
GMAC platform device. Build it once for all controllers sharing a driver.
It has no probe hook. The passive RAM image does not link it. See the
[interface](rtl9607c_rx2.h) and [virtual owner](vm/guest_rx2.h).

The [ring adapter](rtl9607c_rx_ring.h) accepts either the board's
`engine` and `shape` callbacks or a read-only `struct uf_rx_feedback`
profile. For the register path leave both callbacks and `ctx` unset.
Select `UF_RX_FEEDBACK_PACKED_BYTES` only for two distinct, aligned,
uncached words of the same GMAC map, with non-destructive reads and an
active-high validity bit in each word. The status word must report actual
admission and idle on separate bits. `inverted` selects active-low signals
among those two bits. The format word must report stride and shift in
bytes in disjoint contiguous fields. A missing valid bit, an all-ones
read or a bus error invalidates the observation. The driver excludes
known control and ring offsets. A board owner must independently qualify
the two words. The synthetic offsets and masks in the guest are test
inputs only.

For this profile, successful binding redirects the private gate's ring
pointer to the verified copy held by RX2. Keep the original ring, gate
and interrupt source allocated through unbind. The adapter restores the
original ring pointer only after the final idle checks and IRQ fence.
An uncertain release keeps the copy and the DMA allocation. The guest's
`--gmac` export includes independent RX2 status and format counters
since `gmac=v6`. Version 7 adds `txfeedback` and the matching `omcctx`
gate cycles from the same run. Version 8 adds `irqstop` after the final
interface shutdown. Versions 1 through 7 remain readable with their
original capture headers.

1. Reserve the management classifier, the dedicated ring and its interrupt
   cause. Verify the board-specific masks, encoding, route, independent
   engine and format readers. Keep these objects stable until release.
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
   the board's upstream controls in `struct uf_rx2_service`. Leave
   `scheduler.management` empty. Use `uf_rx2_attach_queues` for the integrated
   data path or call `uf_rx2_attach` with an external scheduler for each new
   attachment under RTNL. It constructs the management operations,
   checks the shared rings and the inactive RX2, then calls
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
   prevent release. Unbind rechecks the closed, masked and idle state and pending
   causes around IRQ synchronization. The original allocation must
   still match after the engine and format reads, even when a replacement
   has identical geometry. On failure retain the allocation,
   binding and all callback storage. After the idle checks, the adapter
   checks all inactive descriptors and buffers for residual bytes before
   binding, attaching or unbinding. This check runs outside the poller
   spinlock. It never clears memory or replaces the DMA fence. A second
   controller cannot claim the same device until a successful release.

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
one command source in `struct uf_rx2_service`. The board can provide
`tx.set` with `upstream` unset. It must leave copper and data streams
untouched. Alternatively, leave `tx.set` unset and supply a qualified
[`struct uf_omcc_sid`](rtl9607c_qmap.h) in `upstream`. With either command
source, select exactly one independent observation source. Supply
`tx.sense` to report actual admission and idle as two values of 0 or 1,
or pass a qualified [`struct uf_tx_feedback`](rtl9607c_tx_feedback.h)
in `tx_feedback`. A busy upstream engine is valid during service.
An unconfirmed shutdown prevents another activation or release.

Use `UF_TX_FEEDBACK_TAGGED` only for a single aligned, uncached,
non-destructive 32-bit GMAC read on the DMA device. Its address must
be distinct from the two RX2 status and format words and the controls.
The snapshot must include an active-high valid bit, separate admission
and idle bits, and a contiguous seven-bit SID that stays valid through
shutdown. Set `inverted` only for active-low admission and idle bits.
The driver rejects an all-ones word or another SID, even when idle.
Preparation requires a closed, idle stream and pins the verified
profile and SID until release. The guest layout is synthetic.

Use `UF_OMCC_SID_EXCLUSIVE` only after confirming the switch map, the
exclusive OMCC SID, the T-CONT slot, its local queue and the behavior
of masked writes to the packed validity word on this revision. Keep
the queue assignment and selector reserved through unbind. Preparation
pins these parameters and the feedback source. Opening checks the
eight slots in the group, the selector and the target bit before and
after the command. The integrated data profile cannot reuse this
physical upstream queue. An external scheduler must enforce the same
exclusion. Closing targets the reserved bit even after assignment loss.
The switch readback alone cannot confirm that DMA has stopped.

The isolated guest uses SID 64 with neighboring data SIDs 87 and 88.
`--scheduler` exports `queues=v4` with the drain test. Runs with the
full data engine test alone retain `queues=v3`. Both include the four
grant checkpoints and the `sidgate=v2` and `omcctx=v1` lines from
`queues=v2`. Earlier sessions with only the
management test or the initial `datafeedback=v1` line retain version 2.
The data command count includes a simulated dropped write. Earlier
captures without the management test still export `queues=v1`.

In the optical halt callback, assert the independent physical inhibit
first and call `uf_rx2_halt` before returning. Keep the inhibit and the
binding on failure. Never skip power removal. After an ambiguous TX close,
another call to `uf_rx2_halt` only samples TX until two observations agree
on closed and idle. It still attempts to close RX. Software must leave
late TX mappings with the GMAC until reclaim. The [test](test_omcc_gate.c)
exercises these transitions on the host and on emulated MIPS. No physical
TX control, gate polarity, or engine status address is selected here.

`uf_rx2_management` builds seven RX operations and the coordinated gate from
the ring and service. It leaves the output untouched on failure. The
four IRQ operations use the controller's entry in an XArray, with the
poller lock held and local interrupts disabled. An RCU read section
protects the entry through the register access. Publication, readback
and fencing run under RTNL, outside that read section. A successful
unbind removes the entry and waits for readers before clearing the
binding. A failed unbind retains it. No callback looks up a device by
name, takes RTNL from an IRQ or chooses an alternative controller.

If a management event arrives after a fault has stopped the receiver,
the old owner can call `uf_rx2_retire_irq` under RTNL before detach.
Supply the full stopped epoch. The function requires a stopped session,
drained NAPI, retired descriptors and independently confirmed idle and
masked hardware across IRQ synchronization. It acknowledges only the
dedicated event. No event returns `-EAGAIN` without writing. Once a
confirmation has been attempted, the same epoch cannot retry it, even
on an uncertain completion or a reasserted event. Keep the claim on
failure and investigate the device state. Neither bind nor a new
attachment clears a predecessor's pending interrupt.

The [optional ring 2 adapter](rtl9607c_rx_ring.h) implements
`rx_publish` and `rx_readback` for an exclusively reserved second ring.
The [MIPS check](test_rx_ring.c) pins the offsets and ROK2 interrupt
enable to the GMAC header. No board profile is selected. The owner must
verify the count-minus-one encoding, contiguous masks, writable fields,
inactive cursor, threshold and the ordering of configuration before the
base write. Provide independent non-sleeping reads of engine state and
applied stride and shift. All callbacks run under the poller lock.

After the controller's storage and shared-ring checks, publication
requires a detached poller, a closed and idle engine and a masked
source without pending events before it reads descriptor memory.
It verifies the armed descriptors, updates only the qualified size and
CPU fields and issues a DMA write barrier before publishing the base. It
checks the closed gate, idle state, cursor, threshold, format, mask and
pending cause around the three writes. A failed write may have landed.
No rollback is attempted before a fresh fence. A live read permits the
cursor to advance. A detached, closed stream must be idle at the origin.
The [guest](vm/guest_rx_ring.h) models separate registers and injects
errors at every access, including both independent post-publication
readbacks. The synthetic masks are local to the guest.

The [optional admission adapter](rtl9607c_rx_gate.h) operates on the RX2
enable in IO_CMD1 only. Its owner must first verify that the enable is
active high and a masked update cannot affect any other function. Keep
the physical priority classifier and multi-ring mode under exclusive
control. No profile is selected by the RAM kernel. A candidate must
specify the complete priority map, the RX2 selector and the exact set
of priority levels reserved for management. The adapter checks that
the remaining levels use other selectors. It never writes the map.

After the post-ACK checks, opening requires the same controller, epoch,
armed descriptors, attached NAPI poller, closed and idle engine and a
masked source without a pending management completion. Under the poller
lock the adapter checks the session, the disarmed poller, the engine,
the IRQ source, the ring layout, the mode and the map before scanning descriptors and
again before opening. RTNL serializes grants across the scan, which
runs with the poller lock released. The adapter verifies the mode and
map again with independent admission feedback after the command.
On an uncertain open it attempts to close RX2 and
preserves the original error. An unconfirmed close prevents reopening.
Closure remains available when the route has changed and must precede
the separate DMA fence. The board still owns classification, TX gating
and hardware interlocks. The [guest](vm/guest_rx_gate.h) checks the
unrelated bits and tests changes to the live priority map.

The [optional IRQ adapter](rtl9607c_rx_irq.h) implements the first three
operations and supplies the mask readback for the fourth. The owner must
establish exclusive control of the queue, keep its GMAC and IRQ alive
and exclude resets before binding a zeroed source. The 32-bit uncached
regmap must serialize updates with all other users. Binding validates the
device, map name, stride, value size and non-sleeping access. It samples
the mask on both sides of a pending read without consuming the event.

The enable must select a single ROK2–ROK6 bit of IMR0. ROK1 stays with
copper. A separate, explicitly verified ISR1 bit must be disjoint from
the other owners' reserved events. No mapping is selected by default.
The owner must confirm active-high enable, non-destructive reads and
write-one-to-clear behavior for this revision. Only the sampled bit goes
into the acknowledgment write. A subsequent read flushes that write
without retrying it, even if a second event has already arrived.

For `rx_fenced`, call `uf_rx_source_fence` under RTNL after NAPI removal.
Supply the registered GMAC IRQ and a non-sleeping callback that reads
gate and engine state independently. IRQ handlers must be able to finish
without taking RTNL. The adapter checks the detached poller, mask,
closed gate and idle engine before and after `synchronize_irq`. It drops
the spinlock across the wait. A pending event remains untouched and
blocks fresh admission. The controller still verifies the allocation
and owner before discarding the ring. Only a hardware idle indication
that covers all outstanding DMA writes is sufficient.

The [MIPS build](../build.sh) checks the register definitions against
the pinned driver and compiles the adapter separately. The RAM monitor
does not link it. The [guest](vm/guest_rx_irq.h) uses synthetic register
contents with different enable and event positions. The [host and MIPS
test](test_rx_irq.c) also exercises faults on both sides of the IRQ wait.

Each state field must be written as 0 or 1. The controller initializes
all three to an invalid value. A failed or partial sample prevents the
transition. During a live grant a busy engine is permitted, and the mask
must follow the NAPI slot. The mask is checked before acknowledging an
event and after rearming. On full shutdown the controller stops queue
admission, masks the source and prevents rearming under the poller lock.
It drops the lock and calls the optical halt and power checks even if
the mask readback failed. Only then does it wait for NAPI and remove
the poller. Withdrawing just a management grant keeps optical power on.
Both paths retain DMA storage until the controller
confirms gate closure and engine idle.

The ISR masks and acknowledges an owned event before scheduling NAPI. A
full budget requests another pass. On a full software queue the poller
leaves the source masked and retains the completed descriptor and its
service revision. The first dequeue schedules it again after processing
the request, outside the queue lock. When provisioning changes, the
controller marks every CPU-owned slot visible during the ring scan, even
beyond an incomplete descriptor. The bitmap stays in CPU memory and clears
one slot at a time as NAPI validates, wipes and recycles it. A completion
still owned by the device when its slot is sampled cannot be dated by
software. The board owner must verify the cutover and DMA fencing on the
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
independent evidence of DMA quiescence before freeing the binding. The
Linux guest supplies synthetic status bits on a simulated GMAC interrupt.
The MIPS driver has no board-specific source mask, ACK or ring selection.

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

Before processing a management request and before submitting a reply, the controller checks the shared registers, reservation and pending replies. It holds the GMAC lock and then the queue lock in completion order. A CPU-only index maps the last eight controller cookies to their occupied positions. The audit checks count, order, epoch, SID, GEM, cookie and buffer length without dereferencing the DMA payload. It also runs during supervision. The [host and MIPS tests](test_omcc_tx.c) exercise wrap at every tail position with zero to eight replies, including the last possible 64-bit cookie.

Ethernet slots with a nonzero generation belong to the PON. The generation
is never put on the wire. The binding is installed before publication.
Under the GMAC TX lock the driver checks the owner, generation, service,
exact SID tag and customer VLAN. It rechecks liveness after mapping.
Unbind revokes the callback before teardown. A retired slot keeps the
mapping without retaining a pointer to its old owner. Neither management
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
before publishing the descriptor. Both producers use the same timer
and TX poll command. If this command fails, the descriptor stays posted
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

The [virtual device](vm/guest_dma.h) uses eight coherent RX buffers of
2,048 bytes with a two-byte test offset and streaming TX mappings. A synthetic producer supplies
RX data and returns ownership of TX slots. The test interleaves eight
OMCI replies and seven LAN frames in a 16-entry ring. It verifies that a
ninth reply waits, checks every payload after unmapping and retires a
late reply between LAN submissions at shutdown. The guest also checks all 4,096 raw 12-bit RX
lengths, a changed DMA address and a completion behind a busy slot.
There is no physical descriptor fetch in this test. The management
channel, RX alignment, FCS handling and TX bit 27 still need validation
on the board.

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

The [guest](vm/fixture.c) tests wraparound, delayed completion, saturation,
replayed Get requests and clearing pending frames at shutdown. Physical use
still needs a verified GMAC management descriptor format and a board owner
that routes the dedicated SID, synchronizes completed buffers and fences
DMA. The pinned rtl960x_gmac.c disables CPU tag removal and passes Ethernet
frames to DSA. The ApolloPro tag describes the stream, but the Ethernet path
alone does not establish the framing or trap reason for management SDUs. The
kernel exposes no OMCI injector to userspace.

The [service handler](rtl9607c_service.h) accepts T-CONT Alloc-ID Set and Create, Set and Delete on a single bidirectional GEM CTP, GAL Ethernet profile and bridged GEM interworking termination point. Both GPON unassigned values (`0x00ff` and `0xffff`) release the T-CONT. The interworking instance references an existing CTP and GAL profile. Delete it first. An ONU-G administrative lock prevents data service. A service change retires the old mapping before returning the reply.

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
| GEM interworking TP (266) | CTP, interworking option, bridge, user port, GAL and loopback state |
| GEM port network CTP (268) | Current port, T-CONT, direction, queue and descriptor pointers |
| GAL Ethernet profile (272) | Maximum GEM payload size |

The T-CONT allocation and GEM creation may arrive in either order. Get reports unsupported attributes separately. Upload freezes the mutable fields. Baseline Upload Next splits large records at attribute boundaries. Extended replies include the attribute length. The sequence expires after a minute of inactivity. Reset clears the mapping and sync while retaining PLOAM allocations and the management channel. The software image records provide inventory only. No download, activation, commit or flash write is implemented.

#### Extended messages and recovery

Device identifier 0x0a uses a 48-byte frame. Identifier 0x0b uses a 10-byte header, up to 1,966 content bytes and four CRC bytes. Extended Create includes the execution mask only on parameter errors. Extended Set includes both masks only for failed or unknown attributes. A successful Create or Set has a one-byte result. The extended format is opt-in. The physical GMAC leaves the capability off. [Protocol tests](test_channel.c) check fixed CRC vectors, truncated frames, partial masks, frozen uploads and a conflict in the last content byte. The [channel](rtl9607c_channel.h) retains independent replies for both baseline priorities and for the extended format. Only an exact retry returns the saved result without applying changes again. Replacing the management port or leaving O5 clears the history.

Before `reserve`, a pending PON data mapping returns `-EAGAIN` without changing the CAM or VLANs. The scheduler can also return `-EAGAIN` from `reserve` on contention before it changes hardware. The controller returns `-EINPROGRESS` and retries after 50, 100 and 200 ms. Each attempt rechecks the generation, session, mapping and lower link. Repeated offers cannot extend the retry budget. Exhaustion retires the generation. Detach cancels pending work. No optical restart or uncertain write is retried.

#### Reading a provisioned service

The controller checks the data RX attribute at the RX stream index and the TX GEM at the TX stream index. These direct reads run after publication before carrier, on a repeated offer, around OMCI operations and in the periodic watchdog. No CAM command runs against a published data entry. An inconsistent offer retires its generation. Closing it cannot revoke a newer offer. A fault in the watchdog or management checks stops the session. After the scheduler quiesces the streams, removal verifies ownership before clearing either CAM entry. An uncertain result requests quarantine. The separate VLAN readbacks cover the active grant. The direct checks cannot attest to the full CAM contents. Hardware behavior remains unverified.

`uf-gpon binding` reads the administrator-only `/sys/class/net/pon0/onu_binding` attribute. The snapshot uses RTNL, checks the resolved service against the active binding and rechecks liveness before returning. It performs no hardware reads. In automatic mode the management queue must be accepting the same session, SID and management GEM. A detached or inactive service reports `binding=unavailable`. The line contains no subscriber serial, MAC address, SLID, key or OMCI payload.

The [offline checker](../offline.py) takes `--olt openwrt/gpon/exemplo-olt.json --onu openwrt/gpon/exemplo-onu.txt` from the repository root. The synthetic ONU record comes from the guest. Epoch, revision and generation are local to the ONU. The operator must match readings from the same service and time. The OMCI field records the wire format of the last committed path change. Reads and cached retries leave it unchanged. Encryption defaults to unknown and requires a separate scheduler observation for the current generation. Capability flags and a configured key ring cannot establish it. Unknown encryption makes the comparison incomplete even if the OLT reports clear traffic. The virtual GEM device supplies an independent clear indication for the recovery trials. No board backend supplies this observation yet.

A provider claiming a known state must implement `read_encryption`. The reader fills an independent sample bound to the epoch, revision, generation, ONU-ID, Alloc-ID, GEM and RX/TX SIDs. The [driver](rtl9607c_onu.c) checks the live generation on both sides of that read. It compares the sample after programming, again after the gated CAM and GMAC checks, after publication before carrier, and during revalidation. A missing reader permits only an explicitly unknown state. Sysfs never calls the reader.

The optional [GEM reader](rtl9607c_gem.h) uses the exclusive [queue mapping](rtl9607c_qmap.h) under RTNL. The owner pins the scheduler, callbacks, routes and status source through release. Its callback must return fresh, complete data engine observations with a CLOCK_BOOTTIME timestamp in nanoseconds taken during each call. It receives no expected service values. The owner supplies a measured upper bound for the whole operation. The check can reject a late return but cannot interrupt a stalled bus transfer.

The reader checks the gated or live queues on both sides of two observations. Between the observations it reads the RX decoder and TX GEM directly, then repeats in reverse order. Those words establish the traffic type and GEM association only. The reader makes no CAM request and writes no register. Both samples must identify the same reservation, agree on clear or active status and finish before the deadline. An unknown indication returns `-ENODATA`. A failure leaves the output untouched. The ONU driver compares the observed state against the offer. The MIPS build checks the reader as a separate object and leaves it out of the passive image.

The RX2 owner can call `uf_rx2_measure_gem` under RTNL for a fresh measurement while a reservation is published. The result carries the observed engine state and four CLOCK_BOOTTIME timestamps in ns. A failure leaves the caller's buffer unchanged. A known state that disagrees with policy remains visible to the caller for comparison. The operation grants no access. The passive image has no board-specific engine reader. Reading `onu_binding` makes no hardware request.

The optional `--gem FILE` argument to `test_vm.py` exports the three timed readbacks after supply, isolation and supervision failures. The [checker](gem_history.py) matches each measurement to the recovered grant and to the interval from route withdrawal to the next IP readiness report. These comparisons use a guest that never suspends. Older captures can still be replayed without this export. See the [service series example](exemplo-serie-servico.json) and [comparison guide](../../docs/bench/PREPARATION.md) for a separate test of aligned OLT and ONU records.

The [guest](vm/fixture.c) injects 15 distinct readback faults in each of four phases and rejects the retired generations. It separately checks an absent reader, an active indication and a change in the simulated engine during service. The [virtual status source](vm/tables.h) additionally exercises 24 failed queue reads, eight direct read errors or changes and six invalid timestamps on a live path. The host requires the resulting `gemstatus=v1` line at the corresponding checkpoint before exporting data. Its five-second allowance is specific to emulation. These checks do not exercise a physical encryption engine. The [profile comparison](../omci_profile.py) checks request structure against ten classes and a declared inventory. See the [bench guide](../../docs/bench/BENCH-GUIDE.md#omci-profile-before-the-bench) for its scope.

LuCI reads `/sys/class/net/pon0/onu_service` for the phase, management state, MIB counter, queue occupancy and data binding. Inconsistent snapshots show no reading. These tests do not establish optical power, authentication, traffic encryption, a complete service model for a particular operator or interoperability with a physical OLT.

### OLT profile visibility

The archived UF-WIFI web applications for 4.0.4 and 4.11.1 both contain four OLT profiles. Both read the `vendorSelection` capability from the device feature data and default it to off when missing. Initialization returns before adding the GPON menu if the flag is off. The web server binaries contain the corresponding feature and profile field names. This establishes a software condition for displaying the menu. These files do not establish the running flag value, an optical hardware restriction or successful interoperation with a particular OLT.

To repeat the check from this repository using the original PC's local archives in the parent directory, run the command below. It checks both archived firmware slots. It reads no live device, runs no vendor executable and never changes settings.

```sh
python3 -B openwrt/gpon/check_init.py --archive-root .. --stock --profiles
```

The native driver has no dependency on this UI or an OLT brand list. Ubiquiti's [third-party OLT guide](https://help.uisp.com/hc/en-us/articles/22591874267671-UISP-Fiber-Supported-Third-Party-OLTs) excludes the UF-WIFI from its tested scope. Its [UF-WIFI guide](https://help.uisp.com/hc/en-us/articles/22591891011351-UISP-Fiber-Configuring-the-UFiber-WiFi-ONU-UF-WIFI) describes controller-side configuration of the Ethernet ports and VLANs. An actual interoperability test needs the site's OLT model, software release and approved service configuration.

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

The [register map check](check_map.py), [startup analysis](check_init.py) and [optical module check](check_europa.py) inspect local files without executing vendor binaries. The original investigation used firmware 4.11.1 and two identical 4.0.4 slots from a private backup. The duplicate slots count as one observation. None of these external files are needed for the build.

The [PLOAM codec](rtl9607c_ploam.h) runs in the driver's local activation test and in controller events. Both archived kernels use six 16-bit values for the first twelve octets of a PLOAM message. The first byte of each pair occupies the high eight bits. The checker verifies the field layout and the loops for upstream automatic messages and downstream reads. The codec validates the outgoing frame CRC before packing. On receive, the channel requires a controller that drops messages with bad CRCs. The six values alone cannot prove message integrity. The read-only board binding leaves both hardware queues untouched.

- The factory control flow selects PON mode before initializing the MAC. An error path skips MAC initialization. On both releases the checker matches the array descriptor, lane index 0, field width, off and GPON selections, field write calls, delay slots and shared failure branch in both preparation paths.
- Two SerDes preparation paths reference switch and SerDes reset fields. The code includes two 10 ms waits and a poll at 200 µs intervals for up to 1,000 attempts. The electrical role of `FEP_V2ANALOG` remains unverified.
- In both versions, both SerDes paths increment the counter in the branch delay slot. A first positive poll at 1–999 clears the [125 MHz override selector](https://github.com/jameywine/realtek-registers/blob/8da7fc70581e0d0be1adb1dde863e67c0b48692d/regfieldlist-rtl9607c.csv#L1315) (`force125`, bit 4). A first positive on poll 1,000 skips this operation, as does exhausting the loop with zero readings. The [offline checker](check_init.py) verifies the field descriptor, zero argument, read-error branch and shared continuation. An already clear selector cannot establish whether this branch ran or the clock locked.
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
python3 -B openwrt/gpon/check_init.py --stock --europa --optics-metadata
```

The checker validates the script hash and examines the [JFFS2 metadata](https://github.com/torvalds/linux/blob/master/include/uapi/linux/jffs2.h) of the config and hardware partitions. It skips file contents and rejects unsupported layouts, bad metadata checksums, unresolved entries and disagreements between the two partitions. The observed filenames select `europa_drv_8290.ko` in the 4.11.1 script. This comparison predicts the software branch for the archived filenames. It cannot prove the fitted optical chip revision, the calibration values, or the driver currently loaded by a different firmware. The script and modules are never executed.

### Factory optical profile

The [native reader](rtl8290_profile.h) runs at probe time on the UF-WIFI when the read-only device tree property is set, the lane is off and both reset bits are clear. It uses two fixed NOR ranges. It reads each 4 KiB block twice per pass to catch unstable reads. A temporary 240 KiB buffer holds one partition at a time. Before parsing each block on the second pass the driver compares it byte for byte with the first pass, including erased space. A change returns `-EAGAIN` and leaves the output empty. The kernel wipes the workspace on release. It resolves the latest root directory entry for `europa.data`, checks node and data CRCs and accepts only one complete zlib fragment per partition. A live `rtl8290b.data` entry prevents selection of this layout.

Each file must decompress to exactly 1,600 bytes. When the files match and the A4 length is valid, the driver keeps A0, A2, A4 and the three APC fields in private memory. Failed checks leave the profile unavailable. The driver exports only the result through `/sys/class/net/pon0/onu_optics`, `uf-gpon optics` and LuCI. Even `state=matched` reports `calibration=unverified`. The reader never writes to NOR or the transceiver. It has no path to enable TX.

Run the C reader against synthetic images or compare it with the independent Python reader on a local 32 MiB backup. The second command uses a private file outside the repository.

```sh
python3 -B openwrt/gpon/test_europa.py
python3 -B openwrt/gpon/test_europa.py --backup ../private/stock-v4.0.4/UF-WIFI-32MiB-nor.bin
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

The [route test](test_status_route.c) runs the MIPS checks with synthetic
firmware nodes and clock references. The [guest](vm/guest_status_bus.h)
uses Linux software nodes, the I²C core and a virtual bus. Only the
guest build selects `UF_STATUS_GUEST`. Neither test supplies a physical
board profile or enables the masters in the published device tree.

### Optional GPIO supply backend

[The supply backend](rtl9607c_supply_gpio.h) accepts four distinct GPIO descriptors from a board owner with exclusive lifetime control. The two outputs request TX inhibition and supply power. Two separate inputs must report physical inhibition and supply state. The backend never requests lines by number, changes pin directions or releases TX. The owner must verify electrical independence, line assignments, polarities, timing and fail-safe behavior for the actual revision. Neither the archived script nor the virtual chip identifies this wiring.

1. Provide a zeroed `struct uf_supply_gpio` in the board context. Request already qualified descriptors, prove the assembly is off and inhibited, then call `uf_gpio_bind` under the owner's serialization. Pass each expected polarity explicitly. An absent, duplicate, wrongly directed, sleepable or polarity-mismatched line fails before any command. Preserve the descriptors and configuration through detach and all callbacks.
2. Use `uf_gpio_inhibited` in the calibration guard and `uf_gpio_powered` in the supply guard. The owner must resolve its context even at the initial off check, before the controller copies the optics operations. Do not use an output latch as input. Forward `power` to `uf_gpio_power` with the controller's absolute boot-time startup deadline. The controller must still call shutdown on any failure, including a write that changed the supply despite returning an error.
3. Call `uf_gpio_assert_inhibit` on hold and immediately on halt. The first command or feedback error stays latched for this binding, including when the halt callback has no return value. Shutdown still sends the cutoff request. The owner remains responsible for stopping DMA, gating the data path and maintaining the independent electrical interlock. Never recycle the binding after a failed shutdown.
4. Derive `rise_us`, `fall_us` and `poll_us` from measured limits. The first two bound the individual power callbacks. The third limits the requested wait between feedback checks. A sample reaching its deadline fails. The existing startup, settling, total shutdown and supervision checks also apply. Linux scheduling can delay the actual wait.

[The MIPS build](../build.sh) compiles a standalone object and checks its GPIO imports while excluding it from the monitor. [The shared tests](test_supply_gpio.c) use a synthetic clock and pins. [The guest](vm/guest_gpio.h) registers an isolated Linux GPIO chip and connects the feedback and power operations to the virtual controller. Its callbacks model synchronous edges. The monitor still reserves its optical pins and has no board binding.

The [calibration fixture](vm/guest_calibration.h) calls `uf_gpio_calibration_check` for each sample around approval and each transfer. A successful power acknowledgement records the original startup deadline. The check reads inhibition, power and inhibition again. It rejects late observations, a clock moving backwards and any change to the deadline. Halt, cutoff or a failed sample invalidates the remaining checks for that startup. The host and MIPS tests use synthetic pins for all 16 polarity combinations. Physical line assignments, delays and calibration limits remain unknown.

### Supervising optical startup

An automatic scheduler must supply a positive `startup_timeout_ms`. The controller starts a boot-time clock deadline immediately before requesting power. The interval covers the initial profile transfer, the wait between attach and start, the checks on both sides of lane preparation and IRQ setup. The five-minute allowance in the diskless guest only accommodates emulation. The board has no assigned timeout.

The same owner must specify positive `settle_us` and `shutdown_timeout_us`. The minimum settling interval must fit strictly inside the startup limit. Before requesting power the controller checks TX inhibition on both sides of the off indication. Settling starts only after the first independent on indication. Each sleep requests at most 1000 µs before the next check of both signals. Scheduler latency may extend the sleep. The final check and the startup deadline still apply. No profile transaction runs during the wait. The synchronous path holds RTNL, so the owner must bound the wait and provide an electrical interlock between samples.

The watchdog starts when attachment succeeds, even before an IRQ exists. It checks TX inhibition and independent supply feedback while the owner has yet to start. Its next check uses the shorter of 100 ms and the remaining startup interval, rounded to kernel ticks. The start path also tests the deadline synchronously. After IRQ setup the regular watchdog takes over. The fast `powered` and `inhibited` callbacks must use independent feedback without optical I²C transactions. A stalled callback, scheduling latency or RTNL contention can delay shutdown. The owner must bound individual operations and provide independent hardware protection.

An automatic scheduler must also provide a positive `supervision_timeout_ms`. Entry into O2 arms this deadline in boot time. The watchdog aims to run at least twice within the interval, subject to kernel tick resolution and the existing 100 ms and TO1 limits. Only a full pass with frame progress, successful GTC dispatch and valid paths may renew it. IRQs and traffic cannot extend the interval.

The GMAC service check and OMCC queue admission read the atomic deadline without RTNL. On expiry the first observer latches it until shutdown. The worker records `last=watchdog` and the phase when it can run. These checks cannot cancel work already admitted or revoke DMA ownership. The five-minute guest interval has no physical timing significance.

On shutdown the controller starts its cutoff timer before closing admission and masking the interrupt. A staged attachment can also fail before admission. The controller halts the line, checks TX inhibition and requests power removal even after a failed check or an expired deadline. It requires two independent off readings with another inhibit check between them. An error or a final reading later than the cutoff limit blocks further attachments, including the explicit scheduler, for the controller lifetime. The timer detects a late return and cannot preempt a stalled operation. The [host and MIPS checks](test_supply.c) use a simulated clock to exercise both boundaries. Detach cancels pending work even when no IRQ was requested.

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

The [guest-only layout](vm/calibration_map.h) interleaves two banks across
four RAM windows. The [fixture](vm/guest_calibration.h) compares all 640
bytes directly against the source, checks 384 untouched bytes, exercises
14 faults and checks cleanup after shutdown. Run [test_calibration.c](test_calibration.c)
through `test_shared.py` for host and MIPS coverage. No test establishes the
revision, wiring, current limits, calibration or optical power of a board.

### Transceiver control and calibration

The [transceiver adapter](rtl8290_transceiver.h) couples the GPIO supply to
the volatile calibration transaction. The diskless guest uses it on every
automatic start. The MIPS build checks its kernel imports separately and
keeps it out of the passive images. The [board map](mapa-transceptor.json)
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

[The integration tests](test_transceiver.c) exercise all 16 polarities,
each possible single-byte position, an early transfer, lost acknowledgements,
source and destination drift together, and a failed discard. Run them from
the repository root with `bash scripts/test.sh`. Only the guest supplies
the synthetic reference, window mapping and virtual GPIO chip for Linux.
The two copies of the factory file alone cannot qualify a reference.

### Offline RX telemetry correction

Run [the RX comparison](rx_calibration.py) on an existing record of a
receiver with TX inhibited. It needs no OLT session or TX readings.

```sh
python3 -B openwrt/gpon/rx_calibration.py openwrt/gpon/exemplo-ajuste-rx.json
```

The [example](exemplo-ajuste-rx.json) is fictional. Use local labels,
an instrument certificate valid on the observation date, and decimal strings
in dBm or dB. Times are nanoseconds on one aligned monotonic clock.
`incerteza_ns` bounds each timestamp including clock alignment.
`incerteza_db` must cover the uncertainty of the comparison at the same
reference point. Use the instrument's RX range, uncertainty floor and
minimum guaranteed window. Each window must contain the ONU reading even
at the stated timing uncertainty. Missing observations stop the calculation.

Supply 4 to 64 pairs, with at least two distinguishable levels in each
phase. The `ajuste` phase fits one additive correction. For every pair,
subtract the ONU reading from the reference and expand the difference
by its uncertainty. The midpoint of the two outermost endpoints minimizes
the largest possible absolute error. The later `validacao` samples never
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

The [PC and MIPS test](test_board.c) uses the real transceiver and supply code
with a model of RX2 and the controller. In the [guest](vm/guest_board.h) the
three scheduler recoveries run through this owner. After the final stop the
console holds one `board=v1` record. Neither test provides evidence about the board. The
physical integration still needs the values listed in [PREPARATION](../../docs/bench/PREPARATION.md).

### Why a zero TX reading is inconclusive

The [optical module checker](check_europa.py) links the stock `_rtl8290_is_tx_disabled` helper to the same 276-byte function body in both 4.11.1 modules. It verifies the paired MIPS relocations, helper call and branches in the RTL8290 power getter. One branch stores zero in both output slots and returns success after a software disable decision. Another path calls a register setter. The DDMI transmit-power routine also calls a setter. Running these routines as passive measurements could change the hardware.

The checker reads existing files on the PC. It never loads the modules or contacts the optical chip. These findings apply to the identified RTL8290 routines. They do not identify the fitted chip revision or establish the state of the emitter on this board. The RAM image leaves I²C disabled.

## Testing the reset writer

The optional [lane adapter](rtl9607c_lane.c) connects the controller's independent supply and inhibit feedback to the [writer's guard](reset_writer.h). Its only caller is the diskless guest. Under RTNL it copies the owner's hooks and original deadlines. Each wait receives the earliest of the current phase cutoff, the reset budget and the controller's original startup deadline. The controller checks supply and TX inhibition before and after each successful observation or hook. An observation must carry a CLOCK_BOOTTIME timestamp from within that call. The guard includes the final feedback time in the cutoff. A changed startup deadline, failed interlock or stale sample stops the attempt. The adapter requires a completed reset in O2. The controller still checks the profile, isolation, DMA and line before beginning an epoch.

The [PC and MIPS test](test_lane.c) exercises the adapter, the controller's supply check and the real writer with a RAM regmap. Each build rejects ten faults at each of 28 observations and four faults at each of six hook calls. With the burst gate held and no lock evidence, it repeats the same faults at 26 observations and six hook calls. The tests check the effect of retrying the stopped transaction, the limit passed to each hook and all 16 MAC state codes. In the Linux guest, seven faults are injected at each of four points, after the clock update, assertion, release and final GTC read. The guest checks the recorded clock and reset effects and rejects a separate O1 result. The [replay check](test_vm.py) requires a single ordered `laneguard=v1` summary.

The diskless [guest](vm/guest_lane.h) runs the writer on a separate memory-backed Linux regmap during `prepare_lane`. It checks power feedback, reference and lock, the clock update and both MAC reset writes. It injects a lost supply acknowledgement, failed readback, reference loss, failure at each write and missing lock after a positive poll. It also tests the two IRQ preconditions and a lost shutdown acknowledgement followed by a rejected attachment. It expires each of the five phase deadlines independently, including a deadline with reset asserted. The virtual controller must cut power, withhold the epoch and refuse a second start on the same attachment. Only the guest module links this implementation to the controller.

The [writer](reset_writer.c) implements the 125 MHz override release and the MAC reset with Linux regmap calls. The [build](../build.sh) compiles the source against the pinned MIPS kernel headers as a separate object. It also compiles the lane adapter separately and rejects a kernel containing `uf_lane_prepare`, `uf_init_mac`, `uf_clock_handoff` or `uf_reset_mac`. The running driver remains read-only. There is no device binding, register editor, boot hook or ubus reset method.

All readers using [uf_word](rtl9607c_gpon.h) require a zero return and a fresh word. Each read starts with the invalid all-ones sentinel. The caller receives a value only after a successful check. The [host and MIPS tests](test_core.c) inject empty reads and positive return codes at all 75 positions across three sequences, including the last read of the assignment check.

The [RAM test](test_reset.c) compiles the **same writer** with a [memory-backed regmap](test_regmap.h). It starts at the observed `RST_DONE=0`, `SOFT_RST=0` combination. Only the test supplies the board-specific lane preparation, wait and finish callbacks. It simulates an off lane followed by GPON selection, a positive observation on the second poll, a separately confirmed lane lock, clock override release and MAC reset completion. The controller verifies mode before entering the poll, during the poll, before reset and after downstream decoding. It returns a sample only after the final interlock check succeeds.

There is no physical implementation of the lane callbacks. The test never writes the shared switch reset, analog configuration, transmitter pins or I²C bus. The live startup check never reads the analog poll register. The simulated lane flag is a control-flow input and cannot establish clock lock.

### Startup with the burst gate held

The board starts with the burst override selected and its value 0. On 23 December 2026 the [wake test](../../docs/bench/WAKE-TEST.md) completed the MAC reset in that state. The writer now accepts it and follows the same register sequence.

- It keeps the 125 MHz override selected. The only updates it makes are setting and clearing `SOFT_RST`.
- `RST_DONE` may already be set after lane 0 enters GPON mode. The reset request must clear it, and a new completion must follow.
- Lane lock is not required for the MAC reset. The writer records this waiver itself and rejects an observer that supplies it. The [receiver check](rtl9607c_receiver.c) still requires reference and lock before an epoch.
- Both output enables must be clear. Any change to the transmitter fields or the clock word stops the attempt.

A selected override with value 1 is always refused. With the override off, the lock requirement and clock handoff described below still apply. Isolation, transmitter inhibition and a verified reference are required in both cases.

The [board-state test](test_held.c) covers this sequence with the real writer and a RAM regmap. The RAM test packaged in the recorded image predates it. `UF_PACKAGED_TEST` in [build_reset.sh](build_reset.sh) keeps that binary unchanged until the next image is recorded.

This sequence has not run on the board through this writer. There is still no physical implementation of the lane callbacks.

### Run the tests

1. Run `bash scripts/test.sh` on the host to exercise the sequence and failure cases without a board.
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
