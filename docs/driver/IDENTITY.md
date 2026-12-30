# Identity and registration

How the ONU serial, the MAC, the OLT mode and the WAN VLANs reach the driver.

## Native ONU identity

The [ONU driver](../../openwrt/gpon/rtl9607c_onu.c) is built into every image. It uses Linux networking and the RTL9607C switch register map. It needs no Ubiquiti firmware, stock kernel modules or vendor utilities. Only the [fiber image](LASER.md#fiber-image) also has the code that starts the laser chip.

On the installed router, set the serial, the MAC and the GPON password on **Network → GPON** and **Internet**. They stay in flash. The console has the same for a test, until the next restart. Turn off terminal logging and local echo first, and keep the laser off. Enter only the identifiers that belong to this unit.

```sh
uf-gpon identity set
uf-gpon identity status
uf-gpon identity test
```

1. Enter the ONU serial as four ASCII letters or digits followed by eight hexadecimal digits. The vendor prefix is case-sensitive.
2. Enter the `pon0` Ethernet MAC as six colon-separated hex pairs. Use an unused, nonzero unicast address. The console checks for addresses reserved by local profiles. The driver checks existing Ethernet interfaces.
3. Expect `serial=configured mac=configured` in the status. The test uses that serial to simulate assignment, ranging, signal loss and recovery. **No request goes to an OLT.**

Use `uf-gpon identity set serial` or `uf-gpon identity set mac` to change just one field. Use `uf-gpon identity restore` to remove the serial and return to this boot's random MAC. A restart loads the saved profile again. The factory identity, inventory tag, local bridge, Ethernet WAN and Wi-Fi profiles stay unchanged.

The editor submits both fields in one write to the administrator-only `/sys/class/net/pon0/onu_identity` and checks the result against driver readback and the Linux MAC. Status omits both values. Linux still exposes the interface address through normal networking tools. If a write or readback fails, keep the fiber disconnected and check `uf-gpon identity status` and `uf-gpon init-check` before retrying.

The driver requires the expected chip and MAC revisions, a down interface, stable lane 0 mode `0x1f` and both reset bits clear for edits. `pon0` stays outside the bridge. The monitor checks the physical controller on demand. Identity edits and local loopback make no register writes. The flag `driver_tx=disabled` describes the software only. The physical transmitter state is unverified.

### Records in flash

The [profile reader](../../openwrt/gpon/onu_storage.h) checks two 64-byte headers in separate 64 KiB sectors at NOR offsets `0x1fa0000` and `0x1fb0000`. An earlier version of this project wrote a serial, a MAC and a mode there. The driver still reads them at the start, but nothing writes them any more. What the panel saves is kept in [another place](../develop/IMAGES.md#router-behind-another-modem) and counts first.

A record contains a version marker, big-endian generation, mode, length, identity edit and CRC32. Linux reads the newest valid generation without combining records. A torn record causes a fallback or an invalid state. The driver reports only state and generation in `pon0/onu_storage`.

### OLT mode

`pon0/onu_profile` holds the mode. `auto` is the default and accepts a qualified controller session. `bench` rejects new sessions while retaining local tests. A mode change requires an idle interface and lane, invalidates the old session and leaves both identifiers intact. The identity restore action does not change the mode. The mode is independent of the driver's internal choice of explicit or hardware-scheduled grants.

### GPON WAN VLAN and passive detection

The [LuCI controller](../../openwrt/luci/ufgpon.uc) accepts up to eight optional VLAN IDs in 1–4083. LuCI, the worker and the host parser reject incomplete samples, repeated tags, counters outside the unsigned 32-bit range and IDs reserved by DSA. The [worker](../../openwrt/luci/vlans) checks up to 17 detected VIDs every five seconds. Of the 17 device slots, the boot-owned VLAN 600 and saved entries take precedence. Automatic mode fills the remaining slots in observation order. The GPON page can show a detected VID even when no device slot remains. Automatic mode removes inactive learned interfaces when service ends. Manual mode ignores new observations. Neither mode probes the network or assigns an internet service. The status view separates received frames from the list of devices confirmed through sysfs and the Linux VLAN table.

Fixed addresses, forwarded ports, paused devices and name servers of the [fiber image for bank 1](../features/INTERNET.md#laser) live above this driver, in nftables and dnsmasq. They change no grant, VLAN or queue. Frames of a forwarded port meet the same checks of generation and VLAN as all others.

The worker records the interface index of each device it creates in RAM. On removal it compares the index, the parent, the VLAN table entry and the interface flags. An interface that has been replaced under the old name with a different index is left alone. Index checks and the final `ip link del` command are separate operations. Avoid concurrent edits to managed interfaces.

Under RTNL the driver records IPv4 left on each direct 802.1Q upper of a retiring grant, including a closed interface and VID 0 for native service. A later grant cannot reopen a marked upper. The last address deletion or registration of an empty replacement clears the corresponding mark. Residual IPv4 on the parent blocks a new native grant before queue reservation. Tagged service can continue on clean VLANs. The driver does not delete addresses or keep a copy of their values. An administrative down/up within the same grant leaves static configuration usable. See `stale` in the [WAN reading](../bench/OFFLINE-CHECKS.md#wan-on-vlan-600). The WAN diagnostic reports only VID 600. The residual address check covers IPv4.

The network profile assigns `gpon_wan` to `pon0.600` with no layer 3 protocol or automatic activation. The boot script creates the 802.1Q device without opening the lower link. It never joins the LAN bridge. The [driver](../../openwrt/gpon/rtl9607c_onu.c) counts tags in the receive path after checking the data stream, service lifetime, switch framing and VLAN grant. Loopback and transmitted packets do not enter the detector. It keeps a saturating counter for every distinct VID in one binding, up to the full grant of 17. The panel marks a counter at its upper limit with `>=`. Allowed untagged or priority-only frames count separately. The panel also shows any frames grouped under `other` by an older driver. Rejected frames never reach the detector. Detaching the service hides old observations and each new binding starts empty.

### Registration request handling

The [channel](../../openwrt/gpon/rtl9607c_channel.h) handles directed Request_Password messages after a validated O5 transition and a completed FIFO dequeue. The owner supplies a session-bound credential and an atomic scheduler for a batch of three replies, as specified in [ITU-T G.984.3, section 9.2 and appendix VI](https://www.itu.int/rec/T-REC-G.984.3-201401-I/en). The handler rechecks the session, ONU-ID, controller and output qualifiers after loading. It clears the transient buffers and does not replay uncertain submissions. This request is separate from reaching O5, OLT authorization and provisioning the data service.

Only the isolated [virtual owner](../../tests/vm/fixture.c) provides these callbacks with a synthetic value. The UF-WIFI has no physical scheduler or provisioned credential source. The local profile never stores or derives a PLOAM password. LuCI can stage a ten-byte test value in a separate 0600 file under /tmp. No physical scheduler reads the file. There is no live registration or OLT acceptance result.

### Check the controller and test the serial

Run `uf-gpon activation-check` to inspect the **physical controller** on the bench with fiber disconnected. The driver checks the chip, reset and lane before reading clock and burst controls. A changing sample fails the check. The command hides the identifiers.

| Output | Meaning |
| --- | --- |
| `lane=off` or `reset=unconfirmed` | The lane is off or the GPON MAC has not completed reset. The driver skips downstream state. |
| `digital_controls=unavailable` | Reset is active or another lane mode is selected. The driver skips the additional reads. |
| `clock_stop=1`, `override125=1` or `burst_override=1` | A clock stop or override is selected. These values do not measure clock lock or optical output. |
| `controller_state_code` | A single controller field sampled only with GPON selected, reset complete and the clock stop bit clear. Even a value of 5 cannot prove registration. |

Expect exit code **2** after a valid reading, because this command cannot confirm a registration. A failed or inconsistent read returns 1. This command never runs a simulation or changes the controller.

Run `uf-gpon identity test` to exercise the **protocol without hardware**. The [activation code](../../openwrt/gpon/onu_activation.c) consumes complete synthetic PLOAM messages and bandwidth grants with CRC-8. It checks the serial, ONU-ID, grant timing and main-path ranging delay. The [serial codec](../../openwrt/gpon/onu_identity.h) keeps the Ethernet MAC separate from the eight serial bytes. Each run has its own state and leaves the driver profile and hardware untouched.

The implementation covers a subset of [ITU-T G.984.3, clauses 8.1.3.6, 9 and 10](https://www.itu.int/rec/dologin_pub.asp?id=T-REC-G.984.3-201401-I%21%21PDF-E&lang=e&type=items). It models a 1.24416 Gbit/s upstream with a single 13-byte allocation, simulated elapsed time and a caller-supplied delay. It rejects grants requiring FEC or bandwidth reports. The [host tests](../../tests/driver/test_activation.c) also cover deactivation, emergency stop, re-enable and both timeout paths.

### Read the GTC channel

For one snapshot, run `cat /sys/class/net/pon0/onu_channel`. Expect `channel=unavailable` with the lane off, clock stopped or reset incomplete. An unstable snapshot returns a read error. The driver reads current status without removing messages or exposing the serial and ONU-ID.

| Field | Interpretation |
| --- | --- |
| `los`, `lof`, `lom` | Current loss alarms |
| `fec`, `us_fec` | Downstream and upstream FEC status |
| `normal_empty`, `urgent_empty` | Instantaneous upstream PLOAM queue flags. An empty queue cannot confirm delivery. |
| `suppression` | A value of 1 means the automatic optical suppression disable bit is clear. The physical transmitter state remains unknown. |
| `rx_crc`, `tx_checks` | Downstream CRC filter and sampled digital checks. Neither confirms a grant, physical output or registration. |

## Stock firmware identity editor

The standalone [onu-id](../../openwrt/gpon/onu-id) script runs only in an authenticated administrative shell on **stock UF-WIFI v4.0.4.1137-c37.190905.1243**. It is not in the OpenWrt images. Keep the fiber disconnected. Use the values assigned to this unit by the technician responsible for the OLT.

Place the script in a private RAM directory on the stock unit and use a private console with logging off. From that directory, run `sh onu-id status`, then `sh onu-id set` to edit both fields. Values are entered at hidden prompts. Use `sh onu-id set serial` or `sh onu-id set mac` for one field.

* The first prompt sets the GPON driver's ONU serial. Enter the four vendor characters followed by eight hexadecimal digits representing the four vendor-specific bytes in [ITU-T G.984.3](https://www.itu.int/rec/T-REC-G.984.3/en).
* The second prompt sets the Linux `pon0` interface MAC. Enter six colon-separated hexadecimal pairs. The address must be unicast and unused on the unit. LAN, Wi-Fi and the inventory tag are independent.

The editor requires O1, RX reported as `-inf` and `pon0` down. It never initiates activation. It checks readback after each change and attempts rollback on failure. `sh onu-id status` reports `verified` for a matching override, `no override` for an unmanaged field, `unavailable` for an unreadable field or `changed externally` for drift. It keeps originals in an owner-only record in `/var/run` for this boot. Run `sh onu-id restore` to restore all edited fields. If rollback cannot be confirmed, leave the fiber disconnected and reboot.

The editor makes no flash changes. The stock software may reset volatile values. Offline tests used simulated Realtek responses. A local readback cannot confirm the serial sent on the fiber, acceptance by the OLT or forwarding through `pon0`.
