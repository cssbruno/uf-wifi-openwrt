# Read-only RTL9607C GPON monitor

The [Linux driver](rtl9607c_gpon.c) adds six on-demand debugfs queries to the [RTL960x DSA switch driver](dsa.patch). It uses the existing switch regmap. The [decoder](rtl9607c_gpon.h) accepts only the expected chip revision and a fixed set of fields. It has no write method, arbitrary register input or periodic polling loop.

The [device tree](../uf-wifi.dts) selects read-only monitoring and keeps port 5 out of the Ethernet bridge. The [kernel patch](linux.patch) checks the reserved GPIO mask and removes generic register dumps and manual pin selection. GPIO reservations do not establish the voltage or physical state of the optical transmitter. Keep the fiber disconnected.

## Reading the output

Use the verified RAM console with the fiber disconnected and Wi-Fi off. The driver reads only on request. It rejects all-ones bus responses before applying any bit masks, including on the verification reads. The largest counter value with the reserved bits clear remains valid.

| Board command | Result |
| --- | --- |
| `uf-gpon diagnose` | Human-readable MAC, port 5 and reset summary. Downstream fields appear only after a coherent, ready reading |
| `uf-gpon snapshot` | One JSON sample using the same decoder as the local service |
| `uf-gpon ports` | Raw port masks from the driver |
| `uf-gpon status` | Raw MAC and reset fields from the driver |
| `uf-gpon init-check` | Read lane 0 mode and reset flags from the board. This never starts or resets the MAC |
| `uf-gpon pin-check` | Read GPIO routing, direction and data for pins 2 and 4 only |
| `uf-gpon clock-check` | Read 125 MHz, 155 MHz, GMII and interface clock controls, resets and burst inversion |
| `uf-gpon tx-check` | Read digital transmitter disable, burst enable and signal-detect override configuration |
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
| `tx_control` | `txdis_oe` and `ben_oe` are output-enable fields. `txdis_inv`, `ben_inv` and `txsd_inv` are inversion controls, with `ben_inv` reporting `CFG_FRC_BEN_INV`. The two-bit `txdis_force` and `txsd_force` fields configure overrides for TX disable and optical signal detect. None measures emitted optical power |

The [GPIO patch](linux.patch) uses the existing bank reader for direction and data only. It checks that pins 2 and 4 are reserved and rejects inconsistent samples. The switch queries check the chip revision, lane and reset before and after each group. They reject a reset in progress, an unexpected lane assignment or an all-ones bus response. The three additional SerDes words are limited to `WSDS_DIG_00`, `WSDS_DIG_1D` and `WSDS_DIG_18`. The analog page, indirect commands and PON network processor registers remain excluded.

