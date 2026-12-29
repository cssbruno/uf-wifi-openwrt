# Transceiver

The optional parts that read, calibrate and join the RTL8290.

## RTL8290 power-on checks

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
The router build can repeat a failed bus read up to four times with a
fresh guard check on each try. It never retries an inconsistent sample.
The owner's timing budget
must cover adapter timeouts and arbitration retries within a transaction.
The build checks the object imports and the fixed read command and sequence.
The passive UF-WIFI image leaves the masters disabled. The fiber image
reserves the status client on I²C0. The host tests use a synthetic status source. The
guest registers a virtual Linux I²C adapter and a dummy client. Its SMBus
callback rejects writes, other addresses, reordered commands and reads
while the IRQ route is open or the transport is running. It checks four
invalid bindings, contention during acquisition and each of the six
status passes, 24 invalid byte completions and four short stages.

Both readiness masks must match before and after staging. The [SDK readiness routine](https://github.com/cubieb/2PORTONT/blob/60dcf39dcc630eb72d2652ccdfebdbcff8a97f05/sdk/linux-2.6.x/drivers/net/rtl86900/sdk/src/module/europa_drv/rtl8290_api.c#L412-L445) tests STATUS_2 bits 7–5 for `110` and R1 bit 7 for `1`.
The [board trace](../bench/RESULTS.md#rtl8290-readiness-trace-cf8d590d) showed that loss of received light can change within one group.
The driver requires identical R1 bytes. It also requires identical STATUS_2 bytes except when the only change is RX_LOS (bit 2) and TX_DIS (bit 3) is asserted in both readings.
The [readiness test](../../tests/driver/test_ready.c) covers all 256 possible differences for each byte. Any other change returns `-EAGAIN`.
The receiver still checks signal and framing before registration. These startup checks do not measure optical output.

## Optional I²C0 status client

The [status owner](../../openwrt/gpon/rtl8290_status.c) is a separate MIPS object with
[an explicit board profile](../../openwrt/gpon/rtl8290_status.h). Only the fiber image
links it. It has no platform probe, automatic discovery or address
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

## Optional GPIO supply backend

[The supply backend](../../openwrt/gpon/rtl9607c_supply_gpio.h) accepts four distinct GPIO descriptors from a board owner with exclusive lifetime control. The two outputs request TX inhibition and supply power. Two separate inputs must report physical inhibition and supply state. The backend never requests lines by number, changes pin directions or releases TX. The owner must verify electrical independence, line assignments, polarities, timing and fail-safe behavior for the actual revision. Neither the archived script nor the virtual chip identifies this wiring.

1. Provide a zeroed `struct uf_supply_gpio` in the board context. Request already qualified descriptors, prove the assembly is off and inhibited, then call `uf_gpio_bind` under the owner's serialization. Pass each expected polarity explicitly. An absent, duplicate, wrongly directed, sleepable or polarity-mismatched line fails before any command. Preserve the descriptors and configuration through detach and all callbacks.
2. Use `uf_gpio_inhibited` in the calibration guard and `uf_gpio_powered` in the supply guard. The owner must resolve its context even at the initial off check, before the controller copies the optics operations. Do not use an output latch as input. Forward `power` to `uf_gpio_power` with the controller's absolute boot-time startup deadline. The controller must still call shutdown on any failure, including a write that changed the supply despite returning an error.
3. Call `uf_gpio_assert_inhibit` on hold and immediately on halt. The first command or feedback error stays latched for this binding, including when the halt callback has no return value. Shutdown still sends the cutoff request. The owner remains responsible for stopping DMA, gating the data path and maintaining the independent electrical interlock. Never recycle the binding after a failed shutdown.
4. Derive `rise_us`, `fall_us` and `poll_us` from measured limits. The first two bound the individual power callbacks. The third limits the requested wait between feedback checks. A sample reaching its deadline fails. The existing startup, settling, total shutdown and supervision checks also apply. Linux scheduling can delay the actual wait.

[The MIPS build](../../openwrt/build.sh) compiles a standalone object and checks its GPIO imports while excluding it from the monitor. [The shared tests](../../tests/driver/test_supply_gpio.c) use a synthetic clock and pins. [The guest](../../tests/vm/guest_gpio.h) registers an isolated Linux GPIO chip and connects the feedback and power operations to the virtual controller. Its callbacks model synchronous edges. The monitor still reserves its optical pins and has no board binding.

The [calibration fixture](../../tests/vm/guest_calibration.h) calls `uf_gpio_calibration_check` for each sample around approval and each transfer. A successful power acknowledgement records the original startup deadline. The check reads inhibition, power and inhibition again. It rejects late observations, a clock moving backwards and any change to the deadline. Halt, cutoff or a failed sample invalidates the remaining checks for that startup. The host and MIPS tests use synthetic pins for all 16 polarity combinations. Physical line assignments, delays and calibration limits remain unknown.

## Europa staging at optical attachment

The [controller](../../openwrt/gpon/rtl9607c_controller.c) requires a closed switch path, TX inhibition and independent confirmation that power is off before taking ownership. It checks power after enabling the supply and after applying the profile. The [start path](../../openwrt/gpon/rtl9607c_rxtx.c) rechecks power, isolation and the staged data, calls `prepare_lane` under inhibition, then verifies the result before starting an epoch. A busy switch IRQ or wrong polarity triggers shutdown without taking ownership of the IRQ. Shutdown attempts power removal even after a failed inhibit check. Unconfirmed shutdown blocks further optical attachments for this controller.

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
readback before running the IRQ and traffic tests. The UF-WIFI fiber image
uses the [board adapter](LASER.md#rtl8290-settings-readback). Neither test qualifies laser output.

## Optional volatile calibration adapter

The [calibration adapter](../../openwrt/gpon/rtl8290_calibration.h) implements `uf_eu_target` for
a logical profile with independent readback. The UF-WIFI [fiber driver](../../openwrt/gpon/rtl9607c_fiber.c)
maps the four parts to the chip and checks the physical bytes before reporting
their logical values. The adapter never changes the factory data in flash.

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

## Transceiver control and calibration

The [transceiver adapter](../../openwrt/gpon/rtl8290_transceiver.h) couples the GPIO supply to
the volatile calibration transaction. The diskless guest uses it on every
automatic start. The MIPS build checks its kernel imports separately and
keeps it out of the images without the laser. The [board map](../../openwrt/gpon/transceiver-map.json)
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

## Offline RX telemetry correction

Run [the RX comparison](../../openwrt/gpon/rx_calibration.py) on an existing record of a
receiver with TX inhibited. It needs no OLT session or TX readings.

```sh
python3 -B openwrt/gpon/rx_calibration.py openwrt/examples/rx-calibration.json
```

The [example](../../openwrt/examples/rx-calibration.json) is fictional. Use local labels,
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

## Joining the transceiver, DMA and controller

The optional [board owner](../../openwrt/gpon/rtl9607c_board.h) joins one bound transceiver, one
RX2 reservation and one controller. It supplies the controller's `power`,
`powered` and `halt` callbacks. It contains no register, pin, stream number or
timing. Only the fiber image links it.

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
physical integration still needs the values listed in [queue preparation](../bench/PREPARE-QUEUES.md).

## Why a zero TX reading is inconclusive

The [optical module checker](../../tests/factory/check_europa.py) links the stock `_rtl8290_is_tx_disabled` helper to the same 276-byte function body in both 4.11.1 modules. It verifies the paired MIPS relocations, helper call and branches in the RTL8290 power getter. One branch stores zero in both output slots and returns success after a software disable decision. Another path calls a register setter. The DDMI transmit-power routine also calls a setter. Running these routines as passive measurements could change the hardware.

The checker reads existing files on the PC. It never loads the modules or contacts the optical chip. These findings apply to the identified RTL8290 routines. They do not identify the fitted chip revision or establish the state of the emitter on this board.
