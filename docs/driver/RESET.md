# Reset writer

The optional [lane adapter](../../openwrt/gpon/rtl9607c_lane.c) connects the controller's independent supply and inhibit feedback to the [writer's guard](../../openwrt/gpon/reset_writer.h). Its callers are the diskless guest and the [line owner](../../openwrt/gpon/rtl9607c_uplink.c). Under RTNL it copies the owner's hooks and original deadlines. Each wait receives the earliest of the current phase cutoff, the reset budget and the controller's original startup deadline. The controller checks supply and TX inhibition before and after each successful observation or hook. An observation must carry a CLOCK_BOOTTIME timestamp from within that call. The guard includes the final feedback time in the cutoff. A changed startup deadline, failed interlock or stale sample stops the attempt. The adapter requires a completed reset in O2. The controller still checks the profile, isolation, DMA and line before beginning an epoch.

The [PC and MIPS test](../../tests/driver/test_lane.c) exercises the adapter, the controller's supply check and the real writer with a RAM regmap. Each build rejects ten faults at each of 28 observations and four faults at each of six hook calls. With the burst gate held and no lock evidence, it repeats the same faults at 26 observations and six hook calls. The tests check the effect of retrying the stopped transaction, the limit passed to each hook and all 16 MAC state codes. In the Linux guest, seven faults are injected at each of four points, after the clock update, assertion, release and final GTC read. The guest checks the recorded clock and reset effects and rejects a separate O1 result. The [replay check](../../tests/vm/test_vm.py) requires a single ordered `laneguard=v1` summary.

The diskless [guest](../../tests/vm/guest_lane.h) runs the writer on a separate memory-backed Linux regmap during `prepare_lane`. It checks power feedback, reference and lock, the clock update and both MAC reset writes. It injects a lost supply acknowledgement, failed readback, reference loss, failure at each write and missing lock after a positive poll. It also tests the two IRQ preconditions and a lost shutdown acknowledgement followed by a rejected attachment. It expires each of the five phase deadlines independently, including a deadline with reset asserted. The virtual controller must cut power, withhold the epoch and refuse a second start on the same attachment.

The [writer](../../openwrt/gpon/reset_writer.c) implements the 125 MHz override release and the MAC reset with Linux regmap calls. The [build](../../openwrt/build.sh) compiles the source against the pinned MIPS kernel headers as a separate object. It also compiles the lane adapter separately and rejects a kernel without the laser that contains `uf_lane_prepare`, `uf_init_mac`, `uf_clock_handoff` or `uf_reset_mac`. There is no register editor, boot hook or ubus reset method.

All readers using [uf_word](../../openwrt/gpon/rtl9607c_gpon.h) require a zero return and a fresh word. Each read starts with the invalid all-ones sentinel. The caller receives a value only after a successful check. The [host and MIPS tests](../../tests/driver/test_core.c) inject empty reads and positive return codes at all 75 positions across three sequences, including the last read of the assignment check.

The [memory test](../../tests/driver/test_reset.c) compiles the **same writer** with a [memory-backed regmap](../../tests/driver/test_regmap.h). It starts at the observed `RST_DONE=0`, `SOFT_RST=0` combination. The test supplies simulated lane preparation, wait and finish callbacks. It simulates an off lane followed by GPON selection, a positive observation on the second poll, a separately confirmed lane lock, clock override release and MAC reset completion. The controller verifies mode before entering the poll, during the poll, before reset and after downstream decoding. It returns a sample only after the final interlock check succeeds.

The [UF-WIFI line owner](../../openwrt/gpon/rtl9607c_uplink.c) provides the lane callbacks for the fiber image. The memory test never writes the shared switch reset, analog configuration, transmitter pins or I²C bus. The simulated lane flag is a control-flow input and cannot establish clock lock.

## Startup with the burst gate held

The board starts with the burst override selected and its value 0. On 23 December 2026 a test on the board completed the MAC reset in that state. The writer now accepts it and follows the same register sequence.

