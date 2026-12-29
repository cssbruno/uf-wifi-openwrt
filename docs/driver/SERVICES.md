# Services from the provider

How the settings that the OLT sends become connections, queues and VLANs.

## Service provisioning

The netdevice notifier rejects links from the PON parent or its VLANs to a Linux bridge, stacked VLANs, service tags and DSA-reserved VIDs. A customer interface can exist before it has a grant. Opening it requires a live assignment. The boot and learned VLANs use loose binding so that a parent restart leaves them down. Linux also leaves an already opened loose-bound device up on a parent stop. The ONU stop path therefore closes each active direct VLAN of the retiring grant, including VID 0 for a native grant. It looks up the VLAN by protocol and ID under RCU and closes it under RTNL outside the read section. It preserves the device and its configured addresses. A subsequent service must explicitly open the loose-bound interface again.

Each stream carries a [VLAN grant](../../openwrt/gpon/rtl9607c_data.h) with up to 17 strictly increasing customer VIDs in 1–4083 and an explicit native flag for untagged frames and VID 0. The pinned DSA driver reserves 4084–4094 for internal use. An empty grant is invalid and changing a grant requires a new service generation. Creating a LuCI interface grants no traffic. The driver checks VLAN device activation and applies the same policy to RX and TX, including hardware tag metadata. Stacked tags, 802.1ad and unprovisioned VIDs are dropped. The virtual scheduler supplies the grant. When the inventory describes the subscriber side, the [bridge model](#subscriber-side-model) derives the VLANs from provisioning and `offer` refuses any other set with `-EACCES`. The [provisioning layer](#provisioning-from-a-plan) can build the offer from that result. The port mode still has to be qualified on the actual switch.

The [DSA integration](../../openwrt/gpon/vlan.patch) uses the pinned driver's one-word VLAN table API. Binding the callbacks performs no table access. An exclusive owner must already have enabled ingress filtering on port 5, global filtering, PVID 0 on port 5 and KEEP egress on ports 5 and 9. The controller checks these settings without changing them. The default LAN setup alone does not satisfy this precondition. Before automatic power-up the controller checks all 4,096 entries for an existing port 5 member or untag bit, including reserved VIDs.

After the scheduler reserves and drains data streams, installation compares the selected rows with the current LAN shadow. A regular VID with no LAN members gets CPU membership and IVL for the duration of the grant. A native grant adds port 5 to VID 0 while preserving the standalone CPU and copper ports. The transaction checks the complete changed word after each write and checks the full grant again before and after publication. DSA retains the PON membership when a bridge change rebuilds a regular VLAN. PON membership stays outside the LAN ownership and untag arrays.

On withdrawal the controller waits for quiescence, then walks the rows in reverse and computes the LAN state from the current DSA configuration. A lost completion can leave a changed row even when the write returned an error. Removal reads back the result, preserves foreign changes and blocks further service when cleanup is uncertain. The watchdog verifies the whole active grant and checks 32 more table entries per pass. A full rotation takes 128 successful passes. The audit is periodic and cannot replace hardware isolation.

The [start path](../../openwrt/gpon/rtl9607c_rxtx.c) checks the shared GMAC immediately before lane preparation, after rechecking the optical profile following reset, and after VLAN and IRQ preflight. Each check confirms the original conduit, management RX ring and poller. It reads the eight Ethernet configuration registers twice and rejects stale PON or management reservations and pending transfers. A failure records `dma` in phase 0, requests shutdown and prevents a new epoch. These reads leave LAN traffic and IRQ status alone. They cannot establish clock stability or prove copper continuity.

After the inhibited lane reset the controller repeats all five VLAN port checks and the full 4,096-row scan. It checks the supply, TX inhibit and startup deadline before every batch of 32 rows and after the last one. An unexpected port or row aborts startup without rewriting the switch. The controller rechecks the isolation masks and idle switch IRQ before opening a new epoch.

The [switch transaction](../../openwrt/gpon/rtl9607c_tables.c) reads 11 isolation masks under RTNL and refuses an existing path to PON. With the management gate closed, it changes only the two directions between PON port 5 and CPU port 9. It verifies the masks, preserves LAN forwarding and attempts both cleanup writes after a failure. Unconfirmed closure blocks a new attachment. The automatic watchdog checks isolation and the active management mapping, RX layout and forward progress of the 30-bit superframe counter. A wrap is valid. A stall stops the session, and so does a second backward jump in a row. One jump is allowed, because an OLT may start its counter again. In the router images, [frame-sync.patch](../../openwrt/gpon/frame-sync.patch) skips this comparison while the MAC reports loss of multiframe sync (LOM) with a good signal, because G.984.3 keeps such an ONU in service. The first periodic sample with sync becomes the new reference, even if only the initial read, an interrupt or a BER check saw the loss. After 10 s the counter must run again, whatever the alarm says, so a receiver that hangs still restarts. The [fuzz test](../../tests/driver/test_fuzz.py) covers both. These paths require an exclusive scheduler and run only on the synthetic register bus in tests.

In O5, the [service handler](../../openwrt/gpon/rtl9607c_service.h) decodes Assign_Alloc-ID and Configure_Port-ID and builds an acknowledgement for each accepted copy. The implementation follows [ITU-T G.984.3, clauses 5.5 and 9.2](https://www.itu.int/rec/T-REC-G.984.3-201401-I/en). The scheduler applies the change. The controller stages six 16-bit words in the urgent PLOAM queue and checks the O5 state, both ONU-ID fields, alarms, queue selection and capacity before enqueueing. Both [archived kernels](../../tests/factory/check_init.py) use the urgent queue for this reply. Only the hardware scheduler can use an upstream transmission opportunity. A queue error invalidates the session. Deactivation clears the assignments. Replacing the management channel or losing the active allocation invalidates the Ethernet mapping. If the urgent queue is full, the controller waits up to about 1 ms. Then it drops that copy without any side effect, and the next copy gets another chance. A withdrawal does not wait: it takes effect at once, and the next copy gets the acknowledgement. A new management port in place of a live one still ends the session without room.

A withdrawn Alloc-ID can go to another ONU as soon as the OLT reads the acknowledgement. The controller therefore closes the service on it first and acknowledges afterwards. If that closure is not confirmed, there is no acknowledgement and the session ends.

In router images, the [line readiness check](../../openwrt/gpon/line-ready-ack.patch) selects the urgent queue and checks it once. The check sends no reply, so it can proceed when the queue is full. Separately, if the [service restore worker](../../openwrt/gpon/restore-retry.patch) cannot acquire RTNL, it schedules another attempt in 50 ms.

During shutdown the controller checks that the switch stopped routing GPON interrupts. If the readback fails, [irq-unroute.patch](../../openwrt/gpon/irq-unroute.patch) keeps the route marked as active and retries at the next halt, even if the line has already stopped.

An OLT sends each activation message three times and broadcasts others that an ONU may not need. The [receive loop](../../openwrt/gpon/rtl9607c_rxtx.c) drops repeated, foreign, malformed and unsupported messages in every phase once the FIFO has moved on. They no longer end the session. An assignment that nobody asked for, a bus error or a channel fault still does. A transition can leave messages in the FIFO that raise no new event. The interrupt thread repeats its pass up to four times for them, then the watchdog continues at once.

In O3 the first serial request allows one Extended_Burst_Length in the same receive batch. The message can revise lengths set before the request, even across the 32-message processing limit. An identical repeat also consumes that allowance. An empty FIFO, a new message interrupt or a second serial request closes the batch.

Two orders of the OLT have their own cause in `onu_guard`. Deactivate_ONU-ID ends the session as `deactivated`. Disable_Serial_Number ends it as `disabled`. Every later start then goes to O7: the receiver runs with the laser blocked, and only the message of the OLT that lifts the order brings the ONU back to O2. Neither the session owner nor a new attachment can end that silence. In the router images, [disabled-serial.patch](../../openwrt/gpon/disabled-serial.patch) ties that order to the serial number that it named, so a corrected number registers without a restart of the router.

A new Ranging_Time in O5 changes only the response delay. The laser stays unblocked, as in the factory driver, because an OLT may give up an ONU that misses four frames.

The [key exchange](../../openwrt/gpon/rtl9607c_keys.h) answers Request_Key and Key_Switching_Time in O5. It is off unless the scheduler sets `key_exchange`, and the board has no scheduler yet. For each request the controller makes a random 16-byte key, writes it to the inactive slot of the key engine and only then queues the two Encryption_Key fragments, three times over. A new key moves the previous switch time into the past. The switch time is written once, read back and compared with the superframe counter. Every valid copy is acknowledged, and a copy whose reply does not fit the queue leaves the switch in place for the next one. A time that has passed, or a switch without a new key, gets no answer. A key that was only half announced is dropped, and the OLT asks again. An engine that does not respond ends the session. Upstream traffic is never encrypted in GPON, so only reception uses the key.

The register sequence comes from odi-oss and matches the [archived kernels](../../tests/factory/check_init.py). The [host and MIPS tests](../../tests/driver/test_keys.c) check the bytes, the order of the writes, repeated and late messages and every bus fault. The [guest](../../tests/vm/guest_keys.h) runs the exchange through the real controller and interrupt thread. No test decrypts a frame, and no real OLT has asked for a key. [Related projects](../RELATED-PROJECTS.md) lists what is still missing.

The [maintenance messages](../../openwrt/gpon/rtl9607c_oam.h) follow G.984.3, clauses 9.2.3 and 9.2.4. They are active only with a complete scheduler that owns the optics:

- **Encrypted_Port-ID** sets the AES bit of the port and is then acknowledged. The management stream changes in place. For the port in use, the controller closes the service and refuses an offer that contradicts the OLT. A port keeps the owner's setting until the OLT states one. A MIB Reset does not clear it.
- **BER_Interval** sets the reporting period in 125 µs frames. [G.984.3 §9.2.1](https://www.itu.int/rec/dologin_pub.asp?id=T-REC-G.984.3-201401-I%21%21PDF-E&lang=e&type=items#page=58) calls for a separate acknowledgement for each valid copy. When the urgent queue is full, the driver retains up to 32 acknowledgements in order, one full receive batch. It tries to free space before refusing more. At the limit, sustained backpressure can still cost a reply. A new interval or a stop request preserves the oldest retry deadline. The worker retries up to three replies per pass, before any Remote Error Indication (REI), at the next report deadline or after 1 ms, whichever comes first. Leaving the session discards the backlog.
- Each REI carries the accumulated block errors and a four-bit sequence number. The sequence advances once per queued report, modulo 16 ([G.984.3 §9.2.4.8](https://www.itu.int/rec/dologin_pub.asp?id=T-REC-G.984.3-201401-I%21%21PDF-E&lang=e&type=items#page=71)). A full queue preserves the count and sequence. Changing the positive interval in the same session preserves unreported errors and starts a new period. Repeating the interval keeps the deadline. Zero stops measurement and clears the count. A late worker sends one report and returns to the original schedule. RTNL contention, scheduler latency and upstream grants still affect delivery. The [virtual clock tests](../../tests/driver/test_ber.c) exercise changes while a retry is pending and after it is due.
- The 32-bit block counter clears on read. A raw value of `0xffffffff` requires a successful second read below that value before the driver accepts a saturated count. A bus error or a second all-ones word ends the session.
- **Change_Power_Level** gets no reply and changes nothing.
- **Assign_Alloc-ID with the default Alloc-ID** is acknowledged without a table write, because the management route already owns that allocation. Withdrawing it is ignored.

The [host and MIPS tests](../../tests/driver/test_oam.c) check the bytes, copies, malformed messages and bus faults. The [virtual clock](../../tests/driver/test_ber.c) checks queue submission, delayed acknowledgement, period changes, saturation and scheduling under contention. The [guest](../../tests/vm/guest_oam.h) runs the same messages through the controller, its tables and its worker.

## Subscriber side model

The [bridge model](../../openwrt/gpon/rtl9607c_bridge.h) covers what an OLT usually creates after the GEM port. It follows the managed entity definitions in [G.988](https://www.itu.int/rec/T-REC-G.988/en), clauses 9.2, 9.3, 9.5 and 9.12, and has no list of OLT brands. The unit keeps its own identity. No vendor-specific entity is offered or expected. Without this side of the inventory the handler answers exactly as before. No board supplies it yet, so the current images do not offer these entities to an OLT.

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
| 1, processing error | The one bridge, filter, mapper or tagging entity, both ports or all 12 rows are in use. Get Next without a matching Get |
| 2, not supported | An action such as Test, Reboot, software download or Set table |
| 3, parameter error | Get Next after the table copy expires, spanning tree, two UNIs in one bridge, a filter on the UNI side, tagging on the GEM side, VLAN filters by priority or TCI, VIDs above 4083, a fixed priority, a priority copied from DSCP, two tags, an Ethertype filter, a downstream mode other than the inverse, or a port speed or loopback setting that is not the default |
| 4, unknown entity | Multicast (281, 309 to 311), traffic descriptor (280), traffic scheduler (278), IP host (134), circuit pack (6), VoIP, performance history and all others |
| 5, unknown instance | A UNI, queue or created entity that does not exist |
| 7, already exists | Create with an instance in use |
| 9, attribute failed | An optional attribute that the driver does not have. The others in the same Set are applied |

A mapper with a null pointer in one priority asks for those frames to be discarded. This driver has one GEM port for all priorities, so the service waits until the eight pointers match. The default row for frames with two tags is accepted although `pon0` always drops stacked tags. Learning, unknown address handling, the bridge timers, queue weights and back pressure are stored and have no effect with two ports and one GEM port.

Accepting these entities does not add features to the hardware path. There is still one T-CONT, one GEM port and one service. There are no alarms, attribute change notifications, multicast, clock from Sync Time or software download. ONU2-G does not report its connectivity capabilities. An OLT that depends on one of them will stop at a refusal. Interoperability with any OLT remains untested.

`/sys/class/net/pon0/onu_provision` shows the result to an administrator, with or without a live service. The `handoff` field is `none` (no GEM port or no subscriber side), `waiting`, `exact` or `any`. `untagged` tells whether frames without a tag may pass. With `any`, `vlans` lists the VIDs left out. The attribute has no serial, address or message content.

The [bridge tests](../../tests/driver/test_omci_bridge.h) use invented identifiers and run on the PC and on MIPS. They cover the three common sequences in both message formats, all 720 orders of six steps, truncated messages, reserved values, instance and table limits, reset and resynchronization. Each request is sent twice. Every create, delete or set that succeeds advances the MIB counter once, also when it repeats the present values, because the OLT counts it the same way. The copy never does. For 800 random filters and rule sets, the derived VLANs are compared with a separate frame model. The guest checks that a different offer is refused without disturbing the live service.

## Several connections

Many OLTs create one GEM connection per service, each with its own T-CONT, mapper, bridge port and VLAN filter, plus one for multicast. The [connection model](../../openwrt/gpon/rtl9607c_links.h) keeps them all in the MIB and hands one to the driver. It is off unless the owner sets `tconts` in `struct uf_mib_profile` to the number of T-CONTs, up to eight, and lists upstream queues for each. Without `tconts` every reply stays as described above.

The owner names the VLAN it wants in `service_vid`. Zero means untagged frames, and in the router images also the only VLAN that the OLT names, if there is no untagged service ([auto-vlan.patch](../../openwrt/gpon/auto-vlan.patch)). Then the service opens 3 seconds after the last change instead of 0.2, because the first of several services also looks like the only one. A connection is selected when the MIB grants that VLAN to it. The virtual interface is asked before the Ethernet port. Some OLTs list the VLAN in the filter of the GEM side but let the tagging table of the subscriber port discard it, because they expect the router in the ONU to add the tag. That filter is then enough, for this one VLAN. If two connections qualify, none is taken and the service stays closed.

There is room for 12 GEM ports, 4 GAL profiles, 48 bridge entities and 2 tagging tables. A Create beyond that gets result 1. A tagging row for one priority or Ethertype is stored and answered, so that the OLT can finish, but it grants nothing. The VLAN it names stays closed to later rows, unless the row is for a priority that `pon0` never sends. Changing a connection that is not selected never interrupts the service.

For this profile, the OLT associates a user T-CONT with an available Alloc-ID by an OMCI Set. PLOAM grants alone leave the T-CONT unassigned (0xffff), regardless of their order. The same rule applies after a MIB Reset. With [alloc-ids.patch](../../openwrt/gpon/alloc-ids.patch), withdrawing an Alloc-ID suspends its service and preserves the MIB. Assigning that same ID again restores the association unless the OLT cleared or replaced it. A new Alloc-ID for another service, or a Set of a value that `pon0` does not use, leaves the traffic running. A withdrawal for another service still reopens it. With [port-tcont.patch](../../openwrt/gpon/port-tcont.patch) a Set may also move a GEM port to another T-CONT. If the port names an upstream queue, the same Set must provide a queue on that T-CONT.

An unbound downstream-only CTP can become bidirectional in a Set that names its T-CONT. The resulting upstream queue must belong to that T-CONT. A live broadcast or multicast binding prevents the conversion. Broadcast option 6 keeps its service, termination and GAL pointers null. A rejected Create identifies the incompatible fields.

An OLT can move an Ethernet GEM IW TP to a free CTP of the same direction, change its GAL profile, or do both in one Set. The new CTP keeps its own port, queues and T-CONT. The change to both slots and any change to forwarding are committed together. An occupied destination, unknown profile or invalid remaining field leaves the original connection intact. [The regression tests](../../tests/driver/test_omci_links.h) check both OMCI formats, including retries and a subsequent MIB upload.

With `tconts` the handler also accepts what recorded OLTs send for every ONU: downstream-only GEM ports, the multicast interworking TP (281) with bridge port type 6, spanning tree, battery monitoring, a zero queue weight, a filter VID filled in later and rows for stacked tags. These are stored. Multicast is not forwarded, there is no battery, and `pon0` still drops stacked tags.

The router images add [olt-answers.patch](../../openwrt/gpon/olt-answers.patch), because recorded OLTs also send what the original headers refuse. With `tconts` only:

| Request | Original answer | Router images |
| --- | --- | --- |
| Traffic descriptor (280) and a GEM port that names one | 4 and 3, no service | Stored. The OLT polices its own rates |
| GEM port with a queue of another T-CONT or an unknown queue | 3 | 3. The previous service stays in place |
| Downstream-only GEM port with an upstream or unknown downstream queue | — | 3 on Create or Set. No upstream pointer is required |
| Set of Related port on priority queue (277) | 3 | 3 even when repeating the stored port. Set the weight separately |
| 802.1p mapper with several GEM ports or empty priorities | Accepted, but the service never opened | The GEM port selected by the admitted VLAN and priority, as described below |
| Ethernet frame size above 1522 in the same Set as the unlock | 3, the port stays locked | Accepted. `pon0` keeps its 1500-byte MTU |
| Nonzero scheduler pointer of a queue (277) | 3 | 3. The profile has no traffic scheduler |
| Cardholder (5) and circuit pack (6) of each slot | 5 and 4 | The three integrated packs report the ONU-G serial and version. Their queues are counted locally, so ONU2-G reports zero global queues |
| PON interface (263) | 0x8001 only | Get, Set and MIB Upload use 0x8001 only. The single-connection profile keeps instance 1 |
| Multicast profiles (309, 310, 311) | 4 | Stored. Multicast is not forwarded |

The upload no longer lists an Ethernet or virtual port twice after the OLT writes to it. None of this grants a VLAN. The filter and the tagging table decide as before.

[port-filter.patch](../../openwrt/gpon/port-filter.patch) covers rules in other places, again with `tconts` only. A VLAN filter on the subscriber port narrows the grant to what both filters list. A tagging table on the port of the GEM side has no equivalent here, so that connection gives no service, unless the table passes every frame as it is. A filter that lists a VID above 4083 is stored, and that VID gets no grant. Before, the first two were stored and ignored, and the refused filter made its connection look open to any VLAN.

The 802.1p priority has patches of its own, [priority.patch](../../openwrt/gpon/priority.patch) for the model and [priority-tx.patch](../../openwrt/gpon/priority-tx.patch) for the driver. The owner states a priority from 1 to 7 in the order, `laser-on vlan=600 priority=5`, or none. If the tagging table of the OLT writes a priority into the VLAN, that one counts. The driver then writes it into each frame, because the flow table of Linux forgets the priority of a VLAN. Without a statement a frame keeps what Linux gave it. With several connections, a mapper with one GEM port per priority leads to the port of the priority in use, and a row for one priority counts only if the service has it.

[mapper-selection.patch](../../openwrt/gpon/mapper-selection.patch) checks both port filters before choosing a GEM. A subscriber table that grants the requested service takes precedence over a fallback that relies only on the GEM-side filter. If both subscriber tables grant it, the virtual port still wins. With an explicit priority, deleting its interworking TP or clearing its pointer suspends the path, even if a fallback on the other port would pick priority 0. When no priority is specified for a VLAN, a single available target can also be used.

The driver can use one GEM path at a time. Each tagged VLAN in an exact grant must lead to the selected interworking TP. Untagged traffic must reach it through the fixed priority or through all 64 DSCP entries. For example, if the selected VLAN 110 uses GEM 0x480 and VLAN 120 uses GEM 0x400, the plan for 0x480 excludes VLAN 120. Automatic selection checks for ambiguous offers before removing VLANs from another GEM. A table on the GEM side that sets a fixed priority, derives it from DSCP or clears the drop eligibility bit (DEI) changes the frame. This firmware cannot implement those rules on that side and keeps the connection closed. The [tests](../../tests/driver/test_priority.c) exercise both subscriber ports, multiple GEMs, priority writes and admission of the resulting frames.

The default Alloc-ID, which equals the ONU-ID, enters the table in the same step as the ONU-ID. For each additional grant, `apply()` assigns a free slot from the board's plan before the acknowledgement. A T-CONT with a slot but no service sends idle frames and an empty queue report.

When every slot is in use, new grants wait for a withdrawal. The driver preserves the order of the first 32 outstanding grants and records any excess in a bitmap. Removing an ID from a full list promotes the lowest still assigned ID outside the list to its tail. This preserves the order of the queued IDs while recovering grants whose arrival order the bitmap cannot store. The [provisioning tests](../../tests/driver/test_provision.c) withdraw the first 32 grants and verify that a surviving grant can carry a service without another assignment.

Any user can read `/sys/class/net/pon0/onu_offers` in the router images ([onu-offers.patch](../../openwrt/gpon/onu-offers.patch)). It says what the OLT configured, also while no service opens, so that a page can name the VLANs to a person who does not know theirs:

```
offers=v1 connections=5 open=0 vlans=110,120,130,140,150 lost=-
```

`connections` counts the GEM ports in both directions that lead to a bridge port, without multicast. `vlans` lists the VLANs that their filters name, or the tagging tables where there is no filter. `open` counts the bridge ports that name none. `lost` lists the GEM ports of the service's mapper for priorities that the service does not have. Frames from the OLT on those ports are not received, and the kernel log names each once per session. An empty list is `-`. Without a line in O5 the whole answer is `offers=unavailable`. The [collector](../../openwrt/gpon/rtl9607c_offers.h) only reads. It grants nothing, and the choice of the service never looks at it.

The collector checks both ends of each interworking link. Several bridge ports may name the same mapper. Their filters all contribute VLANs, but each GEM Port-ID counts once and the active GEM stays out of `lost`.

The forwarding decision also checks protocol-specific rules before accepting a default for untagged traffic. A rule that drops ARP, for example, prevents a general untagged grant. A priority change on the ANI side that the hardware cannot apply also suspends that path. A rule that matches priority 5 and writes back 5 preserves the priority. The driver checks the VID, TPID and DEI as well before treating such a rule as transparent. Removing a conflicting rule lets the driver evaluate the path again. These checks follow [G.988 §9.3.13](https://www.itu.int/rec/T-REC-G.988-202211-I/en) and leave the management channel available.

An ANI rule can select just one VID, EtherType or DEI even when its priority filter is 8 (any priority). Copying the entire tag in such a rule leaves the GEM choice intact. Setting DEI explicitly preserves it only if the filter selects the same bit and the TPIDs match. A pass for a subset cannot establish that the remaining traffic passes. The [tagging tests](../../tests/driver/test_priority.c) include a default discard and check that removing a conflicting row restores the previous GEM.

The general diagnostics file includes the sorted list of offered VLANs. The fiber log omits those identifiers. The GPON and Internet pages only suggest VLANs from 1 to 4083 because the switch reserves higher numbers. A single VID with several GEM ports can describe one priority mapper. The count alone cannot explain why the ONU has no path.

When the Internet page reads a line outside a running O5 session, it discards the previous handoff and client diagnosis. Submitting a VLAN suggestion checks the live status again. If registration has ended, the saved VLAN stays unchanged.

Frames that an OLT sends on a separate broadcast GEM port are not received. The driver names that port once in the kernel log. The IPv4 client therefore asks for DHCP answers to its own MAC address, and PPPoE answers always go there. An operator that broadcasts them anyway cannot be used yet.

The [connection tests](../../tests/driver/test_omci_links.h) use invented identifiers. They cover five services plus multicast, random command orders, assignments that arrive late, ambiguous configurations, full tables and random commands in both message formats. In a separate check on the PC, the four sessions recorded by [odi-oss](../RELATED-PROJECTS.md) end with the expected connection in the router images. Without the patch above two of them end with none, and a third lacks two of its five services.

The [fuzz test](../../tests/driver/test_fuzz.py) sends damaged and random PLOAM messages, OMCI frames of both formats and tagging rows to the driver, across resets and new sessions. It takes its corpus from the other protocol tests and uses fixed seeds. A second model of the ONU, written from the standards, decides what each message may do. A message it rejects must change nothing: no state, no key, no table and no laser block or release. The laser control and the registers are models on the PC, so this says nothing about real light.

It found that a tagging row this ONU cannot follow could leave a later row open, although the OLT's table never reaches that row. [tag-rows.patch](../../openwrt/gpon/tag-rows.patch) closes it.

## Provisioning from a plan

The optional [provisioning layer](../../openwrt/gpon/rtl9607c_provision.c) turns what the OLT configures into offers. The board owner describes the hardware once in a [data plan](../../openwrt/gpon/rtl9607c_plan.h):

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

## Reading a provisioned service

On the UF-WIFI rev. A without an independent GEM reader, the driver can append `olt_config=0` (AES disabled) or `olt_config=1` (AES enabled) to the binding. This requires an explicit [Encrypted_Port-ID order, G.984.3 §9.2.3.8](https://www.itu.int/rec/dologin_pub.asp?id=T-REC-G.984.3-201401-I%21%21PDF-E&lang=e&type=items#page=64) for the data GEM in this session. The [RTL9607C driver](https://github.com/jf-xf/BPI-RT2/blob/main/rtk_openwrt/target/linux/realtek_bb/files-5.10/drivers/net/ethernet/realtek/rtl86900/sdk/src/dal/rtl9607c/dal_rtl9607c_gpon.c#L2726-L2739) reads bit 4 of the downstream traffic configuration and [checks the upstream port mapping](https://github.com/jf-xf/BPI-RT2/blob/main/rtk_openwrt/target/linux/realtek_bb/files-5.10/drivers/net/ethernet/realtek/rtl86900/sdk/src/dal/rtl9607c/dal_rtl9607c_gpon.c#L6851-L6868) by stream index.

The WAN can use this order after the live RX attribute, TX GEM, VLAN and queue checks succeed for the same generation. A failed check or release clears the result. A port default, an order for the management GEM or a failed independent reader cannot supply it. The binding retains `encrypted=?` so offline comparisons still require independent evidence of the engine state.

After O6, a directed POPUP or a broadcast POPUP followed by ranging can restore a previously confirmed path from the retained MIB. If `Encrypted_Port-ID` arrives first for that same data GEM, the controller updates the decoder setting and checks the queues and tables again without waiting for another OMCI message. A change of Alloc-ID or service path invalidates that permission to resume.

Withdrawing a different service's Alloc-ID still retires the previous revision before the acknowledgement. The [channel](../../openwrt/gpon/rtl9607c_channel.h) carries the POPUP confirmation forward only if it belonged to that revision, the selected path stayed identical and it was ready both before and after the withdrawal. Losing the selected Alloc-ID clears the confirmation. The [allocation tests](../../tests/driver/test_omci_links.h) also cover duplicate withdrawals and missing or stale confirmation.

The controller checks the data RX attribute at the RX stream index and the TX GEM at the TX stream index. These direct reads run after publication before carrier, on a repeated offer, around OMCI operations and in the periodic watchdog. No CAM command runs against a published data entry. An inconsistent offer retires its generation. Closing it cannot revoke a newer offer. A fault in the watchdog or management checks stops the session. After the scheduler quiesces the streams, removal verifies ownership before clearing either CAM entry. An uncertain result requests quarantine. The separate VLAN readbacks cover the active grant. The direct checks cannot attest to the full CAM contents. Hardware behavior remains unverified.

`uf-gpon binding` reads the administrator-only `/sys/class/net/pon0/onu_binding` attribute. The snapshot uses RTNL, checks the resolved service against the active binding and rechecks liveness before returning. It performs no hardware reads. In automatic mode the management queue must be accepting the same session, SID and management GEM. A detached or inactive service reports `binding=unavailable`. The line contains no subscriber serial, MAC address, SLID, key or OMCI payload.

The [offline checker](../../openwrt/offline.py) takes `--olt openwrt/examples/olt.json --onu openwrt/examples/onu.status` from the repository root. The synthetic ONU record comes from the guest. Epoch, revision and generation are local to the ONU. The operator must match readings from the same service and time. The OMCI field records the wire format of the last committed path change. Reads and cached retries leave it unchanged. Encryption defaults to unknown and requires a separate scheduler observation for the current generation. Capability flags and a configured key ring cannot establish it. Unknown encryption makes the comparison incomplete even if the OLT reports clear traffic. The virtual GEM device supplies an independent clear indication for the recovery trials. No board backend supplies this observation yet.

A provider claiming a known state must implement `read_encryption`. The reader fills an independent sample bound to the epoch, revision, generation, ONU-ID, Alloc-ID, GEM and RX/TX SIDs. The [driver](../../openwrt/gpon/rtl9607c_onu.c) checks the live generation on both sides of that read. It compares the sample after programming, again after the gated CAM and GMAC checks, after publication before carrier, and during revalidation. A missing reader permits only an explicitly unknown state. Sysfs never calls the reader.

The optional [GEM reader](../../openwrt/gpon/rtl9607c_gem.h) uses the exclusive [queue mapping](../../openwrt/gpon/rtl9607c_qmap.h) under RTNL. The owner pins the scheduler, callbacks, routes and status source through release. Its callback must return fresh, complete data engine observations with a CLOCK_BOOTTIME timestamp in nanoseconds taken during each call. It receives no expected service values. The owner supplies a measured upper bound for the whole operation. The check can reject a late return but cannot interrupt a stalled bus transfer.

The reader checks the gated or live queues on both sides of two observations. Between the observations it reads the RX decoder and TX GEM directly, then repeats in reverse order. Those words establish the traffic type and GEM association only. The reader makes no CAM request and writes no register. Both samples must identify the same reservation, agree on clear or active status and finish before the deadline. An unknown indication returns `-ENODATA`. A failure leaves the output untouched. The ONU driver compares the observed state against the offer. The MIPS build checks the reader as a separate object.

The RX2 owner can call `uf_rx2_measure_gem` under RTNL for a fresh measurement while a reservation is published. The result carries the observed engine state and four CLOCK_BOOTTIME timestamps in ns. A failure leaves the caller's buffer unchanged. A known state that disagrees with policy remains visible to the caller for comparison. The operation grants no access. The passive image has no board-specific engine reader. Reading `onu_binding` makes no hardware request.

The optional `--gem FILE` argument to `test_vm.py` exports the three timed readbacks after supply, isolation and supervision failures. The [checker](../../openwrt/gpon/gem_history.py) matches each measurement to the recovered grant and to the interval from route withdrawal to the next IP readiness report. These comparisons use a guest that never suspends. Older captures can still be replayed without this export. See the [service series example](../../openwrt/examples/service-series.json) and [comparison guide](../bench/PREPARE-SERVICE.md) for a separate test of aligned OLT and ONU records.

The [guest](../../tests/vm/fixture.c) injects 15 distinct readback faults in each of four phases and rejects the retired generations. It separately checks an absent reader, an active indication and a change in the simulated engine during service. The [virtual status source](../../tests/vm/tables.h) additionally exercises 24 failed queue reads, eight direct read errors or changes and six invalid timestamps on a live path. The host requires the resulting `gemstatus=v1` line at the corresponding checkpoint before exporting data. Its five-second allowance is specific to emulation. These checks do not exercise a physical encryption engine. The [profile comparison](../../openwrt/omci_profile.py) checks request structure against ten classes and a declared inventory. See the [bench guide](../bench/OFFLINE-CHECKS.md#omci-profile-before-the-bench) for its scope.

LuCI reads `/sys/class/net/pon0/onu_service` for the phase, management state, MIB counter, queue occupancy and data binding. Inconsistent snapshots show no reading. These tests do not establish optical power, authentication, traffic encryption, that a particular operator's service fits the [subscriber side model](#subscriber-side-model) or interoperability with a physical OLT.

## OLT profile visibility

The archived UF-WIFI web applications for 4.0.4 and 4.11.1 both contain four OLT profiles. Both read the `vendorSelection` capability from the device feature data and default it to off when missing. Initialization returns before adding the GPON menu if the flag is off. The web server binaries contain the corresponding feature and profile field names. This establishes a software condition for displaying the menu. These files do not establish the running flag value, an optical hardware restriction or successful interoperation with a particular OLT.

To repeat the check from this repository using the original PC's local archives in the parent directory, run the command below. It checks both archived firmware slots. It reads no live device, runs no vendor executable and never changes settings.

```sh
python3 -B tests/factory/check_init.py --archive-root .. --stock --profiles
```

The native driver has no dependency on this UI or an OLT brand list. Its [subscriber side model](#subscriber-side-model) follows the standard entities and refuses what it cannot carry. Ubiquiti's [third-party OLT guide](https://help.uisp.com/hc/en-us/articles/22591874267671-UISP-Fiber-Supported-Third-Party-OLTs) excludes the UF-WIFI from its tested scope. Its [UF-WIFI guide](https://help.uisp.com/hc/en-us/articles/22591891011351-UISP-Fiber-Configuring-the-UFiber-WiFi-ONU-UF-WIFI) describes controller-side configuration of the Ethernet ports and VLANs. An actual interoperability test needs the site's OLT model, software release and approved service configuration.
