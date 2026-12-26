# GPON-01 to 12 · Board and transceiver

## GPON-01 to 07 · Reference, console and LAN

| Item | What to record in each attempt | How to recognize a mismatch |
| --- | --- | --- |
| 01 | `sb` and `fuser` tools, identification of the adapter without a serial number, read and write permissions, result of the busy query | Without permission, the busy query does not confirm availability. The terminal requires the CP2102 to match the selector given and the destination to remain the same after the query. Distinguish busy port, missing tool and inconclusive result. The [local test](../../tests/tools/test_boot.py) replaces the port and the queries with simulations. |
| 02 | [Separate lines for U-Boot and Linux](CONSOLE.md#console-with-character-filter), rate, format, flow control, recognized prompt, presence of `[RX error]` and time of the first failure | The reference configuration of the [terminal](../../scripts/console.py) is 115200 8N1. A receive error invalidates the affected section. Preserve only the description of the phase. |
| 03 | CRC32, SHA-256 and size of the file, `SHA256SUMS` of the build, transfer result and name of the image that started | The [installer](../../openwrt/bank.py) compares every block of the bank before it selects it. A test between processes does not confirm the start. |
| 04 | Model and revision, kernel, DTB, GPIOs of the laser, I²C bus, radio, flash windows, state of the bridge and of port 5 | The [DTB verification](../../openwrt/verify.py) checks the file, and [fiber_bank.py](../../openwrt/fiber_bank.py) the pins, the bus and the flash windows of this image. The state on the board still needs to be compared. |
| 05 | Result of the calibration check, lane mode, reset and selectors, three times on the console | Use `uf-gpon optics`, `init-check` and `clock-check`. A reading that changes between the three leaves the comparison pending. |
| 06 | One row per connector, learned port, speed and duplex, counters on both sides, GMAC result before and after, responses, throughput and recovery | Keep the same equipment, cable, protocol, size and duration. Check the four per-direction references with `--lan-matrix`. The [LAN example](../../openwrt/examples/lan.json) uses fictitious mapping and targets. The three local pings do not measure throughput. |
| 07 | Version, saved settings, VLANs, panel, port and responses before an installation, after it and after a power cut | Install the image, restart, and return to bank 0 once with `--remove`. Preserve the initial state and stop if there is a difference. |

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

The [optional adapter](../../openwrt/gpon/rtl8290_status.c) receives the channel from the device tree. Linux adapter numbering can vary. The reservation requires the channel to belong to the switch's own master and address `0x55` to be free. The code does not scan the bus. Only the fiber image turns the first master on.

- **Before enabling the master in a future version** — Compare pins, power, electrical levels, address and effects of each read with the schematic and the transceiver revision. The bus driver selected in the project enables the clock and changes a timing field during initialization. The master needs to complete initialization before the reservation.
- **Route and frequency** — The code verifies master `0xb4`, SCL0, SDA0, group `i2c0` and the absence of another active master. Check the reference frequency and the channel frequency by measurement. The test rejects fractional division and values that do not fit in the divider's ten bits. The frequencies in the virtual test are fictitious.
- **Lifecycle** — Reserve the client before associating it with the controller. After shutdown, confirm the withdrawal of the controller and only then undo the binding, release the client and finalize the adapter. Withdrawing the client does not confirm the power cut.
- **Local test** — The [route test](../../tests/driver/test_status_route.c) checks properties and clock. The [virtual bus](../../tests/vm/guest_status_bus.h) checks conflicts and retention of references. Physical validation still requires signals from the independent instrument.

### Transceiver failure matrix

Use `python3 -B openwrt/offline.py --protection openwrt/examples/protection.json --json` to check the [fictitious example](../../openwrt/examples/protection.json) of 73 events. Compare the documented limits with `settle_us`, `startup_timeout_ms` and `shutdown_timeout_us`. The numbers in the example are fictitious. The [guide](OFFLINE-CHECKS.md#tx-block-and-power-records) describes the seven attempts and the calculation with the uncertainty of each instant.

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

The [board interface](../../openwrt/gpon/rtl9607c_controller.h) still requires physical integration. The three optional GPIO deadlines can be checked in a copy of the example with the [return procedure](OFFLINE-CHECKS.md#power-feedback-deadlines). The [measurements](../../openwrt/measurements.py) test uses RX and TX power, reference, uncertainty, attenuation and LOS at three moments. The limits in the example are fictitious. The method must discriminate TX bursts and record the reference and calibration of the instruments.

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