- It keeps the 125 MHz override selected. The only updates it makes are setting and clearing `SOFT_RST`.
- `RST_DONE` can rise on entry to GPON mode or remain set in OFF mode after an earlier attempt. The reset request must clear it, and a new completion must follow.
- Lane lock is not required for the MAC reset. The writer records this waiver itself and rejects an observer that supplies it. The [receiver check](../../openwrt/gpon/rtl9607c_receiver.c) still requires reference and lock before an epoch.
- Both output enables must be clear. Any change to the transmitter fields or the clock word stops the attempt.

A selected override with value 1 is always refused. With the override off, the lock requirement and clock handoff described below still apply. Isolation, transmitter inhibition and a verified reference are required in both cases.

### Starting again after an earlier completion

The [board trace](../bench/RESULTS.md#pon-mac-and-retry-trace-503fc938) recorded `0x100` in GPON_RESET after the lane returned to OFF. The [register fields](https://github.com/jf-xf/BPI-RT2/blob/74fcf31586353515e1f41eaa1dadc6d0b6405af6/rtk_openwrt/target/linux/realtek_bb/files-5.10/drivers/net/ethernet/realtek/rtl86900/sdk/src/hal/chipdef/rtl9607c/rtk_rtl9607c_regField_list.c#L41989-L42018) distinguish reset completion (bit 8) from the reset request (bit 0).

When the word remains `0x100`, the owner checks for an unresolved reset write, confirms TX inhibition, reads OFF mode and the running forced clock, then checks the burst override and both output enables with two scans. It reads the reset word and TX inhibition again. Closing the line still requires the separate shutdown checks for the pins and optical chip.

At the start of a new transaction, an existing completion is admissible only with OFF mode and the burst gate held. The [writer](../../openwrt/gpon/reset_writer.c) requires a fresh assertion, two confirmations that DONE cleared, release, and completion under the original deadlines. The [held reset test](../../tests/driver/test_held.c) checks a stale completion, a missing new completion, an active reset request and missing gate feedback.

The [RAM validation](../bench/RESULTS.md#pon-mac-and-retry-validation-c8465488) on the UF-WIFI observed both a fresh reset and a retry with a previous completion still set. The owner closed the line without a power cycle. The [board-state test](../../tests/driver/test_held.c) covers this sequence with the real writer and a RAM regmap. The self-test in the image predates it. `UF_PACKAGED_TEST` in [build_reset.sh](../../openwrt/gpon/build_reset.sh) keeps that binary unchanged.

## Run the tests

1. Run `bash tests/run.sh` on the host to exercise the sequence and failure cases without a board.
2. Build the image and run the [MIPS suite](../develop/EMULATION.md#optional-mips-emulation). It runs the packaged `uf-gpon test-reset` command with both synthetic driver files absent, then checks the status service separately.
3. On the console, with the fiber disconnected, use `uf-gpon test-reset`. Expect a zero exit status and the three messages `UF RESET SIM ONLY`, `UF INIT SIM ONLY` and `UF SIM ONLY`. In the simulation output, `lane=2` counts polls on lane 0. A failure terminates the test. No extra arguments are accepted.

## What the writer checks

| Stage | Pass condition | Failure handling |
| --- | --- | --- |
| Preparation | Expected model and MAC revision, isolation, transmitter inhibition, verified clock, mode and lane observations, monotonic time within deadline | Stop before writing if a prerequisite is missing |
| Lane preparation | Start from off or GPON. Confirm GPON selection, observe the poll flag before the last attempt and run the completion hook | Refuse takeover of other lane modes, failed hooks, mode drift and late responses before touching the MAC reset bit |
| Assertion | Only the software reset bit changes. Readback confirms assertion and cleared completion | Reject active reset requests, lost writes and failure to clear the previous completion |
| Release | The same bit clears. Subsequent reads show reset released | Stop on a failed transaction, contradictory readback or lost interlock |
| Completion | A fresh completion arrives within the poll and time limits | Reject all-ones responses, backward time, read errors and timeout |
| Downstream | The decoder reports a coherent synthetic state, loss inputs and superframe counter | The test fails if the decoder reads downstream data before readiness |

When the 125 MHz override is selected and its value is high, the writer clears the selector with one masked update. It leaves the value bit and all other bits intact. If the selector is already clear, the controller skips this update. A stopped clock, a forced low value, an unstable word or missing independent evidence prevents the handoff.

Before lane preparation the controller records a paired transmitter baseline and rejects a selected burst override unless its value is 0 and both output enables are clear. Every subsequent guard check compares the same 22 bits against that baseline. The controller checks the entire 125 MHz control word twice before and after the handoff. It repeats the comparison at every subsequent guard check, including the interval between reset assertion and release and the final downstream read. A changed field stops the transaction and withholds the result. Independent evidence of transmitter inhibition and clock lock is still mandatory.

The [owner](../../openwrt/gpon/reset_writer.h) supplies five nonzero absolute deadlines in order, using the same monotonic time base as the overall deadline. They cover lane selection, polling, clock handoff through assertion, release, and completion. The earlier of the current cutoff and the overall deadline applies, including to each wait callback. Repeated polls never restart the clock. A completion bit already present in the first verified release sample counts once.

All three updates require a positive change indication from `regmap_update_bits_check` as well as a valid readback. Two additional observations of the asserted state bracket a fresh pair of lane mode reads before release. Missing read output and unexpected positive bus results stop the attempt. This tests the contract of the memory backend. The physical bus and timing still need independent validation.

The two masked MAC reset updates remain separate from the clock transaction. [Transaction state](../../openwrt/gpon/reset_writer.h) tracks clock and MAC changes independently if the bus loses an acknowledgement. The writer never retries or performs an unconditional cleanup write. A failure after assertion could leave a physical MAC in reset. A real binding needs exclusive switch ownership, continuously verified interlocks, a validated timing policy and a recovery procedure for that case.

The [state machine](../../openwrt/gpon/reset_flow.h) checks the input reference throughout the transaction. After a positive lane poll it requires a separate lock observation before the finish callback and at every subsequent check through result delivery. The test supplies no lock at startup. Losing lock after a successful poll stops the transaction even when the reference remains valid. Only the memory test supplies synthetic evidence.

The controller stops at SerDes poll 1,000 even on a first positive reading. The separate MAC loop accepts completion on its last allowed sample. The tests cover 39 missing-condition cases, 35 out-of-order cases, reference or transmitter interlock loss, lane lock loss and deadline expiry, including immediately before accepting completion. The suite injects changes to all 32 clock bits and 22 transmitter bits throughout the simulated transaction. It checks that no later update runs after a detected change or a lost acknowledgement. Synthetic ticks do not define a hardware delay.

## Remaining bench work

The six earlier [digital samples](../bench/RESULTS.md#clock-and-transmitter-readings) and the three samples on the [native ONU build](../bench/RESULTS.md#native-onu-identity) show lane 0 off, with both MAC reset flags clear. The two GPIO routes were clear even though both bank data bits were high. Both the 125 MHz override and burst override were selected. The monitor has no validated GPON PLL lock indication. Keep the subscriber fiber on the provider modem. Before connecting the initialization code to hardware, establish the following on a suitable bench.

1. Verify the revision-specific transmitter power and disable circuit. Independently confirm transmitter inhibition throughout startup. An unplugged fiber and reserved GPIOs cannot establish this.
2. Validate the reference clock, lane preparation, timing and shared switch dependencies. Establish how to recover safely from an interrupted reset. The mode selector alone cannot confirm any of these.
3. With independent checks in place, verify the selected mode, observed reset transition and subsequent stable downstream readings. Compare copper links and errors with the pre-test baseline.

Optical synchronization, registration, OMCI provisioning and GEM forwarding require separate validation on an isolated optical bench with a test OLT. The memory test does not implement those services.
