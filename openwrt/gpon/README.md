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

The [LuCI controller](../luci/ufgpon.uc) accepts up to eight optional VLAN IDs. The [worker](../luci/vlans) reconciles these with up to eight detected tags every five seconds. It always retains the boot-owned VLAN 600. Automatic mode removes inactive learned interfaces when service ends. Manual mode ignores new observations. Neither mode probes the network or assigns an internet service. The status view separates received frames from the list of devices confirmed through sysfs and the Linux VLAN table.

The network profile assigns `gpon_wan` to `pon0.600` with no layer 3 protocol or automatic activation. The boot script creates the 802.1Q device without opening the lower link. It never joins the LAN bridge. The [driver](rtl9607c_onu.c) counts tags in the receive path after checking the data stream, service lifetime and switch framing. Loopback and transmitted packets do not enter the detector. It keeps up to eight distinct VIDs and saturating counters for one binding. Untagged or priority-only frames count separately. Stacked tags, reserved VIDs and excess IDs count as other. Detaching the service hides old observations and each new binding starts empty.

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

**Local loopback on the board** requires the [RX/TX image](../BENCH.md#current-build) with the fiber disconnected. From the PC run `python3 -B openwrt/gpon/native_id.py rx-tx` with the serial terminal closed. Alternatively, use `cat /sys/class/net/pon0/onu_loopback` at the RAM console. Leave the interface down. Neither command needs a configured serial or a changed MAC.

The driver checks the idle state before and after processing three Ethernet frames, including a VLAN frame. It checks each outbound switch tag, substitutes an independent inbound tag, rejects a different stream and compares the recovered frame with the original. A pass reports three TX and three RX frames totaling 3,092 bytes each way. These counts are local to the test. It never queues the frames to a physical device or increments the interface's packet counters. The `optical_tx=0` field counts optical submissions by this test. It does not measure laser output.

**Packet sockets in a guest** exercise the full Linux transmit and receive paths. Follow the [virtual kernel instructions](../README.md#optional-virtual-kernel-test). The [guest fixture](vm/fixture.c) supplies a simulated scheduler, switch register bus and Ethernet peer. The [packet test](vm/traffic.c) checks frame contents, VLAN ID, interface counters, stream isolation and service expiry. The guest and MIPS image use the same controller implementation.

### Controller integration

The [native controller](rtl9607c_controller.c) belongs to the DSA switch. The board and guest both register the controller and its `pon0` interface through `rtl9607c_controller_register`. Registration leaves all queues untouched. The [scheduler interface](rtl9607c_controller.h) requires an exclusive lower device and a complete set of operations before the first synchronized session can start. The UF-WIFI board has no such scheduler attached. There is no userspace interface to supply these events.

The [GTC channel](rtl9607c_channel.h) starts a new activation on an exclusive controller's `begin` event in O2. It takes the serial from the current `pon0` profile. Restoring or changing the serial retires that session. A controller must hold RTNL for the start and serialize the remaining events with service changes. Its monotonic clock bounds the activation timeout across O3 and O4.

On `receive`, the driver checks framing alarms, the CRC filter and the queue head around the six data words. The empty flag determines availability. A previous dequeue can leave the request level high. The controller acknowledges removal with a low level followed by a rising edge. Failure at either stage invalidates the session.

At the transition from O2 to O3, `prepare` stages the [automatic serial template](rtl9607c_ploam.h) with an unassigned ID and zero delay. The controller accepts one of two ways to schedule the reply. The following two modes cannot be active together.

#### Native RX and TX

The [RTL9607C RX/TX driver](rtl9607c_rxtx.c) is built into the RAM kernel. In automatic mode the board driver must use the mapped switch IRQ and supply the verified slot byte order and the four line operations specified in [uf_optics](rtl9607c_controller.h). The owner calls `start` with a new session number only after synchronization in O2. It must keep an independent hardware interlock active. Registration and identity edits never start the transport.

The threaded interrupt handler samples [downstream events](https://jameywine.github.io/realtek-registers/RTL9607C/register/GPON_GTC_DS_INTR_DLT/) and upstream alarms. It checks the receive filters on both sides of a FIFO read, consumes the extra CRC slot and handles up to 32 messages per pass. A phase change ends the pass. The driver stages the six words of the serial response in the [automatic PLOAM slot](https://jameywine.github.io/realtek-registers/RTL9607C/register/GPON_GTC_US_PLOAM_IND/). The MAC owns the burst timing. Request history helps correlate assignments and ranging messages. It cannot authorize a software transmission or prove delivery.

The board driver must hold the output during a phase change and apply the calibrated timing. The controller checks both ONU-ID fields, writes the OLT assignment and checks the readback before requesting a resume. Entry to O5 requires another successful check after resume. A bus fault, signal alarm, lost interlock or timeout invalidates the session and stops forwarding. The [register catalogue](https://jameywine.github.io/realtek-registers/RTL9607C/) documents the fields. The board wiring and timing still need measurements.

#### Switch interrupt on the UF-WIFI

The [board tree](../uf-wifi.dts) names the switch interrupt. The [Linux binding proposal](https://lore.landau.one/lkml/20261213174812.54542-2-adilov@disroot.org/T/) identifies GIC shared input 15 as level high. Linux assigns the IRQ number at runtime. This is the switch interrupt, separate from the optical module GPIO. The [switch IRQ driver](rtl9607c_irq.c) leaves all sources unchanged at probe. In a qualified GTC session the driver enables the GPON source only after the child masks are ready, acknowledges only that source and closes the gate on shutdown. The [register catalogue](https://jameywine.github.io/realtek-registers/RTL9607C/) documents the switch interrupt block.

With fiber unplugged and one LAN connection, run `uf-gpon irq-status` on the RAM console. The `uf-gpon irq-test` command temporarily unmasks only the link-change interrupt for up to 500 ms and verifies that the mask returns to zero. It requires an idle lane, no attached scheduler and no other interrupt owner. An already latched link event can trigger the handler. The test leaves the latch intact, so repeated passes do not count distinct cable connections. They cannot verify GPON event delivery or laser timing.

The host command `./onu-id bancada` checks that the counter advances once, confirms the original mask and idle state, then exercises local Ethernet frames. It runs simulated activation if the profile has a serial. It leaves profile settings unchanged.

#### Explicit grants in the guest

On `grant`, the driver checks the session, ticket, frame counter, allocation, flags, CRC and time window. Each response goes to the controller's `submit` callback. The controller must check the grant and deadline again atomically on acceptance. An uncertain completion blocks further use of that session. The [guest](vm/fixture.c) implements these callbacks in memory. This mode rejects upstream FEC during activation.

#### Service provisioning

In O5, the [service handler](rtl9607c_service.h) decodes Assign_Alloc-ID and Configure_Port-ID and builds an acknowledgement for each accepted copy. The implementation follows [ITU-T G.984.3, clauses 5.5 and 9.2](https://www.itu.int/rec/T-REC-G.984.3-201401-I/en). The scheduler applies the change. The controller stages six 16-bit words in the urgent PLOAM queue and checks the O5 state, both ONU-ID fields, alarms, queue selection and capacity before enqueueing. Both [archived kernels](check_init.py) use the urgent queue for this reply. Only the hardware scheduler can use an upstream transmission opportunity. A queue error invalidates the session. Deactivation clears the assignments. Replacing the management channel or losing the active allocation invalidates the Ethernet mapping.

#### Management GEM and OMCI

In automatic mode the [controller](rtl9607c_controller.c) handles Configure_Port-ID under RTNL. The queue owner reserves one bidirectional management stream and the implicit T-CONT. The OLT supplies the management GEM port. On a changed assignment, the controller retires the old Ethernet service, drains the management rings, checks the [PON_OMCI_CFG selector](https://jameywine.github.io/realtek-registers/RTL9607C/register/PON_OMCI_CFG/) and verifies the existing implicit allocation. The [table code](rtl9607c_tables.c) programs a dedicated OMCI decoder and an upstream GEM mapping. The gate opens only after the assignment acknowledgement has been queued and the mapping has passed readback. An Ethernet service cannot take the management SID in either direction.

The `receive_omcc` entry takes a reassembled 48-byte G.984 baseline frame and its descriptor metadata. It checks the session, revision, management stream, GEM port, [I.363.5 CRC](https://www.itu.int/rec/T-REC-I.363.5-199608-I/en) and ONU-ID. Only the reserved management queue can accept a reply. Invalid requests produce no queue submission. A changed hardware mapping or uncertain submission stops the session. The separate `omci` entry returning a reply to its caller is available only to the explicit scheduler.

The [guest](vm/fixture.c) supplies the ring owner and exercises the management path before and after service changes. The physical UF-WIFI still needs the DMA descriptor consumer and queue producer for this path. The kernel does not expose an OMCI injector to userspace.

The [service handler](rtl9607c_service.h) supports T-CONT Alloc-ID Set (class 262) and bidirectional GEM network CTP Create and Delete (class 268). Both GPON unassigned values (`0x00ff` and `0xffff`) release the T-CONT. The [channel](rtl9607c_channel.h) retains the last reply separately for each priority. A duplicate request returns the original result without reapplying a mapping. A conflicting request with the same transaction ID is rejected. Replacing the management port or leaving O5 clears both records. A service change closes the old Ethernet mapping before returning the reply.

#### Common baseline profile

The [MIB handler](rtl9607c_mib.h) implements a subset of [ITU-T G.988](https://www.itu.int/rec/T-REC-G.988-202211-I/en), clauses 9.1, 9.2, 11.2, A.3 and I.1. It has no vendor selection table. The controller supplies the local T-CONT instance. The OLT supplies service assignments, the GEM instance and port. The T-CONT allocation and GEM creation may arrive in either order. Both are required for data.

| Managed entity | Reported attributes |
| --- | --- |
| ONU data (2) | MIB data sync, including Set and wrap from 255 to 1 |
| ONU-G (256) | Vendor prefix and serial of this activation |
| ONU2-G (257) | UF-WIFI rev. A equipment ID and baseline message set |
| T-CONT (262) | Allocation, deprecated value and null policy |
| GEM port network CTP (268) | Current port, T-CONT, direction, management and descriptor pointers |

Get encodes only requested supported attributes and reports unknown attributes separately. Upload freezes the implemented entities. Upload Next accepts zero-based sequence numbers and expires after one minute of inactivity. Reset retires the data mapping and clears sync while retaining the PLOAM allocations and management channel. The second priority's last request remains cached so a late retry cannot recreate a retired mapping.

The [protocol tests](test_channel.c) use independent CRC vectors and different transaction orders. The [guest](vm/fixture.c) tests reset-first and audit-first sequences. These are synthetic controllers. The subset lacks the full mandatory MIB, extended messages, operator-specific service models and verification on physical OLTs, including Huawei, ZTE and FiberHome.

The [switch codec](rtl9607c_data.h) uses the eight-byte ApolloPro tag for port 5. The [network driver](rtl9607c_onu.c) sends tagged Ethernet frames through the lower device using `dev_queue_xmit`. Its RX handler removes the tag from matching frames, drops frames from other PON streams and passes copper traffic back to the lower device. Each direction has a seven-bit stream index, separate from the GEM port ID.

Linux 6.18 rejects an unrecognized upper device on a DSA conduit in `dsa_conduit_prechangeupper_sanity_check()`. The ONU holds a tracked reference to the GMAC while it owns the RX handler. This leaves the LAN topology intact. The UF-WIFI build checks CPU port 9, the switch parent, the ApolloPro tagger and a conduit MTU of at least 1508. A drop below that MTU withdraws the service. The virtual switch exercises the reference and packet paths with a private Ethernet peer. The board still needs an owner for port 5 isolation, VLAN membership and the optical queues. The pinned DSA driver reserves VIDs 4084 through 4094 for internal bridge use. Creating such a VLAN in Linux does not demonstrate forwarding through the board.

The boot script and the LuCI worker create VLAN devices with `loose_binding on` so a parent link transition leaves their administrative state alone. The driver rejects an explicit VLAN open until a live data mapping exists. A separately managed service that explicitly opens a VLAN must close it when finished. The worker leaves busy devices alone.

Opening `pon0` requires the GPON lane, completed reset, clear clock and burst overrides, controller state 5 and a live service for the configured serial. The [assignment check](rtl9607c_gpon.h) compares the service's ONU-ID with the downstream and upstream hardware fields. It reads the upstream ID twice around the downstream reading and checks reset again at the end. It never publishes the IDs.

The scheduler offers RX and TX stream indices for a specific epoch, provisioning revision and generation. The native controller derives the rest of the service from the active session and calls `refresh(pon)` under RTNL. An interrupt invalidates only its own generation. A delayed expiration cannot remove a replacement service. The driver looks up the latest mapping through `resolve` and opens the interface automatically. Repeated events for the same mapping leave it running. A replacement must have a higher generation. The driver closes the old interface and removes its RX handler before validating the replacement again.

[Table programming](rtl9607c_tables.c) begins only after the controller reserves exclusive, inactive slots and drains the queues. The driver programs the additional allocation and downstream GEM lookup tables, writes the stream attributes and upstream GEM mapping, then verifies the entries and both ONU-ID fields before publication. The implicit allocation belongs to management and is checked in place. Removal drains the queues and clears only matching entries. Uncertain state requires quarantine by the controller. The register addresses and layouts are checked against both local firmware archives by [check_init.py](check_init.py).

The controller must invalidate the current generation immediately on loss, then call `refresh` under RTNL before reusing or releasing the lower device. The nonblocking `live` callback and the channel's activation and fault flags gate each packet even while the event is waiting for RTNL. A failed lookup or assignment check closes the active interface. Lower-device loss also closes it. Recovery requires a fresh approved service with a new generation. The driver clears its callback outputs during device removal.

The [physical switch binding](rtl9607c_gpon.c) registers the native controller and maps the parent IRQ. Only the guest supplies the line operations and resource ownership needed to start the GTC session. The UF-WIFI still needs a calibrated transceiver driver, lane lock verification, MAC initialization, assignment of DMA resources and transport of OMCI over the management GEM. No command in this image can force a link or an optical burst. See [remaining bench work](#remaining-bench-work).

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

The [bench readings](../BENCH.md) showed `RST_DONE=0` and `SOFT_RST=0`. No software reset was requested and completion was unconfirmed. The reader stopped before accessing downstream optical fields. The cause remains unknown.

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

### Why a zero TX reading is inconclusive

The [optical module checker](check_europa.py) links the stock `_rtl8290_is_tx_disabled` helper to the same 276-byte function body in both 4.11.1 modules. It verifies the paired MIPS relocations, helper call and branches in the RTL8290 power getter. One branch stores zero in both output slots and returns success after a software disable decision. Another path calls a register setter. The DDMI transmit-power routine also calls a setter. Running these routines as passive measurements could change the hardware.

The checker reads existing files on the PC. It never loads the modules or contacts the optical chip. These findings apply to the identified RTL8290 routines. They do not identify the fitted chip revision or establish the state of the emitter on this board. The RAM image leaves I²C disabled.

## Testing the reset writer

The [writer](reset_writer.c) implements the 125 MHz override release and the MAC reset with Linux regmap calls. The [build](../build.sh) compiles the source against the pinned MIPS kernel headers as a separate object. It rejects a kernel containing `uf_init_mac`, `uf_clock_handoff` or `uf_reset_mac`. The running driver remains read-only. There is no device binding, register editor, boot hook or ubus reset method.

The [RAM test](test_reset.c) compiles the **same writer** with a [memory-backed regmap](test_regmap.h). It starts at the observed `RST_DONE=0`, `SOFT_RST=0` combination. Only the test supplies the board-specific lane preparation, wait and finish callbacks. It simulates an off lane followed by GPON selection, a positive observation on the second poll, a separately confirmed lane lock, clock override release and MAC reset completion. The controller verifies mode before entering the poll, during the poll, before reset and after downstream decoding. It returns a sample only after the final interlock check succeeds.

There is no physical implementation of the lane callbacks. The test never writes the shared switch reset, analog configuration, transmitter pins or I²C bus. The live startup check never reads the analog poll register. The simulated lane flag is a control-flow input and cannot establish clock lock.

### Run the tests

1. Run `bash scripts/test.sh` on the host to exercise the sequence and failure cases without a board.
2. Build the image and run the [MIPS suite](../README.md#optional-mips-emulation). It runs the packaged `uf-gpon test-reset` command with both synthetic driver files absent, then checks the status service separately.
3. On the verified RAM console with fiber disconnected, use `uf-gpon test-reset`. Expect a zero exit status and both `UF INIT SIM ONLY` and `UF SIM ONLY`. In the simulation output, `lane=2` counts polls on lane 0. A failure terminates the test. No extra arguments are accepted.
4. For a separate hardware observation, keep Wi-Fi disabled and run `python3 -B openwrt/gpon/replay_reset.py` from the configured host. It verifies the [test hash](reset.sha256) and compares reset bits and switch masks before and after the memory test. A change triggers an error. An unchanged reading cannot prove physical transmitter inhibition.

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

Before lane preparation the controller records a paired transmitter baseline and rejects either value of a selected burst override. Every subsequent guard check compares the same 22 bits against that baseline. The controller checks the entire 125 MHz control word twice before and after the handoff. It repeats the comparison at every subsequent guard check, including the interval between reset assertion and release and the final downstream read. A changed field stops the transaction and withholds the result. Independent evidence of transmitter inhibition and clock lock is still mandatory.

The two masked MAC reset updates remain separate from the clock transaction. [Transaction state](reset_writer.h) tracks clock and MAC changes independently if the bus loses an acknowledgement. The writer never retries or performs an unconditional cleanup write. A failure after assertion could leave a physical MAC in reset. A real binding needs exclusive switch ownership, continuously verified interlocks, a validated timing policy and a recovery procedure for that case.

The [state machine](reset_flow.h) checks the input reference throughout the transaction. After a positive lane poll it requires a separate lock observation before the finish callback and at every subsequent check through result delivery. The test supplies no lock at startup. Losing lock after a successful poll stops the transaction even when the reference remains valid. Only the RAM test supplies synthetic evidence.

The controller stops at SerDes poll 1,000 even on a first positive reading. The separate MAC loop accepts completion on its last allowed sample. The tests cover 39 missing-condition cases, 35 out-of-order cases, reference or transmitter interlock loss, lane lock loss and deadline expiry, including immediately before accepting completion. The suite injects changes to all 32 clock bits and 22 transmitter bits throughout the simulated transaction. It checks that no later update runs after a detected change or a lost acknowledgement. Synthetic ticks do not define a hardware delay.

### Remaining bench work

The six earlier [digital samples](../BENCH.md#clock-and-transmitter-readings) and the three samples on the [native ONU build](../BENCH.md#native-onu-identity) show lane 0 off, with both MAC reset flags clear. The two GPIO routes were clear even though both bank data bits were high. Both the 125 MHz override and burst override were selected. The monitor has no validated GPON PLL lock indication. Keep the subscriber fiber on the provider modem. Before connecting the initialization code to hardware, establish the following on a suitable bench.

1. Verify the revision-specific transmitter power and disable circuit. Independently confirm transmitter inhibition throughout startup. An unplugged fiber and reserved GPIOs cannot establish this.
2. Validate the reference clock, lane preparation, timing and shared switch dependencies. Establish how to recover safely from an interrupted reset. The mode selector alone cannot confirm any of these.
3. With independent checks in place, verify the selected mode, observed reset transition and subsequent stable downstream readings. Compare copper links and errors with the pre-test baseline.

Optical synchronization, registration, OMCI provisioning and GEM forwarding require separate validation on an isolated optical bench with a test OLT. The RAM test does not implement those services.

## References

The [RTL9607C register list](https://github.com/jameywine/realtek-registers/blob/main/reglist-rtl9607c.csv) and [field definitions](https://github.com/jameywine/realtek-registers/blob/main/regfieldlist-rtl9607c.csv) document the switch-relative layout. The [GPON version](https://jameywine.github.io/realtek-registers/RTL9607C/register/GPON_VERSION/), [loss-of-signal fields](https://jameywine.github.io/realtek-registers/RTL9607C/register/GPON_GTC_DS_LOS_CFG_STS/) and [superframe counter](https://jameywine.github.io/realtek-registers/RTL9607C/register/GPON_GTC_DS_SUPERFRAME_CNT/) describe the fields queried by the monitor. The [reference implementation for another RTL9607C board](https://github.com/BPI-SINOVOIP/BPI-RT2/blob/main/rtk_openwrt/target/linux/realtek_bb/files-5.10/drivers/net/ethernet/realtek/rtl86900/sdk/src/dal/rtl9607c/dal_rtl9607c_gpon.c#L534-L571) separates reset requests from completion checks. Board wiring is specific to each device.