An unclaimed pin can retain bootloader settings. The [Linux GPIO documentation](https://docs.kernel.org/driver-api/gpio/intro.html) explains why the signal may be inverted between a GPIO controller and the device. A zero in the data field cannot by itself establish whether the transmitter is disabled.

### Compare the hardware across a simulation

```sh
python3 -B openwrt/gpon/controls.py --observe-simulation --save
```

This command includes the digital checks. The host records three samples, skips the test if the baseline is unstable, runs the pinned CPU-only test and records three more. It requires all parsed settings and controller readings to match. A mismatch returns status 1. A successful comparison still returns status 2 because the three physical conditions remain unverified. Samples can miss transitions between reads. Never treat this comparison as continuous monitoring of optical output.

### Three-sample check from the host

[guarded.py](guarded.py) verifies the image and running board before reading three samples. The [serial helper](serial_test.py) checks for changes in the reset bits, state code, raw loss inputs, polarity, enables and filter settings. For short captures it computes adjacent superframe differences modulo 2³⁰, accounting for counter wrap. A jump of half the range or more is ambiguous. Intermittent advances, ambiguous jumps and changing signal fields return status 2. A stationary counter alone can still accompany a complete reset reading. None of these patterns proves traffic.

The [ubus service](ufiber.uc) ships in the same RAM image. It starts only on request and publishes `ufiber.status` locally without a network listener or ONU identifier. Use `--ubus load` once to verify its checksum, start it and compare its response to the last direct reading. Use `--ubus check` if it is already running. No service code is copied over the serial connection.

The [bench readings](../BENCH.md) showed `RST_DONE=0` and `SOFT_RST=0`. No software reset was requested and completion was unconfirmed. The reader stopped before accessing downstream optical fields. The cause remains unknown.

## Initialization research

The [register map check](check_map.py), [startup analysis](check_init.py) and [optical module check](check_europa.py) inspect local files without executing vendor binaries. The original investigation used firmware 4.11.1 and two identical 4.0.4 slots from a private backup. The duplicate slots count as one observation. None of these external files are needed for the build.

- The factory control flow selects PON mode before initializing the MAC. An error path skips MAC initialization. On both releases the checker matches the array descriptor, lane index 0, field width, off and GPON selections, field write calls, delay slots and shared failure branch in both preparation paths.
- Two SerDes preparation paths reference switch and SerDes reset fields. The code includes two 10 ms waits and a poll at 200 µs intervals for up to 1,000 attempts. The electrical role of `FEP_V2ANALOG` remains unverified.
- In both versions, both SerDes paths increment the counter in the branch delay slot. A first positive poll at 1–999 clears the [125 MHz override selector](https://github.com/jameywine/realtek-registers/blob/8da7fc70581e0d0be1adb1dde863e67c0b48692d/regfieldlist-rtl9607c.csv#L1315) (`force125`, bit 4). A first positive on poll 1,000 skips this operation, as does exhausting the loop with zero readings. The [offline checker](check_init.py) verifies the field descriptor, zero argument, read-error branch and shared continuation. An already clear selector cannot establish whether this branch ran or the clock locked.
- In both lane helpers the early, late and exhausted cases reach the same [PON_INBW_LBOUND](https://github.com/jameywine/realtek-registers/blob/8da7fc70581e0d0be1adb1dde863e67c0b48692d/regfieldlist-rtl9607c.csv#L7238) field operation. The factory helper returns the result of that last call. An exhausted poll can therefore produce a success return even though the 125 MHz selector was never cleared. A failed register read or a failed selector change follows a separate error path. The checker verifies both MIPS delay slots and the common return sequence.
- Both factory paths reference burst and TX disable delay settings between the off and GPON selections. They reference the transmit and receive interface reset fields and burst output enable after selecting GPON. The checker compares the register and field descriptors, calls and GPIO bank mapping.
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

The controller compares the complete clock word twice before the change and twice again after it, after the finish callback, after reset and after downstream decoding. It withholds the result on any mismatch. The two masked MAC reset updates remain separate from the clock transaction. [Transaction state](reset_writer.h) tracks clock and MAC changes independently if the bus loses an acknowledgement. The writer never retries or performs an unconditional cleanup write. A failure after assertion could leave a physical MAC in reset. A real binding needs exclusive switch ownership, continuously verified interlocks, a validated timing policy and a recovery procedure for that case.

The [state machine](reset_flow.h) checks the input reference throughout the transaction. After a positive lane poll it requires a separate lock observation before the finish callback and at every subsequent check through result delivery. The test supplies no lock at startup. Losing lock after a successful poll stops the transaction even when the reference remains valid. Only the RAM test supplies synthetic evidence.

The controller stops at SerDes poll 1,000 even on a first positive reading. The separate MAC loop accepts completion on its last allowed sample. The tests cover 39 missing-condition cases, 35 out-of-order cases, reference or transmitter interlock loss, lane lock loss and deadline expiry, including immediately before accepting completion. The suite changes each of 32 clock bits at nine read positions, exercises a lost acknowledgement and verifies that a failed update is never retried. Synthetic ticks do not define a hardware delay.

### Remaining bench work

All six [digital samples](../BENCH.md#clock-and-transmitter-readings) show lane 0 off, with both MAC reset flags clear. The two GPIO routes were clear even though both bank data bits were high. The 125 MHz override was selected and the clock-stop setting was clear. The monitor has no validated GPON PLL lock indication. Keep the subscriber fiber on the provider modem. Before connecting the initialization code to hardware, establish the following on a suitable bench.

1. Verify the revision-specific transmitter power and disable circuit. Independently confirm transmitter inhibition throughout startup. An unplugged fiber and reserved GPIOs cannot establish this.
2. Validate the reference clock, lane preparation, timing and shared switch dependencies. Establish how to recover safely from an interrupted reset. The mode selector alone cannot confirm any of these.
3. With independent checks in place, verify the selected mode, observed reset transition and subsequent stable downstream readings. Compare copper links and errors with the pre-test baseline.

Optical synchronization, registration, OMCI provisioning and GEM forwarding require separate validation on an isolated optical bench with a test OLT. The RAM test does not implement those services.

## References

The [RTL9607C register list](https://github.com/jameywine/realtek-registers/blob/main/reglist-rtl9607c.csv) and [field definitions](https://github.com/jameywine/realtek-registers/blob/main/regfieldlist-rtl9607c.csv) document the switch-relative layout. The [GPON version](https://jameywine.github.io/realtek-registers/RTL9607C/register/GPON_VERSION/), [loss-of-signal fields](https://jameywine.github.io/realtek-registers/RTL9607C/register/GPON_GTC_DS_LOS_CFG_STS/) and [superframe counter](https://jameywine.github.io/realtek-registers/RTL9607C/register/GPON_GTC_DS_SUPERFRAME_CNT/) describe the fields queried by the monitor. The [reference implementation for another RTL9607C board](https://github.com/BPI-SINOVOIP/BPI-RT2/blob/main/rtk_openwrt/target/linux/realtek_bb/files-5.10/drivers/net/ethernet/realtek/rtl86900/sdk/src/dal/rtl9607c/dal_rtl9607c_gpon.c#L534-L571) separates reset requests from completion checks. Board wiring is specific to each device.
