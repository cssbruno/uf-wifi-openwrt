# Related projects

Other GPON projects cover parts of this port. This page records what each one was used for and what it showed is still missing here. Everything below comes from reading code and from tests without fiber. None of it has met a real OLT on the UF-WIFI.

## What was used

| Project | License | Use here |
| --- | --- | --- |
| [odi-oss](https://github.com/AndreZiviani/odi-oss), commit `10074dc7` | GPL-2.0-or-later | Open driver and OMCI daemon for RTL9602C GPON sticks. The AES key exchange is adapted from it. Its handling of registration and OMCI was compared with ours |
| [2PORTONT](https://github.com/cubieb/2PORTONT) | None stated. A header calls it proprietary to Realtek | Vendor driver for the RTL8290. Read for facts only. No code was copied |
| [GPL-for-GP3000](https://github.com/jameywine/GPL-for-GP3000), [BPI-RT2](https://github.com/BPI-SINOVOIP/BPI-RT2) | See each project | Realtek PON MAC code for the RTL9607C. Read for the meaning of GPIO 4 |
| [rtl960x-openwrt-xpon](https://github.com/fluffdotrip/rtl960x-openwrt-xpon) | See the project | OpenWrt port for the Cudy GP1200. Read for the pin levels. It treats revision A of the chip as revision B, so do not run it on this board |

## What changed

- **Key exchange.** The ONU now answers Request_Key and Key_Switching_Time. Without it, an OLT that encrypts downstream data can report a key failure and withhold service. It stays off until a board scheduler enables it. See the [driver notes](../openwrt/gpon/README.md).
- **Repeated messages.** A second copy of an activation message used to end the session before O5. OLTs send three copies, so registration would have failed on a real network. Copies and unknown broadcasts are now ignored.
- **Full reply queue.** The controller waits briefly for room before it ends the session.
- **Port encryption.** The ONU applies and acknowledges Encrypted_Port-ID. It sets the decoder of that port first. A change to the port in use closes the service until it is offered again with the new state.
- **Error reports.** BER_Interval is acknowledged. The ONU then reports its block errors once per interval.
- **Default allocation.** An OLT may also assign the default Alloc-ID, which equals the ONU-ID. That is now acknowledged. It cannot be withdrawn, as the standard requires.
- **Allocation order.** A T-CONT uses the first Alloc-ID the OLT assigned until the OLT sets another over OMCI. The stock software does the same. Before, the service stayed closed without that Set.
- **Kernel checks.** The error counter, the key registers and their write order were added to the [offline comparison](../tests/factory/check_init.py) with the archived factory and public kernels. All of them match.

## Changing a GEM connection

In odi-oss revision `10074dc7`, [a GEM change](https://github.com/AndreZiviani/odi-oss/blob/10074dc7/src/omci/respond/apply_qos.c#L1744-L1754) schedules the upstream calculation for direction 3. The [flow builder](https://github.com/AndreZiviani/odi-oss/blob/10074dc7/src/omci/respond/apply_qos.c#L1124-L1134) reads direction and T-CONT from the configured CTP. This is a source comparison. The tests below exercise the UF-WIFI implementation.

The UF-WIFI stores a downstream-only flag on each CTP. A Set used to validate direction 3 but leave that flag set, so a Get still returned direction 2. The [connection tests](../tests/driver/test_omci_links.h) now exercise that transition, the subsequent IW creation, moves to another CTP and GAL, and rollback of invalid changes. See [several connections](driver/SERVICES.md#several-connections).

## Still missing in registration

Change_Power_Level (16) is ignored. The standard asks for no reply. Only one laser power level has been calibrated, so there is nothing to change it to.

## Still missing in OMCI

The odi-oss notes cover sessions with real providers. Two points matter for the [service handler](../openwrt/gpon/rtl9607c_service.h):

- Two of the four recorded providers use five or six upstream GEM ports, one per service. The [connection model](../openwrt/gpon/rtl9607c_links.h) accepts them all and carries the one with the chosen VLAN. The board owner still has to enable it.
- One OLT gave full service only when the ONU reported realistic attribute values. The inventory here is synthetic until the values of the real unit are read.

## Transmitter start order

2PORTONT matches our receive sequence and shows an order for the transmitter that our [transceiver code](../openwrt/gpon/rtl8290_transceiver.h) leaves to the board:

1. Wait for the chip's controller and its ready bit.
2. Set the transmit detection threshold and the bias resistor code.
3. Release the digital reset and wait 100 ms.
4. Calibrate the offsets, wait for the done bit and store the results.
5. Load the calibration table, select burst control from the burst pin and wait 50 ms.
6. Enable fault shutdown last.

These steps were never run on the UF-WIFI. Do not run them before the [pin survey](bench/LASER-PINS.md) and an optical power meter are in place.
