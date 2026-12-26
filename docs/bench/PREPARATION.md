# UF-WIFI · Preparation of the GPON tests

[29 acceptance criteria](../planning/BACKLOG.md) · [Local files guide](BENCH-GUIDE.md)

This sheet separates what the software compares from what the bench needs to measure. The tables describe the current model in the repository. **In this revision, keep the fiber disconnected.** The virtual values do not define the board's pinout, polarity, power or deadlines. For a value without evidence, record “unknown”. Do not use zero to stand in for a missing measurement.

## GPON-01 to 07 · Reference, console and LAN

| Item | What to record in each attempt | How to recognize a mismatch |
| --- | --- | --- |
| 01 | `sb` and `fuser` tools, identification of the adapter without a serial number, read and write permissions, result of the busy query | Without permission, the busy query does not confirm availability. The terminal requires the CP2102 to match the selector given and the destination to remain the same after the query. Distinguish busy port, missing tool and inconclusive result. The [local test](../../tests/tools/test_native_id.py) replaces the port and the queries with simulations. |
| 02 | [Separate lines for U-Boot and Linux](BENCH-GUIDE.md#console-with-character-filter), rate, format, flow control, recognized prompt, presence of `[RX error]` and time of the first failure | The reference configuration of the [terminal](../../scripts/console.py) is 115200 8N1. A receive error invalidates the affected section. Preserve only the description of the phase. |
| 03 | CRC32, SHA-256 and size of the file, manifest, kernel notes and transfer result | Compare them with [SHA256SUMS](../../openwrt/SHA256SUMS) and the [current build](RESULTS.md#current-build). A test between processes does not confirm the boot. |
| 04 | Model and revision, kernel, DTB, reserved GPIOs, I²C disabled, radio, absence of MTD, state of the bridge and of port 5 | The [DTB verification](../../openwrt/verify.py) checks the file. Use `--tree` with a [local copy](BENCH-GUIDE.md#local-device-tree-comparison) and record mismatches, node count and additions to `/chosen`. The board's tree at the observed boot still needs to be compared. |
| 05 | Three read lines and four independent panel fields | The [sample example](../../openwrt/examples/samples.json) separates the kernel, the boot, the profile, the mode, the reset and the selectors. A missing panel leaves the comparison pending. |
| 06 | One row per connector, learned port, speed and duplex, counters on both sides, GMAC result before and after, responses, throughput and recovery | Keep the same equipment, cable, protocol, size and duration. Check the four per-direction references with `--lan-matrix`. The [LAN example](../../openwrt/examples/lan.json) uses fictitious mapping and targets. The three local pings do not measure throughput. |
| 07 | Version, mode, integrity, VLANs, panel, port and responses before, in RAM and after the return | The [return example](../../openwrt/examples/return.json) requires a declared automatic return, without a new load. Preserve the initial state and stop if there is a difference. |

## GPON-08 to 12 · Transceiver and profile

| Signal or component | Source of the information | What still needs to be proven on this unit |
| --- | --- | --- |
| Europa and RTL8290 | [Profile recognized by the driver](../../openwrt/gpon/rtl8290_profile.h) | Mounted marking and revision, part document and translation of each block for that revision |
| TXDIS 2 and TXPWR 4 | [Parameters of the archived script](../../tests/factory/check_init.py). The factory kernel writes 0 to TXDIS to allow transmission and 1 to inhibit it. It only writes 0 to TXPWR. In a bench reading on 2026-12-23 GPIO 2 reached the TX_DIS input of the RTL8290 without inversion: high blocks, low allows, and the released pin rests high | TXDIS: that it stops light, and its level during a real boot. TXPWR: wiring, polarity, level at reset and status feedback. For both: independence between TX inhibition and power, and condition on failure |
| RTL8290 enable, GPIO 30 | The factory kernel drives it high at boot. In a bench reading on 2026-12-23 the chip answered on I²C0 at `0x55` with ID `0x8290`, version 0, only while GPIO 30 was high | What the pin switches: supply, reset or chip enable. Before a profile is loaded the chip reported TX_DIS as blocked and its laser driver enables as off. Whether light leaves the port still needs an optical meter |
| Interrupt 8 | Same script. There is a possible conflict with the I²C1 route | Actual line, multiplexing, polarity, source and acknowledgment of the event |
| I²C0 and client 0x55 | Assumption required by the MIPS reader. Both masters are disabled in this image's tree | Schematic of the revision, actual route and address, exclusivity and non-destructive access to the indicators |

### GPON-08 · Check the revision map

Make the comparison on the PC with the [blank template](../../openwrt/gpon/transceiver-map.json). The [map checker](../../openwrt/gpon/wiring.py) reads the local copy of the image and of the DTB. It does not open the board or configure pins. With the blank template, the expected exit code is 1.

```sh
python3 -B openwrt/gpon/wiring.py openwrt/gpon/transceiver-map.json
```

If the local build tree is available, add `--pinctrl` with the path to `drivers/pinctrl/realtek/pinctrl-rtl9607c.c`. The tool checks the version by SHA-256, six pin lists and the presence of the groups in the driver. Without this option, it shows the software references and indicates `pinctrl_checked=false`.

In a private copy of the template, keep the schematic in `documented` and the independent survey in `measured` separate. The v1 map belongs to the recorded image and has no field for GPIO 30. The checker lists it under `outside_map`. Record it separately until a new reference image reserves the pin. Use distinct references for the two records and local labels without subscriber data. Leave `null` where evidence is missing. Do not copy the software pins to fill in the survey.

- Record the board revision, the part marking and revision. For each signal, identify the source and destination electrical points, the pin, the exclusivity and the level at reset. The accepted levels are `high`, `low` and, only at reset, `high_impedance`.
- For the commands, the interrupt and the two feedbacks, record the active level. For the feedbacks, also record the independence of the read. Using the same point as the command for confirmation produces a conflict.
- For I²C, record the port, the seven-bit address in decimal, the frequencies in Hz and the confirmation of reads without side effects. The tool compares the data with the [optional reader](../../openwrt/gpon/rtl8290_status.h) and verifies the exact clock division. The I²C0 group list is not enough to assign SCL and SDA individually.
- The result distinguishes absences, conflicts of each source with the software and mismatches between the sources. Code 2 indicates an invalid file or incompatible version. Code 0 indicates only consistency between the data supplied and the references verified. The image remains passive.

### GPON-10 · Transceiver status client

The [optional adapter](../../openwrt/gpon/rtl8290_status.c) receives the channel from the device tree. Linux adapter numbering can vary. The reservation requires the channel to belong to the switch's own master and address `0x55` to be free. The code does not scan the bus. Both masters remain off in the RAM image.

- **Before enabling the master in a future version** — Compare pins, power, electrical levels, address and effects of each read with the schematic and the transceiver revision. The bus driver selected in the project enables the clock and changes a timing field during initialization. The master needs to complete initialization before the reservation.
- **Route and frequency** — The code verifies master `0xb4`, SCL0, SDA0, group `i2c0` and the absence of another active master. Check the reference frequency and the channel frequency by measurement. The test rejects fractional division and values that do not fit in the divider's ten bits. The frequencies in the virtual test are fictitious.
- **Lifecycle** — Reserve the client before associating it with the controller. After shutdown, confirm the withdrawal of the controller and only then undo the binding, release the client and finalize the adapter. Withdrawing the client does not confirm the power cut.
- **Local test** — The [route test](../../tests/driver/test_status_route.c) checks properties and clock. The [virtual bus](../../tests/vm/guest_status_bus.h) checks conflicts and retention of references. Physical validation still requires signals from the independent instrument.

### Transceiver failure matrix

Use `python3 -B openwrt/offline.py --protection openwrt/examples/protection.json --json` to check the [fictitious example](../../openwrt/examples/protection.json) of 73 events. Compare the documented limits with `settle_us`, `startup_timeout_ms` and `shutdown_timeout_us`. The numbers in the example are fictitious. The [guide](BENCH-GUIDE.md#tx-block-and-power-records) describes the seven attempts and the calculation with the uncertainty of each instant.

| Status | Verification of the model | Pending physical evidence |
| --- | --- | --- |
| Startup | `inhibited` confirms the block before and after checking the absence of power. The minimum wait starts when `powered` confirms power after the `power` request | Output state from the first instant, power feedback and time until settling |
| Incompatible revision or profile | `validate` must reject before `stage`. The file name does not select a physical revision | Match of the revision and limits supplied for the part |
| Partial read or bus unavailable | The controller requires a registered client and the bus available before requesting power. Each application must confirm 256, 256, 125 and 3 logical bytes, respectively. The status read visits 0x83, 0x01, 0x01 and 0x83. The code compares lengths and bytes of A0, A2, A4 and power in forward and reverse order. A failure in preparation calls `abort_stage` | Order and non-destructive semantics of each read. Record only block, result and phase |
| Reset | `prepare_lane` keeps the block. `qualify` requires independent confirmation. The second profile comparison happens without new preparation | Block throughout the transition, reference and synchronization measured, profile integrity after reset |
| Deadline expired or confirmation lost | Supervision stops the session even without a new hardware interrupt | Revision deadlines, instant of the loss, circuit reaction, state of the LAN and of the lane |
| Loss of service with active DMA | The controller closes frame admission, prevents the interrupt from being rearmed and requests the cut before waiting for NAPI. The memory stays reserved until the engine stop is confirmed | Correlate the instant of the loss with the inhibition, the power response, the last DMA access and LAN continuity |
| Shutdown failure | `halt` needs to work without the bus. The controller requires two cut confirmations and an inhibition read between them. If the time exceeds the maximum, the next startup is blocked | Independent state of the output and of the power. Do not restart the test in an unknown condition |

The [GPIO control](../../openwrt/gpon/rtl9607c_supply_gpio.h) receives two commands and two separate feedbacks. The [virtual integration](../../tests/vm/guest_gpio.h) uses fictitious signals. The board revision still needs to prove the availability, independence, direction and polarity of each line. A commanded output does not serve as physical feedback. If the revision does not offer these inputs, another source of independent confirmation is missing.

The [board interface](../../openwrt/gpon/rtl9607c_controller.h) still requires physical integration. The three optional GPIO deadlines can be checked in a copy of the example with the [return procedure](BENCH-GUIDE.md#power-feedback-deadlines). The [measurements](../../openwrt/measurements.py) test uses RX and TX power, reference, uncertainty, attenuation and LOS at three moments. The limits in the example are fictitious. The method must discriminate TX bursts and record the reference and calibration of the instruments.

### GPON-11 · Check the calibration map without a board

The [optional adapter](../../openwrt/gpon/rtl8290_calibration.h) is meant for volatile areas that preserve the bytes. The [guest configuration](../../tests/vm/calibration_map.h) uses four RAM areas and eight fictitious segments. The numbers of these areas do not indicate I²C addresses. The code requires independent confirmation of the revision, the power and the TX block. A revision that requires unit conversion, calculation of new values or persistent writes falls outside this model.

```sh
(cd openwrt/gpon && python3 -B -m unittest test_monitor.TestImage.test_calibration)
```

The test covers the profile's 640 bytes and the transition between pages. During the last simulated startup, the `calmap=v1` summary should show 52 writes, 312 reads and 730 verifications. The reads include the initial check and two new checks, before and after the lane preparation. The summary stays on the virtual machine's console and does not include calibration values. Removing the profile must clear the temporary copies. The board revision, the origin of the limits and the measured power are still pending.

The [integrated control](../../openwrt/gpon/rtl8290_transceiver.h) binds power to a single calibration transaction per startup. Before requesting power, it compares the four blocks with an independent reference approved for the unit and revision. Two identical copies of the factory file prove only integrity. The [test](../../tests/driver/test_transceiver.c) changes one byte at a time, simulates a simultaneous change in the source and the destination and loses the discard confirmation. In that last situation the control still requests the power cut and blocks a new startup. The passive image is left without this module.

### GPON-12 · Check the RX offset with TX inhibited

The [local calculation](../../openwrt/gpon/rx_calibration.py) works with pairs of readings already recorded. It can be used without an OLT or transmission data. The [fictitious example](../../openwrt/examples/rx-calibration.json) demonstrates the format.

```sh
python3 -B openwrt/gpon/rx_calibration.py openwrt/examples/rx-calibration.json
```

Provide the comparison point, the certificate validity, the meter limits and the documented tolerance. Use decimal text in dBm for power and in dB for uncertainty and tolerance. The times in nanoseconds must be aligned to the same monotonic clock. Include the uncertainty of that alignment in `uncertainty_ns` and that of the comparison in `uncertainty_db`. Each window must contain the ONU reading even with the uncertainty. Power, TX inhibition and signal presence need to be confirmed in each pair.

Use 4 to 64 pairs with at least two distinguishable levels in each phase. In `adjustment`, the program calculates the difference between reference and ONU and widens each interval by the uncertainty. The midpoint of the extremes minimizes the largest possible error for a constant correction. In `validation`, it tests the same value on later points within the range of the adjustment readings. If the maximum error increases or exceeds the tolerance in either phase, the program omits the correction.

In the example, the maximum validation error drops from 0.6 to 0.2 dB. The result applies only to the simulated series. The calculation does not change the profile, the APC or the transmit power. Measurements of the unit and the burst test are still missing.

## GPON-13 to 15 · Reset and interrupts

The [reset model](../../openwrt/gpon/reset_flow.h) requires identification, isolation, TX block and reference before the transitions. Whoever is responsible for the lane must specify, on the same monotonic time base, the five absolute limits for mode, synchronization, reset command, release and completion. The global deadline also limits each phase. A repeated wait does not extend the deadline. The maximum number of polls does not serve as a deadline in seconds. At each phase, keep a LAN reference with link, errors, drops and round-trip counters. A change in the LAN invalidates the isolation hypothesis.

The [lane adapter](../../openwrt/gpon/rtl9607c_lane.c) uses the Linux boot clock, `CLOCK_BOOTTIME`, in nanoseconds. Each read must carry a timestamp obtained during the collection itself. The controller confirms power and inhibition before and after each valid read and the lane operations. The shortest deadline among the phase, the reset and the startup limits the wait. Electrical confirmation is still necessary, even if the bus stops responding.

The [in-memory test](../../tests/driver/test_lane.c) goes through the 16 possible MAC states. The [guest](../../tests/vm/guest_lane.h) interrupts the attempt after the selector change, the reset command, the release and the final read. Record the last clock effect and the last reset effect separately. If the confirmation of a write is missing, preserve the inhibition and treat the state as uncertain. In case of failure between the command and the release, the MAC may stay in reset. The LAN measurements and the board-specific recovery procedure are still missing.

[Startup](../../openwrt/gpon/rtl9607c_rxtx.c) verifies the shared DMA immediately before preparing the lane, after rereading the profile and after the VLAN and interrupt checks. The [virtual test](../../tests/vm/fixture.c) alters or omits each read and simulates two types of return error. The two passes over the eight registers at each step generate 192 cases. The failure must prevent the new session, preserve the tables and request shutdown. Another seven cases simulate a different RX ring, a busy ring or NAPI, data and management reservations and pending transmissions of each type. None of them allows starting the reset or releasing the previous session's resources. The physical LAN test is still necessary.

| Phase | What to compare | Failure to distinguish |
| --- | --- | --- |
| `WAIT_MODE` and `WAIT_LANE` | Reference mode and selection, observed synchronization and copper link | Missing reference, stopped lane or event from another port |
| `WAIT_ASSERT` and `WAIT_RELEASE` | Confirmation of the change on each command. Two new reset reads around the mode verification before release. Independent synchronization maintained | Interrupted reset, stale confirmation or read failure |
| `WAIT_DONE` and `MAC_CONFIRMED` | End of the new cycle, MAC state and new profile comparison | Old completion bit, failure after reset or effect on the switch |
| `hold`, `resume` and `halt` | Block during adjustments and return of timing control to the MAC only after checking | Loss of the block or of power in any phase. The stop does not depend on the bus succeeding |

| Source | Identification in the project | Samples expected before, during and after the event |
| --- | --- | --- |
| Module | Pin 8 suggested by the factory file | Line state, cause and independent confirmation. The actual route remains unknown. |
| Switch and GTC | Input 15 on the interrupt controller of the compiled tree | Copper and GPON masks, pending bits of each source, passage of the superframe counter, LOS, LOF, LOM, events handled by IRQ or supervision. A LAN event cannot be consumed as an optical event. |
| GMAC0 | Input 36 in the compiled tree | Management pending bit, mask, acknowledgment, NAPI work and return of descriptors. Also compare LAN delivery during simultaneous events. |

### GPON-15 · How to distinguish a receive failure from a pending event

The [receive profile](../../openwrt/gpon/rtl9607c_receiver.h) needs the optical and clock and data recovery (CDR) levels with normal signal, enables, polarities, filter, burst controls and maximum collection duration. Compare these fields with the independent indications of reference, synchronization, signal, module alarm and TX inhibition. Record the origin of each value per revision. No value from the guest serves as board configuration.

| Case | Reads and events to compare | Required result |
| --- | --- | --- |
| Change between the two samples | Configuration and raw signal level, reset state and digital burst parameters | Stop the attempt. Preserve the cause and state which reading changed. |
| Qualification failure during supervision | GPON event and copper link change pending at the same time | Before dispatch, both pending bits and the event history remain available. |
| Transient LOS, LOF or LOM | Normal current state and history with a single alarm. Compare IRQ delivery with periodic polling | Dispatch reads the upstream and downstream histories once each. The protection stops the session and preserves the copper pending bit. |
| Interrupt polarity changed | Route, Linux line, masks and polarity control before and after the sample | Stop using the route. In the periodic test, preserve both pending bits and do not read the history. |

The [in-memory test](../../tests/driver/test_receiver.c) covers the read in both orders and the sample deadline. The [virtual test](../../tests/vm/guest_activation.h) separates qualification from the event read. On the IRQ actually delivered, the dispatcher acknowledges the GPON pending bit before qualifying reception. The test of preservation of both pending bits uses periodic supervision before that acknowledgment.

The tree inputs are not fixed Linux IRQ numbers. Record the association at runtime. The [switch test](../../openwrt/gpon/rtl9607c_irq.c) with a copper event does not demonstrate the arrival of a GPON event.

## GPON-16 to 18 · Descriptors, queues and isolation

### Format per direction

The table describes the [data model](../../openwrt/gpon/rtl9607c_data.h), the [DMA control](../../openwrt/gpon/rtl9607c_dma.h) and the [guest examples](../../tests/vm/guest_dma.h). SID identifies a seven-bit flow. The GEM port number has twelve bits. A queue of the vendor's API does not by itself identify the Linux ring.

| Flow | Fields the code requires | Test case and pending physical hypothesis |
| --- | --- | --- |
| OMCI RX, PON → CPU | 16-byte RX descriptor. OWN returned, expected address, start and end in the same descriptor, no DMA errors. Reason 229 in `opts2[28:21]`, port 5 in `opts3[19:16]`, SID in `opts3[28:22]`. No extracted VLAN tag. Session and GEM of the queue must match. | Virtual ring with eight slots, stride of 2,048 bytes and offset of 2. Baseline message of 48 bytes, reported as 48 or 52, or extended of 14 to 1,980 with declared capacity. The model rejects an incorrect reason, size or address. Confirm on the board the alignment, port, reason, extraction and FCS. Also record the raw length and bytes 44 to 47. The driver accepts four zero bytes there as a missing CRC and rejects any other wrong value. |
| OMCI TX, CPU → PON | 20-byte descriptor. `opts1` uses the base `0x30800000` plus length and end of ring, as Ethernet does. The stock driver clears bits 27 and 26 for this flow. Records of older images have `0x38800000` and stay valid for those images. `opts2` selects port 5 and `opts3` combines `0x00b00000` and SID. The owner publishes OWN last. | The archived reference uses index 4 and a query by bit 0. Confirm queue, CRC and FCS, without projecting Ethernet handling onto the message. Verify full queue, late completion and address change. |
| Ethernet RX, switch → CPU | Shared ring with in-band ApolloPro tag. Separate copper from port 5. The PON data path checks SID, generation, service and VLAN before delivery. | The MIPS configuration test uses 1,024 descriptors. The guest uses a smaller ring. Check sizes, FCS removal, tag position and copper preservation when there is an old completion. |
| Ethernet TX, CPU → switch | Shared transmit ring. The data path uses an eight-byte ApolloPro tag, port 5 mask, SID and active grant. Copper cannot indicate a PON destination. | The MIPS test uses 2,048 descriptors. The model reserves capacity for OMCI responses. Measure interference between queues, errors and return deadline under load. |

For each direction, keep counts of sent, accepted, rejected, pending and returned, with the instant and reason of the first mismatch. Discard the frame contents. The table fields explain the current parser, without attesting to the format delivered by the hardware.

To check the [simulated sample](../../openwrt/examples/descriptors.json), run `python3 -B openwrt/offline.py --omci-descriptors openwrt/examples/descriptors.json`. The [comparator](../../openwrt/omci_descriptors.py) verifies publication and return, including at the last slot of each ring. The [field guide](BENCH-GUIDE.md#omci-management-descriptors) explains how to cross-reference the sample with the session and the queues without including addresses or messages. The mapping and integrity declarations depend on independent measurement.

The [transmission test](../../tests/driver/test_omcc_tx.c) goes through rings of 16 to 2,048 slots, with up to eight OMCI responses among data frames. Before processing a request, the controller compares the sequence of pending responses with the ring using CPU metadata. On return, it requires that only OWN has changed in the PON TX descriptor. Compare the hardware's write with this hypothesis for data and management separately. A mismatch requires characterization of the fields the GMAC may alter. Applying the rule to the board still depends on these measurements.

The [retention test](../../tests/driver/test_omcc_ring.c) uses the publication and withdrawal functions of the compiled controller. To reproduce the in-memory test, use `python3 -B tests/driver/test_shared.py` with `UF_QEMU_MIPS` pointing to the local emulator after building the image. The test simulates the return of each slot between two polls and verifies the preservation of the bytes on stop failures. It also covers 50 failures in ring preparation.

| Moment in RX preparation | Evidence needed in case of failure |
| --- | --- |
| Before the first descriptor | The ring remains without an owner, with no new writes to the descriptors and without publication of the address. |
| After preparing the descriptors and before reporting the base | Publication remains blocked. The ring stays reserved until the stop is confirmed. |
| After publication and the two configuration reads | The controller prevents activation of the queue and of NAPI. Confirm the stop before releasing any memory. |

At the three stages, record separately the status of the common rings, the management interrupt, the mask, admission and activity. The interrupt reader must preserve pending events. A simultaneous LAN interrupt needs to be served only by the LAN path.

### Publication of the second RX ring

The [publication adapter](../../openwrt/gpon/rtl9607c_rx_ring.h) writes the four registers of the second ring. Their fields come from the stock firmware and are listed with their source in [rtl9607c_queues.h](../../openwrt/gpon/rtl9607c_queues.h). No board has confirmed them yet. The [guest](../../tests/vm/guest_rx_ring.h) uses the same values.

1. Confirm the revision and the exclusive reservation of the second ring. Read the size, the CPU number, the thresholds and the current descriptor before anything writes them.
2. Before the first publication, confirm that the ring is off, the IRQ masked, the current descriptor at zero and NAPI removed. The test rejects a pending interrupt without clearing it.
3. Check the order of the writes and of the readbacks. The adapter writes the size, the CPU number and the thresholds, rereads each of them and publishes the base last.
4. A ring that never ran must stay at descriptor zero. A running ring may advance at any time, also between two sessions. The counts, the thresholds and the base must stay the same.
5. In case of error, assume that a write may have reached the device. Keep the memory until the GMAC has stopped. In the virtual test, use `--gmac` with a new output file to preserve the counts without storing DMA addresses.

### GPON-17 · Life of the second ring

No known register says that the second ring is idle, or reports its buffer size and offset. The driver no longer asks for such a register. It starts the ring once and keeps it until the GMAC stops.

| Moment | What the driver does | What to measure on the board |
| --- | --- | --- |
| First session after the GMAC starts | Writes the ring registers and sets bit 17 of IO_CMD1 | Whether the LAN keeps running through this write |
| Between two sessions | Drops completed frames every 10 ms and gives the buffers back | Frames that still arrive after the flow was removed. Whether LAN traffic slows down |
| Next session | Drops the rest, marks completed descriptors as stale and continues at the same place | Whether the OLT repeats a first request that was dropped |
| GMAC stop | Clears both command words and both masks, clears the events, waits for the handlers and 10 µs, then reads the four words back | Whether any buffer still changes after the stop |

If the four words do not read back as zero, the memory stays allocated. Also watch the flow control of the GMAC near the end of the ring, because the driver never moves the CPU number.

### GPON-17 · Open question about the CPU tag

The LAN needs CPUTAGCR (0x48) at 0. The stock firmware receives OMCI with `0x9022ff04` there and with CONFIG bits 23 and 22 set. Capture one frame with priority 7 in the second ring with the current settings. Record the second and third descriptor words and the first 16 bytes of the frame on the PC only. If the second word has reason 229 and the message starts at once, the current settings work. If a tag comes first and the reason is missing, both flows need the same mode. The [driver guide](../../openwrt/gpon/README.md#what-ring-2-and-the-omcc-need-from-the-chip) has the decision table. Do not change these registers in the driver before this result.

### Admission of the second ring and LAN isolation

The [admission adapter](../../openwrt/gpon/rtl9607c_rx_gate.h) compares the eight receive priorities and checks that only the reserved priorities use the second ring's selector. The [guest model](../../tests/vm/guest_rx_gate.h) uses fictitious priorities and a fictitious selector. Before considering integration on the board, verify the points below.

- Compare the switch's classification with the route of each priority. Confirm that the LAN and the other services cannot receive the priority reserved for management.
- Confirm the RX2 polarity, the preservation of the other bits during a masked write and the independent indication of admission. The adapter requires the multiple-ring mode to be configured. It only reads the priority map.
- After the `Configure_Port-ID` confirmation, compare the base, the counts, the cursor, the format and the threshold before and after checking the descriptors. The session must be the same, with the cursor at the origin and NAPI disarmed. Confirm that the engine stayed stopped between the two reads. The first interrupt must still be masked when opening RX2. On an open failure, check the close request and the physical response. An inconclusive response blocks reopening.
- Record separately the closing of admission and the end of the DMA transfers. On the guest, nine tests start with a flow already open. The difference between commanded closes and opens must correspond to these nine flows.

### Data still missing to join the transceiver, DMA and controller

The [board module](../../openwrt/gpon/rtl9607c_board.h) joins the three parts and sets the stop order. It inhibits TX first, then closes the DMA in both directions and then cuts the supply. The values below depend on the revision. The code assumes none of them.

| Part | Value to obtain | How to confirm |
| --- | --- | --- |
| Supply and inhibition | Two commands and two independent feedback signals, with pin and polarity. Rise and fall times | Schematic and electrical measurement at the feedback points |
| Calibration | Volatile windows, pages and offsets of the RTL8290. Reference profile of the unit, obtained from a source other than the flash being compared | Component document and power measurement with a calibrated instrument |
| Lane | Reference clock, synchronization, PLOAM bit order and the `prepare_lane`, `qualify`, `hold` and `resume` routines | Independent readings with TX inhibited |
| RX2 | Admission, event and idle bits, and the format of the second ring | Frame counts and engine readings with the LAN active |
| Management and data TX | Exclusive SIDs, admission command and indication that the last access has ended | Engine readings during and after the drain |
| Queues | T-CONT, selectors, idle values and OLT profile | [Authorized profile](../../openwrt/gpon/olt-profile.json) and queue readings |

### Simultaneous interrupts and DMA stop

The [optional IRQ adapter](../../openwrt/gpon/rtl9607c_rx_irq.h) is compiled separately. The [virtual GMAC](../../tests/vm/guest_rx_irq.h) uses different positions to enable the queue and acknowledge the event. The numbers used on the guest are fictitious. Before associating the adapter with the board, record the revision, the reserved queue, the owner of each bit and the source of the indications of admission and end of memory accesses.

| Check | Condition to proceed | Reason to keep the queue closed |
| --- | --- | --- |
| Association | Uncached 32-bit map, access without waiting, interrupt masked on both reads and no own event pending between them | Shared bit, unknown polarity or read that clears the cause |
| Simultaneous event | Management acknowledges only its bit after checking the mask. The LAN serves its own event. | The acknowledgment interferes with the LAN or erases a new event |
| Stop | With NAPI removed and the mask applied before and after `synchronize_irq`. The ring may keep receiving into its own memory. | A read fails or the mask changes. Keep the binding, the descriptors and the buffers. |

The [C test](../../tests/driver/test_rx_irq.c) goes through the five enable positions and the 32 event positions with 32 combinations of the other bits. On QEMU, check the `rxirq` and `rxfence` lines at shutdown. The first records the mask transitions and the simultaneous acknowledgments. The second requires six memory retentions after failures on the second read. These checks leave open the bit mapping and the physical instant at which the DMA ends.

### Binding of the second ring to the GMAC

The [RX2 adapter](../../openwrt/gpon/rtl9607c_rx2.c) was compiled separately. The [virtual test](../../tests/vm/guest_rx2.h) uses a fictitious platform device with a Linux interrupt. The guest values do not identify the board's route.

1. Document the reservation of the classifier, the priorities, the queue and the interrupt cause. Identify the device that holds the DMA memory. Compare the ring, interrupt and priority registers with `rtl9607c_queues.h`.
2. In the driver integration, with RTNL acquired and the interface active, prepare the memory before associating the controller. The adapter queries the IRQ resource at index zero and the 32-bit map on the GMAC device. Confirm that this IRQ belongs to the driver and remains registered throughout the reservation.
3. Associate the [status client](../../openwrt/gpon/rtl8290_status.c) and RX2 with the same controller. The `uf_rx2_service` structure receives the SID, the T-CONT position, the receive reason, the deadlines and the upstream flow. The guest values serve only for simulation.
4. For each association, leave `management` empty. Use `uf_rx2_attach_queues` for the integrated scheduler or `uf_rx2_attach` for the external one. The function prepares the seven RX2 operations and verifies the shared rings, the memory, the admission, the mask and the pending events before calling `uf_status_attach`. The caller's scheduler remains unchanged.
5. Check the opening during OMCC configuration in O5, with the current revision and generation and data still suspended. The adapter opens RX with the interrupt masked and checks the reservation before and after enabling TX. The TX control must act only on the management channel. The LAN may have descriptors in the same physical queue.
6. Remove the controller before undoing the binding and before stopping the GMAC. If the IRQ disappears or the upstream flow does not come to rest, keep the memory and the reservation. An event of a running ring does not block the release. Accept another controller only after confirming the release.

### GPON-17 and GPON-18 · TX admission on the management channel

The [SID control](../../openwrt/gpon/rtl9607c_qmap.h) is optional and stays out of the passive image. Before using it, the revision documentation and an independent measurement need to confirm the function of `PON_SIDVALID`, the effect of the masked write on the other flows, the selector, the binding of the queue to the T-CONT, the drain command and the page count. The stock firmware uses SID 127, T-CONT 31 and local queue 24. The guest uses other numbers.

1. Choose one form in `uf_rx2_service`. Use the board's `tx.set` and `tx.sense`, or provide `upstream` with the `UF_OMCC_SID_EXCLUSIVE` policy, the same map as the controller, SID, T-CONT position and local queue. With `upstream` the driver reads the valid bit, the [drain command](../../openwrt/gpon/rtl9607c_drain.h) and the page count of the switch.
2. Reserve the route until RX2 is released. Check the eight positions of the group, the neighbors' bits and the queue selector before and after opening. The integrated scheduler rejects a data route that occupies the same physical queue. An external scheduler needs to guarantee this exclusion.
3. In case of grant withdrawal, check that the close reached the originally reserved SID. Keep the reservation while the flow is not at rest. A clear valid bit alone does not authorize returning the buffers.
4. On QEMU, compare `sidgate` with `omcctx`. Since `sidgate=v3` both have the same 29 opens, because the valid bit is the admission. For data, the sum of the commands with the management SID on and off must correspond to the effective opens and closes plus the command discarded by the simulator.

A closed flow is at rest when the GMAC has returned every descriptor, the drain command is not busy and the flow holds no page. The driver reads the three facts under the GMAC transmit lock, after it has stopped new traffic. No source says that zero pages means a sent or lost frame, so measure these points.

| Measurement | Why |
| --- | --- |
| Time from the drain command until its busy bit clears, with an empty and with a full queue | The driver polls 10,000 times, as the stock firmware does, and then gives up |
| Page count of the SID while it sends, right after the close and after the drain | Zero has to come after the last frame has left or was dropped |
| Time from the close until all three facts hold | The driver allows 20 ms on the management flow. This limit is our own |
| Page counts and drains of neighboring flows during LAN and data traffic | The command registers serve all queues |

If a drain times out or the pages never reach zero, the driver keeps the flow closed and the memory reserved. It never sends a second drain. The GMAC v7 record comes from the older guest, which had a status word that the chip does not document. It stays readable. New runs have `txstream` instead.

### GPON-17 · IRQ reopening and RX2 memory

The [GMAC variant](../../openwrt/gpon/gmac-owner.patch) is applied to a second copy of the driver and compiled for MIPS outside the passive image. The [IRQ record](../../openwrt/gpon/rtl9607c_gmac_irq.h) is published only after the driver obtains the interrupt. Automatic disconnection happens on `NETDEV_GOING_DOWN`. If the reservation still exists at `ndo_stop`, the driver tries to release RX2 with the original registered IRQ. Only then does it invalidate the record under the queue service lock and stop the hardware.

Compare the reservation state before and after the stop. If there is a pending transmission, an active binding or doubt about the IRQ, preserve the reservation and its objects. The GMAC shutdown proceeds even in this situation. Reopening does not give the new handler permission to release an old reservation. After a confirmed release, check that the new reservation uses the same GMAC memory with the new IRQ sequence. Verify separately the startup block after power failure and the withdrawal of the status client.

In the simulation, the first record has sequence 1. The stop advances to 2 and the reopening to 3. The IRQ number and the Linux IRQ structure remain the same. The adapter rejects the handler of another device and the requests of the previous reservation. When the 32-bit sequence is exhausted, the same GMAC instance stops accepting new RX2 reservations. This counter is independent of the GPON session and the service generation.

In the GMAC v8 record, read `irqowner` as the count up to the first interface stop with the RX2 reservation. The third request occurs at resumption. The `released` field of `irqstop` also includes the release before the first handler change. That is why the total of three releases corresponds to two interface stops and one initial release. Sequence 6 indicates that record 5 has already been revoked.

The initial association, the connection to the controller and the release also verify the ring fields and the two coherent memory areas. On release, the controller still needs to synchronize the IRQ. If a ring that never ran has a residual byte, the operation fails without clearing the data. A running ring only needs its own addresses and end mark. The [check on PC and MIPS](../../tests/driver/test_omcc_ring.c) covers separately each byte of the smallest accepted configuration.

The [allocation record](../../openwrt/gpon/rtl9607c_gmac_rx.h) begins when the GMAC receives the coherent memory. The `uf_rx2_acquire` call receives the number of slots, the size of each, the offset and the extended OMCI capacity. The GMAC provides the addresses. If the second check of the rings fails, the GMAC keeps the memory and the controller is left without a reservation. The next attempt must use the same configuration. The test verifies swaps of pointers and addresses before the first reservation and after the IRQ reopening.

In the `--gmac` export, version 5 includes the `irqowner` line. In the console, `rxclean=v1` separates the rejections at reservation, association and release. Version `rxclean=v2` adds initial preparation failures, memory replacements, confirmed reuses and scheduler calls with a previous IRQ record. Preserve the `--capture` header and the console of the same round. Reprocessing checks the declared version before writing the files. The latency, the IRQ continuity and the end of accesses on the physical bus still depend on the board.

In the physical revision, check the effect of the command source selected in the [transmission control](../../openwrt/gpon/rtl9607c_omcc_gate.h). Record the admission bit and the three rest facts separately, also during simultaneous LAN traffic. Reading back the written command does not confirm the stop.

In the lane stop routine, confirm the transceiver's independent block and call `uf_rx2_halt`. Keep the power withdrawal even if the confirmation fails. If the TX closure is uncertain, preserve the reservation and the mappings. A new call only observes TX until it obtains two consecutive readings of a closed flow at rest. It does not repeat the drain. The GMAC remains responsible for returning the pending descriptors. The [in-memory test](../../tests/driver/test_omcc_gate.c) reproduces the wait and the read and write failures.

The second ring keeps running after a failure, so it also latches events for the frames that the driver drops. Nobody acknowledges them until the next session enables its interrupt. Binding, attachment and release accept such an event only while the ring runs. On a ring that never ran, an event belongs to somebody else and blocks the reservation.

On the PC and emulated MIPS, the [ring test](../../tests/driver/test_rx_ring.c) and the [retention test](../../tests/driver/test_omcc_ring.c) use the adapter code with the in-memory bus. In QEMU, the `rxops` line identifies the configuration rejections, operations from another controller and calls after release. The `rxkept` line counts the frames dropped between sessions and the late events. The test does not confirm the physical position of the event bits.

### Who controls each resource

`rx_state` reads the enable bit of the ring and the interrupt mask from the chip, under the GMAC lock and without waiting. The read must not clear events. Admission also needs the driver's own flag, because the ring keeps running between sessions. No indicator tells that the ring has finished its memory accesses, and the absence of an interrupt does not prove it either.

| Moment | RX admission | Management interrupt | Ring 2 |
| --- | --- | --- | --- |
| Before arming and in both ACK checks | Closed | Masked | Off before the first session, running later |
| Right after opening, before the first query | Open | Masked | Running |
| During processing or the wait for space | Open | Masked | Running |
| After rearming the interrupt | Open | Enabled | Running |
| Between two sessions | Closed | Masked | Running, frames dropped |
| Before returning memory | Closed | Masked | Off, after the full GMAC stop |

| Resource | Available operation | Criterion for integrating on the board |
| --- | --- | --- |
| Common GMAC rings | `read_ring` compares the state of eight registers twice. `uf-gpon gmac` summarizes the result. | Compare `matched` with the copper delivery. A mismatched base or changed format prevents use by the PON. |
| Dedicated management RX | `gate` controls admission. `rx_publish` publishes the inactive ring. `rx_readback` compares base, count, CPU number and thresholds in two passes before processing each request and transmitting the response. | Frames that arrive before the `Configure_Port-ID` acknowledgment are dropped. Reading the common rings does not measure this. |
| GMAC interrupt and NAPI | `rx_pending`, `rx_mask`, `rx_ack` and `rx_state` belong to the dedicated source, with no waiting inside the IRQ lock. | A completion must be consumed once. Include a full queue, an event during re-enabling, a missing IRQ and a simultaneous copper event. |
| Stop | The driver checks the memory and its owner before and after `rx_fenced`. It requires NAPI to be unbound and `rx_state` to indicate access closed and IRQ masked. Memory is only freed after the full GMAC stop. | Without confirmation, retain the binding and buffers. Check RX, TX and data deadlines separately. |
| Scheduler and tables | `map_path`, `reserve`, `read_queues`, `read_encryption`, `publish`, `quiesce` and `release` associate the path, queues and service generation. | Translate the real profile into T-CONT, Alloc-ID, GEM, the SID of each direction and queues. Measure the service state on the hardware before and after publication. |

The controller cross-checks the T-CONT and GEM CTP of the OMCI path against the two queues, the two descriptors, the SIDs and the entire VLAN grant. The physical position and traffic type are results of the selection. A new offer that mixes routes does not change the service in effect. The [queue check](../../openwrt/queue_routes.py) compares the [fictitious record](../../openwrt/examples/queues.json) with the OLT and ONU files. The `v2` and `v3` formats select the route by the offer and the binding. `v3` also requires `read_queues` to report the activity of both engines. Check `drain_checked` in the result. A closed queue may have work in progress. On the hardware, the authorized table and the independent reading of each resource are still missing.

The [scheduler adapter](../../openwrt/gpon/rtl9607c_qmap.h) requires an explicit correspondence between the authorized route and the two physical selectors. To evaluate a revision, document the lower device, the register map, the exclusive ownership of the SIDs, the idle values of each selector and the effect of `PON_SIDVALID`. Check in which of the group's eight T-CONTs the upstream queue appears. A queue that is missing, duplicated or assigned to another T-CONT prevents the reservation. Physical queue 127 is outside this profile.

To use the [integrated scheduler](../../openwrt/gpon/rtl9607c_rx2.c), fill in the routes of `uf_scheduler` and the pairs of `uf_rx2_profile` in the same order. Leave free the fields for reservation, publication, stop, return and reading of the queues and GEM. Check that routes sharing a selector use the same idle value. If two T-CONTs of the same group claim the same upstream queue, fix the profile before binding.

The board must supply five operations. `claim` reserves the closed path, `receive` controls downstream admission, `gem` measures the service state and `drop` returns the reservation. For the fifth operation, choose `observe` with the complete reading, or `stage` with the independent identification of the reservation. With `stage`, leave `receive` empty too, because the driver then uses its own [data reader](../../openwrt/gpon/rtl9607c_data_feedback.h). Only use `-EAGAIN` in `claim` when the contention has caused no effect. An inconclusive return blocks the controller. In QEMU, compare `queueowner=v1` on the console with the total operations in `qmap=v1`. An interrupt before the first write returns the reservation without restoring selectors.

When using `data_feedback`, leave `observe` and `receive` empty. The driver reads the TX admission from the `PON_SIDVALID` bit of the data flow. TX is at rest when the GMAC has returned every PON data descriptor, the drain is not busy and the flow holds no page. No gate of the chip covers downstream data alone, so RX admission is a flag in the LAN receive path. The [simulator](../../tests/vm/guest_pon.h) has the same registers.

To qualify this option, measure the interval from the first `stage` reading to the route confirmation after the switch and GMAC queries. The session, revision, generation, SIDs and the other route fields must match. The reservation must remain readable until the selectors are returned. Keep RX2 and the GMAC IRQ registered during this period. If the page count turns out to mean something else, use an independent implementation of `observe` and `receive`.

Check that the selectors are returned in the reverse order of the reservation, including after an error between the RX and TX openings. Use `--scheduler` to separate the totals of this simulation from the traffic and queue files.

Keep `drain.poll_us` and `drain.timeout_us` at zero until you have measured how long a data flow needs to come to rest. This profile requires immediate rest, so one frame still on its way at the stop blocks the reservation. To evaluate a wait, account for the closing commands, the switch reads and two spaced confirmations within the deadline. An activity indication between the confirmations restarts the count without renewing the deadline. Check that the remaining time fits in the supervision window or that the lane is already powered off. A query error, including `-EBUSY`, blocks reuse of the reservation.

The [QEMU test](../../tests/vm/guest_data_feedback.h) uses a 1 ms interval and a 5 s deadline exclusive to the simulation. In the `queues=v5` record, compare the `queuedrain=v2` cycles with the `datafeedback=v3` ones. Each cycle has one initial reading and one more per interval. Separate the returns to activity from the two final idle readings per cycle. Preserve the previous records with the original version.

To compare the three local files, run from the repository root.

```sh
python3 -B openwrt/gpon/queue_profile.py \
  --profile tests/vm/queue-profile.json \
  --queues openwrt/examples/queues.json \
  --onu openwrt/examples/onu.status
```

The [comparator](../../openwrt/gpon/queue_profile.py) checks the CRC of the local RAM image, the binding and the complete queue cycle. The `--crc32` option lets you supply the reference CRC of another capture. The [fictitious profile](../../tests/vm/queue-profile.json) contains the entire route table in the same order as the queue file, including the VLAN and traffic fields. Each route adds four numbers.

| Field | Meaning |
| --- | --- |
| `local_us` | Upstream queue from 0 to 31 within the group of eight T-CONTs. The group starts at 0, 32, 64 or 96. |
| `selector_ds` | Downstream selector from 0 to 2. Files with `format` `v1` also accept 3 |
| `idle_us` | Previous value of the upstream selector from 0 to 127 |
| `idle_ds` | Previous value of the downstream selector from 0 to 2. Files with `format` `v1` also accept 3 |

In the example, route 2 is active in generation 9. The three calculated upstream queues are 75, 75 and 93. The comparator rejects a missing or swapped route, the active queue 127, conflicts between T-CONTs and incompatible idle values. A positive result confirms the consistency of the files. Ownership of the flows and the response of the registers depend on observation on the board.

| Moment | Expected result of `read_queues` |
| --- | --- |
| After reserving, before the first CAM operation | Correct generation, queues and flows, RX and TX closed and idle |
| After programming the tables and binding the GMAC | Same route, still closed and idle |
| After reading back the CAM, the flows, the VLAN policy and the rings, before publishing | Same route, with both directions closed and idle. Check the assignment and GEM state again. On a mismatch, stop before calling `publish`. |
| After publishing and in subsequent checks | Route in use with both directions open. Each engine may be idle or busy. |
| After the stop, before removing the tables | Same generation withdrawn, both directions closed and idle and reservation kept until release |

The [VLAN control](../../openwrt/gpon/vlan.patch) keeps LAN ownership with DSA. The model requires filtering, port 5 with PVID 0 and tag preservation on ports 5 and 9. A grant contains up to 17 distinct, ordered IDs from 1 to 4083. Untagged traffic and VID 0 need explicit authorization. Test the extremes 1 and 4083, the reserved 4084–4094, duplication, stacked tags, a change to a LAN VLAN and withdrawal during a bus error. Check the complete table before startup, after reset and on withdrawal. Creating the interface in LuCI does not grant traffic.

## GPON-19 to 24 · OLT, instrumentation and service

The bench still needs to report manufacturer, model, version, test port, profile, authorization method, OMCI formats, inventory, VLAN or native service and traffic goal. Record only technical characteristics. Do not keep subscriber identifiers, credentials or secrets. For each instrument, record range, unit, uncertainty, calibration reference and ability to capture bursts. The planned setup is an isolated test OLT, an instrumented optical path with documented attenuation and the ONU under test. The responsible technician defines limits, interruption conditions and return before the optical stage.

### GPON-19 · Check the OLT profile, the offer and the measurement

The [checker](../../openwrt/gpon/olt_profile.py) reads local files and checks the project's RAM image. Use the development tree with the local image available. The tool does not communicate with the OLT or the ONU. It does not change switch tables or enable the fiber.

Keep a copy of the [blank record sheet](../../openwrt/gpon/olt-profile.json) outside the repository. Keep the public template free of bench data. The [example record sheet](../../openwrt/examples/olt-profile.json) is fictitious and uses the [virtual scheduler](../../tests/vm/queue-profile.json). Its values cannot be used to program the board.

| Group | How to fill in |
| --- | --- |
| Source and version | Keep `format`. Use `simulation` or `bench` in `source` and the eight-digit lowercase hexadecimal CRC32 of the RAM under study. |
| `olt` | Record manufacturer, model and version. Use local references for the port and the profile. Omit subscriber data. |
| `registration` | Specify `sn_only`, `sn_with_password` or `other`. Declare separately whether the scope was confirmed, whether the ONU has its own registration and whether there will be OLT readings. Do not include serial numbers, passwords or keys. The record sheet does not prove authorization. |
| `assignments` | Use integers for fixed values and `dynamic` for negotiated assignments. In `alloc_id`, `onu_id` requires the same value as the ONU-ID and the OMCC position. Both `dynamic` and an integer from 256 to 4095 require explicit assignment in another position. |
| `service` | Provide OMCI instances, queues, descriptors, SIDs, expected encryption, untagged traffic and VLANs in ascending order, without repetitions. Use `missing` when GAL, IW or inventory are proven absent. Check separately the format of the last service change and the formats the inventory supports. |
| `access` | Use `dhcpv4`, `static`, `pppoe` or `other`. VLAN 0 represents the untagged service. The comparison with QEMU traffic covers DHCPv4 on VLAN 600. |
| `goals` | Declare the IPv4 MTU in bytes, the minimum TCP rates in kbit/s, the maximum UDP echo loss in parts per million and the RTT 95th percentile limit in microseconds. Define the limits with the person responsible for the service. |

Leave `null` in each unknown piece of information. `false` expresses an explicit negative and `0` may be a valid service value. The checker rejects extra or repeated fields. The OLT's private labels are kept out of the output. The `additional_authentication` indication translates only the declared method. A method other than the two provided for keeps GPON-22 open.

Run the examples from the project root. The first call should list 37 open items and exit with code 1. The second performs the complete comparison of the example with the recorded files.

```sh
python3 -B openwrt/gpon/olt_profile.py --profile openwrt/gpon/olt-profile.json

python3 -B openwrt/gpon/olt_profile.py --profile openwrt/examples/olt-profile.json \
  --omci openwrt/examples/omci-profile.json --scheduler tests/vm/queue-profile.json \
  --olt openwrt/examples/olt.json --onu openwrt/examples/onu.status \
  --queues openwrt/examples/queues.json --wan openwrt/examples/wan.status \
  --traffic openwrt/examples/traffic.json --qemu-series tests/data/recoveries.zip
```

The output reports how far the check progressed.

1. `sheet` lists the open items in `missing_items` and the conflicts in `differences`. Complete filling allows analysis of the other files.
2. `planning` uses `--omci` and `--scheduler` together. The sequence must retain the path after the last reset. A Set's mask does not reveal the programmed value or whether there was a change. A partial MIB reading appears with the available total and the number of lines read.
3. `capture` adds `--olt`, `--onu` and `--queues`. Compare the service observed in O5 with the profile and see whether the selected route matches the expected one. When applicable, include `--wan` with the v2 reading of VLAN 600 in the same generation.
4. `virtual_traffic` also requires the WAN and the `--traffic` and `--qemu-series` pair. The checker checks the recoveries ZIP and the session, revision, generation, interface and times of the three rounds of the first reservation. It evaluates the goals only in the corresponding DHCPv4 round. The planning sequence and the OMCI messages that generated the capture are separate evidence.

To reconstruct the data from a single virtual console, keep the file at the original path indicated in the header. New captures include the size and SHA-256 of the console bytes in `host.log`. Keep the original line breaks. The comparison detects an accidental substitution when the header remains intact. Old pairs remain subject to the controls of the source format. In the second call, keep `--profile`, `--omci`, `--scheduler` and `--olt`. Replace the other options with `--qemu-capture path/host.log path/console.log`. The program requires the guest table, validates the virtual machine shutdown and reconstructs the exports in memory. This is the only mode that produces `console_checked=true`. With loose files, compatible generation numbers and times are not enough to demonstrate a common origin.

To check the ten outputs already exported from a capture with `gemwindow=v1`, run the command below at the project root, adjusting the paths for a single round. `test_vm.py` returns 0 on confirmation and 2 when it refuses the comparison. The `--verify-exports` option only compares the indicated files. A missing or mismatched file interrupts the check and stays as it was. Without this option, reproduction requires new paths to generate the outputs.

```sh
python3 -B tests/vm/test_vm.py --replay work/my-run/host.log work/my-run/console.log \
    --verify-exports --traffic traffic.json --queues queues.json --recoveries recoveries.zip \
    --omci omci.csv --gmac gmac.txt --scheduler scheduler.txt --endpoints endpoints.txt \
    --descriptors descriptors.json --signal signal.json --gem gem.json
```

In previous captures, omit the options that did not exist in the version recorded in `host.log`. A capture without `gemwindow=v1` remains eligible for the original checks.

In `olt_profile.py`, code 0 indicates consistency at the requested level, 1 indicates open items or mismatches and 2 indicates invalid arguments or records. The output always keeps `physical_trial=false`. The actual OLT identification, registration and service delivery still depend on the bench.

### GPON-20 · Review the meter documentation

The [blank item](../../openwrt/gpon/instrument.json) has 29 fields to fill in. In a local copy, use the same label for each component in all the round's files. Use short references to local documents for the model, certificate, diagram, interruption criteria and return procedure. The program only checks the filling and the correspondences between files. Reviewing the documents is up to the person responsible for the bench.

From the project root, use the first command to list what is missing before you have readings. It exits with code 1 while there are blank fields. The second checks a fictitious record sheet. The third compares that sheet with the four simulated pairs.

```sh
python3 -B openwrt/gpon/optical_series.py --instrument openwrt/gpon/instrument.json
python3 -B openwrt/gpon/optical_series.py --instrument openwrt/examples/instrument.json
python3 -B openwrt/gpon/optical_series.py openwrt/examples/onu-series.json \
  openwrt/examples/meter-series.json --signal tests/data/signal.json \
  --instrument openwrt/examples/instrument.json
```

- Provide the start and end dates of the declared validity and the measurement date as `YYYY-MM-DD`. The comparison includes both end days. For an advance review, use the planned date and check again with the actual date. The PC clock does not replace the measurement date.
- Use local identifiers of up to 48 characters, starting with a letter or digit. Period, hyphen and underscore are also accepted. `calibration` identifies the ONU reference. `certificate` identifies the instrument reference. Leave unknown data as `null`.
- Record the setup's attenuation in dB and the meter's limitations for each direction. The uncertainty used in the series must cover the documented minimum for power in dB and for time in ns. Power values in dBm and magnitudes in dB are decimal strings. Times are integers.
- The range margin uses the complete power interval, with uncertainty. The smallest guaranteed window deducts the time uncertainty at both ends. The datasheet's minimum duration is the one required by the instrument in that mode. A zero margin coincides with the declared limit. A negative margin keeps the result pending.
- The joint check requires confirmation of isolation and of burst measurement capability in the corresponding records. If there is an open item, the individual results remain available, but the program omits the series maximums and the consolidated margins. Without `--instrument`, the original comparison does not evaluate the datasheet.

The margins describe only compatibility with the specified meter. The [example datasheet](../../openwrt/examples/instrument.json) does not establish the board's limits. Approval of the setup and of the feedback remains open.

### How to check the GEM observation

The [optional reader](../../openwrt/gpon/rtl9607c_gem.h) needs an independent indication from the data engine, with the time of each sample in `CLOCK_BOOTTIME` nanoseconds. It remains to identify the source in the board revision, verify which fields are available and measure the time of two observations with the queue check. The five-second deadline used in QEMU serves only for emulation. A hung operation still requires a limit on the bus itself.

1. Compare the session, revision, generation, ONU-ID, Alloc-ID, GEM and both SIDs with the active reservation. The queues and the VLAN grant must remain valid until the last reading.
2. Check both directions in the closed phase and repeat during service. The values from the RX decoder and the TX GEM confirm the binding. Only the independent source can indicate whether the service is in clear or active mode.
3. Correlate the result with the OLT reading of the same interval. If an indication is missing or there is a mismatch, record the reason and keep acceptance pending. Repeat after reconfiguration and recovery. Record only the observed state and the lab identifiers needed for the comparison.

#### Service series in the same boot

To test the check with [fictitious data](../../openwrt/examples/service-series.json), run at the project root.

```sh
python3 -B openwrt/gpon/olt_profile.py \
  --profile openwrt/examples/olt-profile.json \
  --scheduler tests/vm/queue-profile.json \
  --service-series openwrt/examples/service-series.json
```

The three records in the example exercise the initial grant, a reconfiguration and a new registration. Each file covers a single boot. For a future test, use the lab's sanitized plans and the route table of the corresponding revision. The program compares local files. Code 0 indicates consistency among the supplied data, 1 indicates an open item or mismatch and 2 indicates invalid input.

| Field | What to record |
| --- | --- |
| `source`, `crc32` and `limit_ns` | Keep the same source and image in the files. The exclusive sampling deadline comes from the qualified reader. The values in the example are fictitious. |
| `olt` | Record the observed service and the interval in which the OLT confirmed its stability. Convert both ends to the ONU's `CLOCK_BOOTTIME` scale and report the maximum alignment error in `error_ns`. With this error deducted from each end, the interval must cover the entire ONU reading. |
| `onu` | Save the output of `uf-gpon binding` immediately before and after the measurement, with the instants that bound the collection. The generation and service must remain the same. |
| `engine` | Use the independent reading of `uf_rx2_measure_gem` in the `gemwindow=v1` format. The four instants bound the operation and the two confirmations. The line also identifies the session, revision, generation, ONU-ID, Alloc-ID, GEM and SIDs. Report only the observed state in `encrypted`. If the source is unavailable, use `null`. |
| `event` and `withdrawal` | Start with `initial` and a null `withdrawal`. Between two grants, record the instant of `binding=unavailable` after the previous interval and before the next, taking the OLT error into account. The generation must advance. Use `reconfiguration` for a new revision in the same session and `new_registration` for a new session. |

If the service plan changes, supply `--profile-after` with the second record sheet. It takes effect from the first reconfiguration onward. The checker requires the same bench, port and registration method. Separate boot changes into distinct files. The comparison depends on the provenance of the records and on the reported synchronization. The passive image does not yet have the engine's physical indication.

In the virtual machine, the `--gem` option of [test_vm.py](../../tests/vm/test_vm.py) writes the three measurements of the [integrated scheduler](../../tests/data/gem.json). Each one belongs to the [traffic](../../tests/data/signal-traffic.json) and the [recoveries](../../tests/data/signal-recoveries.zip) of the same run. This series with a simulated OLT serves to verify the order of events in the guest.

To check the three files against each other without the console, use the command below. The output reports the generation, the reading duration in nanoseconds and the state observed for each failure.

```sh
python3 -B openwrt/gpon/gem_history.py tests/data/gem.json \
  --traffic tests/data/signal-traffic.json \
  --qemu-series tests/data/signal-recoveries.zip
```

### Transitions provided for by the implementation

| Transition | Event and clock of the [activation model](../../openwrt/gpon/onu_activation.c) | Future correlation at the test OLT |
| --- | --- | --- |
| O1 → O2 | Synchronization with identity available. Entry with transmission inhibited. The controller's supervision must already be valid. | Record the ONU synchronization and the start of the OLT's discovery window. |
| O2 → O3 | Valid reception of the upstream parameters. Start of TO1. | Compare the discovery event and the response within the interval provided for by the profile. |
| O3 → O4 | ONU-ID assignment for the test ONU. The remaining TO1 time is preserved. | Compare the assignment and the start of the delay adjustment. |
| O4 → O5 | `Ranging_Time` for the active assignment. TO1 is ended. | Check the operational state on both sides. Record authorization, OMCC, OMCI and data service separately. |
| O3/O4 → O2 | TO1 expired. In the model the deadline is 10,000,000 µs. | Previous assignment discarded. A late response cannot reopen service. |
| O5 → O6 | Loss of synchronization in the state machine. TO2 is 100,000 µs and a repeated loss does not renew it. | Correlate alarm and traffic interruption. The controller may end the session as protection before recovery. |
| O6 → O1/O4/O5 | TO2 expiry, broadcast or directed POPUP, respectively. The return to O4 starts a new TO1. | Verify which path was observed. Complete recovery in QEMU uses a new session and new provisioning. |
| Deactivation and O7 | A valid deactivation removes the assignment. The stop state requires an applicable event to exit. | Distinguish administrative shutdown from loss of signal. Measure whether the old queues and authorization were withdrawn. |

The deadlines above are protocol constants in the code. The board's electrical limits for startup, supervision and DMA remain unknown. Check the monotonic origin of time and the instants of entry, event, acknowledgment and shutdown. Discard events from another session. The simulation does not determine the OLT's registration method.

The `--omci-profile` checker compares the structure of the inventory and of the requests. Use `--omci-sequence` with the [sequence of 42 requests](../../openwrt/examples/omci-sequence.json) to review the order from the initial MIB. One line per new transaction makes it possible to distinguish a partial reading from the complete list. Record the real MIB counter and the repetitions separately. Record format, class, instance, mask and order, without private values. The current model covers one bidirectional data GEM CTP. Any additional topology requires separating what remains to be implemented from what the profile does not use. For service verification, compare the independent GEM observation with the ONU state in the same generation. An unknown field remains pending.

### Check the inventory and the QEMU repetitions

The OMCI matrix records the virtual session that begins after the last withdrawal of the data service. The first command checks a matrix on its own. The second also compares it with the OMCI excerpt of the console from the same run.

```sh
python3 -B openwrt/gpon/omci_history.py omci.csv
python3 -B openwrt/gpon/omci_history.py omci.csv --console work/my-run/console.log
```

The repository does not keep a matrix. To generate these files, add `--omci omci.csv --capture work/my-run` to the [local test](../../openwrt/README.md). Choose new destinations. The [checker](../../openwrt/gpon/omci_history.py) requires a new session independent of the last data grant. The matrix keeps only simulation metadata. The complete header and console stay on the PC.

1. Check the ten basic lines before configuration. Requests 18 to 21 assign the T-CONT and create the GEM CTP, the GAL and the Ethernet interworking.
2. Compare the readings with the eleven extended lines after configuration. The guest internally compares the attributes with the expected fictitious data. The CSV keeps only the number of bytes.
3. In requests 38 to 42, check the three deletions, the MIB reset and the counter reading of zero. The path revision reaches 10 after eight changes.
4. On each line, RX and TX increase twice. The repeated response must be identical and preserve the state and the read clock. The microsecond columns include the VM's processing. Use the round's console to check the exact times.

### Check the inventory descriptors in QEMU

The record of 168 descriptors accompanies virtual session 180. To produce another record, add `--descriptors descriptors.json` to the `test_vm.py` run or to the reprocessing of a console with an `omd=v1` or `omd=v2` block. Version 2 is for guests that send OMCI with the base `0x30800000`. The four samples of the [example](../../openwrt/examples/descriptors.json) are from another session. Use the option below on its own when checking the inventory.

```sh
python3 -B openwrt/offline.py --omci-descriptors descriptors.json --json
```

Each request in the matrix has four consecutive records. The first two show the reception of the request and the transmission of the response. The other two show the repetition. Compare the last position of each ring with the return to position zero. The [decoder](../../openwrt/gpon/descriptor_history.py) checks the frame length and control words against the expected sequence. Queue 4 and the query command come from the driver's transmission plan. The test does not yet determine the port, the control fields or the FCS handling on the physical revision.

The file does not demonstrate acceptance by the OLT or the validity of the board's inventory. For a future bench comparison, keep the source and version separate and discard private attribute values.

### GPON-12, 15, 20 and 21 · Loss of signal and recovery

The [guest observer](../../tests/vm/guest_signal.h) uses the readings already made by the driver. It records the simulated alarm, the acknowledgment of the PON interrupt with the LAN one still pending, the two deltas, the TX inhibition, the cut, the stop and the restart request. It then records O2, O3, O4, O5 and the return of service. The five superframe samples use the read instant in the guest. The restart request does not measure the return of light.

To save another run, add `--signal signal.json --traffic traffic.json --recoveries recoveries.zip` to the `test_vm.py` call or to the reprocessing of a console that contains `opttrace=v1`. Keep the three files from the same run. The [checker](../../openwrt/gpon/signal_history.py) cross-checks the sessions and times against the two associated files and accepts `--console` to also compare the original events. The [recovery ZIP](../../tests/data/recoveries.zip) of the traffic example belongs to another round.

```sh
python3 -B openwrt/gpon/signal_history.py tests/data/signal.json \
  --traffic tests/data/signal-traffic.json --qemu-series tests/data/signal-recoveries.zip
python3 -B openwrt/gpon/optical_series.py openwrt/examples/onu-series.json \
  openwrt/examples/meter-series.json --signal tests/data/signal.json
```

The second command compares [ONU readings](../../openwrt/examples/onu-series.json) with [instrument windows](../../openwrt/examples/meter-series.json). The power levels, return reference, windows and limits are fictitious. The QEMU times only give context to this example. Do not use these values as a board specification.

- Identify a single round with local labels without personal data. Record revision, transceiver, calibration, OLT, instrument, measurement point and return procedure. The identification by itself does not attest to the bench's qualification.
- In both files, use the same CRC, source, order, phase and increasing burst identifier. From 2 to 64 pairs are accepted, with readings before and after. On resumption, session and generation advance by one. For independent data, use a null `signal_sha256` and omit `--signal`. Only a simulation may use the QEMU record.
- All instants are monotonic in ns. Add `offset_ns` to the instrument clock to express it on the ONU scale. The declared uncertainty must also cover the error of this adjustment in the round. The entire reading, including the uncertainty, must fit within the narrowest window guaranteed by the instrument. Windows of the same direction cannot overlap or reach the interruption.
- Record power levels in dBm and uncertainties and tolerances in dB as decimal strings. The absolute deviation plus the instrument uncertainty must fit within the tolerance supplied for each direction. The LOS delay uses the smallest and largest possible intervals. The loss and return limits are independent.
- Use `null` for an unknown measurement. The comparator returns code 0 when the values are consistent, 1 with open items and 2 if the files are invalid or incompatible. Even with code 0, the program does not run a physical test or authorize transmission.

## GPON-25 to 29 · Network and recording of results

To review the data already measured in QEMU, use `python3 -B openwrt/offline.py --traffic openwrt/examples/traffic.json --qemu-series tests/data/recoveries.zip`. The [measurement guide](BENCH-GUIDE.md#traffic-and-recovery-on-qemu) explains what goes into each interval. In the physical test, keep the cable reference and the agreed limits per direction in a record of their own. No virtual machine time constitutes an acceptance limit.

For a new run, use the [QEMU export](../../openwrt/README.md) with `--endpoints endpoints.txt --traffic traffic.json --recoveries recoveries.zip`. Check the set with `python3 -B openwrt/gpon/tcp_history.py endpoints.txt --traffic traffic.json --qemu-series recoveries.zip`. The three files must come from the same run. The `v1` format contains the interface counters. `v2` also records the queried routes and the rejected alternative routes. `v3` cross-checks the reception counters after resumption against the ZIP and requires one late discard in each of the four failures. `v4` of the interfaces file also includes the 12 UDP exchanges over the LAN. The version of the interfaces file is independent of the version of the recovery records in the ZIP.

The comparison uses the differences in the base interface counters during each round. Upstream, check TX of `pon0`, RX of `ufwan0` and completed descriptors. Downstream, check TX of `ufwan0`, RX of `pon0` and admitted frames. A new error or discard invalidates the round. The total includes control traffic. For useful throughput, see the application bytes and times in the JSON.

### GPON-25 · Separate TCP load, retransmissions and control

In the `endpoints=v5` format, the [collector](../../openwrt/gpon/uf_tcp_stats.h) measures the same connection of each round at both ends. There are three `TCP_INFO` readings, one after opening, another after the sequential transfers and another after the simultaneous send. The collector waits until both sockets have no data in the send queue and no unacknowledged segments. The readings precede the closing of the connection.

To view the recorded round, run at the project root.

```sh
python3 -B openwrt/gpon/tcp_history.py tests/data/tcp-endpoints.log \
  --traffic tests/data/tcp-traffic.json \
  --qemu-series tests/data/tcp-recoveries.zip --csv
```

The output reproduces the table of 44 measurements. Omit `--csv` to include the source, the CRC32 and the simulation indication in JSON. For a new capture, use the trio of files from the same test. Formats v1 to v4 do not have these counters and the command rejects them.

| Table columns | Interpretation |
| --- | --- |
| Round, session, revision, generation, interface and index | Correlate the connection with the service. The binding reading before and after must be the same. |
| Start and end of collection | Interval in nanoseconds on the guest's monotonic clock. Includes the wait for acknowledgments. The second window also contains UDP tests, which are not counted in the TCP counters. |
| Load duration and useful rate | The application time covers each sequential transfer or the shared simultaneous load window. The calculation uses useful bytes multiplied by 8,000,000 and divided by the duration in ns. The output in kbit/s drops the final fraction. |
| Sent, acknowledged, received and retransmitted | Subtract the retransmitted bytes from the sent bytes. The result must match the useful bytes acknowledged by the sender and received at the destination. |
| Segments | The data segments include repetitions. The difference from the total indicates the segments without data. The comparison requires the same number of segments at both ends and no aggregation. |

The DMA comparison also reserves room for the MTU, echo, simultaneous send and DNS datagrams. The connection opening, ARP and other frames may raise this total. For the bench, separately confirm the MTU, segmentation, aggregation and the scope of the board's counters before comparing with the link times and goals.

### GPON-26 · Wait for the first authorization before requesting IPv4

Use the RAM candidate in the virtual environment, with the fiber disconnected. In LuCI, open **Internet on the ONU** before the first authorization and choose **Wait for O5 and start DHCP**. On the command line, the equivalent option is `uf-ipoe await auto`. Use automatic selection only if there is a single service. For a known delivery, replace `auto` with `untagged` or with the VLAN number confirmed by the carrier. The test VLANs are fictitious.

1. Check for `ipoe=pending` in `/tmp/uf-ipoe/state`. During the wait, the client keeps the original network configuration and does not send DHCP. To cancel from the panel, use **Stop DHCP and cancel the wait**.
2. Simulate O5 and service provisioning. The client waits for the encryption indication and two identical readings at least one second apart. `uf-lease status` lets you check the authorization, the protection and the interfaces. An ambiguous authorization in automatic mode ends the wait.
3. Check the transition to `mode=watch` and `phase=active`. Validate the path to the gateway, DNS and test server through the correct interface. Withdraw the authorization and check that IPv4 is removed before simulating a new generation.

The tests `bash tests/run.sh --candidate --ipoe` and `python3 -B tests/vm/test_vm.py --ipoe --native-tools` exercise the wait with a virtual provider. The physical registration and the carrier's service are still pending.

### GPON-26 · Local check of IPv4 routes

[uf-route](../../openwrt/gpon/uf-route.c) is a separate MIPS executable, produced in `work/uf-wifi-build/uf-route`. The RAM image remains unchanged. The examples below show the virtual lab's inputs. The two commands correspond to different moments of the grant.

```sh
uf-route active pon0.600 198.51.100.101 198.51.100.2 198.51.100.2 198.18.0.53
uf-route withdrawn 198.51.100.2 198.18.0.53
```

* In `active` mode, provide the interface, IPv4 source, directly connected peer, DNS next hop and resolver. Use `-` in place of the next hop if the resolver is also directly connected. The name must be `pon0` or a PON VLAN.
* In `withdrawn` mode, the kernel must report that there is no route to either the peer or the DNS. A route through management, a read error and a change during collection prevent confirmation. The exit code is 0 for the confirmed condition, 1 for a mismatch or inconclusive reading and 2 for invalid arguments.
* The [reader](../../openwrt/gpon/uf_ipv4_route.h) asks the kernel for the IPv4 output chosen for each destination, without imposing a source or interface. It checks both destinations in direct and reverse order, without sending test packets or changing routes. The query covers the test's main table profile. Networks with multiple tables, per-application rules, marking or tunnels require analysis of the real profile.
* On the bench, correlate the results with the generation, the lease, the freshly queried DNS and the interface on which the response arrived. Check management and LuCI isolation separately. The route query by itself does not prove filtering, return traffic or access to the service.

### GPON-26 · HTTPS access over the virtual LAN

Run from the root with the three files of a new capture. All of them must belong to the same run.

```sh
python3 -B openwrt/gpon/tcp_history.py endpoints.txt \
  --traffic traffic.json --qemu-series recoveries.zip
```

The `endpoints=v6` format retains the TCP rounds and requires the check of 120 synthetic frames in the [management filter](../../openwrt/gpon/rtl9607c_management.h). On the virtual PON, the filter rejects IPv4 and ARP with a source or destination in the management network 192.168.58.0/24. It depends on an exclusive subnet. It does not cover IPv6, encapsulations or the physical switch configuration. The [change](../../openwrt/gpon/onu-management.patch) is compiled for the test module and the separate MIPS object. The passive image remains without this change.

The [client](../../tests/vm/guest_https.h) queries the LuCI static page over the LAN before, during and after each of the four interruptions. The VM uses a temporary certificate for `uf-wifi-ram` and a direct connection to 192.168.58.1. The check includes the identity by name, HTTP code 200 and the file content. There is no login, CGI or DNS resolution of the test name. The first attempt using the IPv4 identity failed. The image's MIPS generator produced a 16-byte address field for IPv4. Fixing and verifying the image's IP certificate before acceptance is still pending.

### GPON-26 · Diagnosis of DHCPv4 renewal in QEMU

The [checker](../../tests/vm/test_vm.py) compares the MIPS client with the simulated server in the 32-second lease. The expected record in captures with `sidgate=v2` begins at `Lease bound` and ends at `Lease deconfigured`. The other leases fall outside this interval.

* In the first renewal, check the direct request, the new lease of the same address by the same server and `Lease renewed`. If the client reports loss before that, record the number of direct and broadcast requests. This failure prevents passing the test.
* In the second renewal, the server deliberately stops responding. Check the sequence of direct and broadcast requests, the loss declared by the client and the withdrawal of the address. The sum and order must match the server's observation and the `Lease timing` deadlines.
* If there is a mismatch, preserve the run's header and console together. The next measurement must distinguish the server's sending of the response, its arrival at the client interface and the client's processing. The current record does not locate a loss between these points.

### GPON-27 · Delivery on the shared ring

In the [virtual ring](../../tests/vm/guest_ingress.h) test, a frame from the old generation becomes ready after the withdrawal and awaits publication of the new binding. During the interruption and on resumption, the routine must forward two LAN frames to the Ethernet path. The checker compares the RX counters in the three phases and checks the absence of new admission before the load. The [LAN test](../../tests/vm/ip.c) uses an Ethernet pair in another network namespace. It repeats the exchange before, during and after each failure with eight datagrams per direction. Check the phase sequence, the counts, the times and the received content. Input uses the shared ring. The return uses the test's virtual link. The samples cover the observed instants. On the bench, the times and counters of the client connected to the LAN port must demonstrate physical continuity.

| Item | Conditions to agree on before the test | What to keep |
| --- | --- | --- |
| 25 | Authorized traffic pair, VLAN or native service, direction, protocol, quantity, duration, sizes, loss, latency and throughput goals | Ethernet reference under the same conditions, counters from both ends, percentiles and useful throughput. Keep virtual results separate. |
| 26 | Access method, configuration source, IP family, expected route and resolver | Interface, address type without customer data, lease change, selected route and DNS response. Check local and external access separately. |
| 27 | Separate tests of loss of signal, power, saturation, service change, isolation and expired deadline | Instants of failure, block and return, per-session traffic marker, DMA balances and remaining addresses. Use v4 records only for the same VLAN 600 interface with IPv4 in the same boot. A real power cut requires separate records. |
| 28 | Confirm whether the radio is part of the delivery, mode, channel, distance, test pair and a single DHCP source | Result with cable and with radio, loss, throughput and management isolation. The AP's virtual interface does not measure RF. |
| 29 | Associate each attempt with the backlog ID, date, version and environment | Use the [attempt record](../planning/BACKLOG.md#record) and check the copy of [ATTEMPTS.csv](../planning/ATTEMPTS.csv) with `--attempts`. Consult the matrix by version and environment or generate another with `--matrix`. Mark failure, open item or justified waiver. Only update acceptance when there is corresponding evidence. |

### GPON-28 · Scope decision and Wi-Fi client record

Use the [local checker](../../openwrt/wifi_record.py) with the available RAM image. The commands below only read files and print JSON. The [example](../../openwrt/examples/wifi.json) is fictitious.

```sh
python3 -B openwrt/wifi_record.py --model
python3 -B openwrt/wifi_record.py --model ap wds
python3 -B openwrt/wifi_record.py --record openwrt/examples/wifi.json
```

The first template leaves `modes` as `null` until there is a decision. If the delivery waives Wi-Fi because it uses only Ethernet or an external radio, fill in `modes` and `trials` with `[]` and use `ethernet_only` or `external_radio` in `waiver`. For another justification, document the decision in the GPON-28 item. To test only one mode, pass `--model ap` or `--model wds`. Keep a local copy and check it with `--record`. Do not include SSID, keys, client names or addresses.

Record each mode separately, with the fiber disconnected, management isolated, local DHCP and HTTPS turned off and the same test station with no alternative route. The radio must start and end turned off. In AP mode, use only one active LAN for the test network. In the repeater, keep all LANs disconnected and check in each phase the WDS pair, the four addresses and the forwarding of the client through the bridge.

1. Record the initial phase without drop or return instants. Repeat the verifications after the link loss and return and after an interruption of the local AP.
2. Use the same monotonic clock in milliseconds throughout each mode. Record the drop, the return and the confirmations of association, valid external lease and bidirectional traffic. Even if the association or address was kept, use the time of the new confirmation. Verify a single DHCP source and DNS in each phase.
3. Count test packets sent and received without duplicates, per phase and per direction. Upstream starts at the client. The checker calculates the losses and requires delivery in both directions. Compare the losses with the test goals. The resumption interval begins at the return of the link or the AP and ends at the traffic confirmation. Leave `resume_limit_ms` as `null` if there is no agreed goal.

The `physical_trial` output field remains false. The check validates the consistency of the record and leaves the over-the-radio proof to the bench.
