# Laser and line owner

Who may turn the light on, in what order, and what blocks it.

## Fiber image

`bash openwrt/build.sh` builds the router with the line owner and one [switch](../../openwrt/gpon/rtl9607c_panel.c). See [how to use it](../features/INTERNET.md#laser). The build of the other images fails if any of these objects is linked.

The switch is the file `uf_fiber` in debugfs, readable and writable by root only. It accepts two orders, `laser-on vlan=N` and `laser-off`, and refuses any other text. `laser-on` may end with ` password=` and ten bytes in hexadecimal. A stop that cannot be confirmed keeps the line reserved and dark. Before the first transfer the driver selects the pins of the I2C bus of the laser chip. The bus can probe before the pin controller, and a kernel without modules then ignores the missing pins, so the chip reads as zeros. [i2c.patch](../../openwrt/gpon/i2c.patch) also makes the bus wait before it first looks for the end of a transfer, and takes the end and the missing answer from one reading. The [test](../../tests/driver/test_panel.c) checks the parser character by character and every failure of the owner.

A read gives one line, also while a start or a stop holds RTNL for seconds:

```
fiber=v1 state=waiting error=0 ended=0 restarts=3 releases=0 registration=1 last=signal
```

`error` is the answer to the last order and `ended` the error that ended it. `last` is the cause of the last failed attempt since that order, in the words of `onu_guard`: `signal` is a line without light, and `none` a stop without a recorded cause. It stays while the next attempt runs. Only another order in progress makes the read fail, with `EBUSY`.

## RTL8290 settings readback

The UF-WIFI adapter checks the board type, the two stored copies of the profile, the chip ID `8290`, revision nibble zero, power and TX inhibition. The [first isolated check](../bench/RESULTS.md#rtl8290-profile-check-87b55c4c) found that A4 offset `0x63` at I²C address `0x54` read `0x07` three times after the factory write of `0xff`. The [Realtek SDK register map](https://github.com/cubieb/2PORTONT/blob/60dcf39dcc630eb72d2652ccdfebdbcff8a97f05/sdk/linux-2.6.x/drivers/net/rtl86900/sdk/include/module/europa/europa_reg_definition.h#L1068-L1073) defines two receive power fault fields in bits 1 and 0 of register `0x263`. It does not describe bit 2. Both defined fields and bit 2 agree with the requested byte.

The [chip driver](../../openwrt/gpon/rtl8290_start.h) keeps the factory write unchanged. For this adapter and only for a write of `0xff` to that register, an immediate read must give exactly `0xff` or exactly `0x07`. The driver records the entire byte as the expected physical reading for this load. Each independent scan still compares all eight bits. A change between the two forms, a bus error or any other value stops startup. The original logical profile stays unchanged. The [chip tests](../../tests/driver/test_start.c) cover all 256 readings, both directions of change, other profiles, adjacent settings, the generic adapter and failed transfers.

## Order to keep the line up

The optional [session owner](../../openwrt/gpon/rtl9607c_session.c) attaches, waits for the receiver and starts, then repeats this after a failure. Only the [line owner](#one-owner-for-the-whole-line) uses it. The order must come from there through `uf_session_order()`, never from a probe or an opened interface.

| Rule | Behavior |
| --- | --- |
| Everyday causes | Those the owner lists in `retry`, within timeout, signal, frame, OMCC, activation, watchdog, deactivated and data service. The wait doubles from `first_ms` to `max_ms` |
| Order of the OLT to stay silent | A restart may follow, but it only listens until the OLT lifts the order |
| Any other fault | Such as a burst alarm, the supply, the lane or a laser chip that does not answer. The line is confirmed dark first. The wait doubles from `rest_first_ms` to `rest_max_ms`, 5 s to 60 s in the fiber image, because a laser with a real fault may disturb other customers on the same fiber |
| End of the order | An unconfirmed shutdown, a blocked reservation, a line attached by someone else or the limit of restarts |
| Two counts | Starts without light do not raise the wait after a fault. The restarts shown on the page count both |
| Count of the waits | Returns to zero after `stable_ms` in O5 |
| Withdrawal | Detaches the controller and cancels the pending work before it returns |

A bus error can leave the isolation of the switch ports unconfirmed, and then no session starts. The next opening of the fiber line ([rtl9607c_fiber.c](../../openwrt/gpon/rtl9607c_fiber.c)) clears both directions again and releases them only after a correct reading of all ports. The [test](../../tests/driver/test_fiber_isolation.py) breaks every transfer of the separation in turn. Before, only a restart of the router helped.

The data path of the last service can also stay reserved, because its queue did not empty within 50 ms or a transfer was lost. The session then ends. When the line is closed for the next order, [rtl9607c_rx2.c](../../openwrt/gpon/rtl9607c_rx2.c) finishes that stop. By then the controller is detached and the laser confirmed dark. It separates the switch ports, closes the stream, waits for the frames of the GMAC, empties the queue, parks the stream, takes the VLANs back and reads the whole VLAN table. Only if every step is confirmed can the line open again. Otherwise everything stays reserved and the next close repeats it. The [test](../../tests/driver/test_settle.py) loses transfers at every step of the stop and of the release.

The bus of the laser chip can also be silent for longer than all tries of a stop, about 25 ms. The chip then keeps its laser enabled behind the two pins, and no later reading finds it off. The close therefore switches the chip off and resets it once more, but only while both pins read off. The line is free only when the chip itself then reads dark. The [test](../../tests/driver/test_outage.py) silences the bus for 0 to 120 ms. This expects a chip that answers while its supply pin is off, and only a board can confirm that.

A start without light, or with a loss still latched from before, is recorded as `signal`. The owner may then try again. The same holds when the light goes away between two checks of the start. While the line runs, the owner looks five times per second, so it notices within 0.2 s that the controller went dark. None of these members has a default. The [host test](../../tests/driver/test_session.c) runs the real worker on a simulated clock. The [guest](../../tests/vm/guest_session.h) loses the light, gets the same service back and then withdraws the order.

## One owner for the whole line

The [line owner](../../openwrt/gpon/rtl9607c_uplink.h) joins the pieces described in this document: pins, supply, RTL8290, lane, MAC, OMCI stream, data path, provisioning and session. It supplies every callback that they ask for. Only the [fiber image](#fiber-image) links it.

| Call | What it does |
| --- | --- |
| `uf_uplink_missing()` | Lists the board values that are still absent, as ten separate bits |
| `uf_uplink_open()` | Refuses with `-ENODATA` and names each absent group before it touches a pin. Otherwise it claims everything and leaves the line dark |
| `uf_uplink_order()` | Up powers the optics and registers with the OLT. Down is final until the next order |
| `uf_uplink_close()` | Undoes the steps in reverse. After an error the rest stays held and dark, and the call may be repeated |

**GPIO 2 goes low in one place, `uf_uplink_resume()`.** It first checks that the controller runs and holds a staged state without a trip, that the feedback reads inhibited and powered, and that the burst settings of the transmitter are the expected ones. Every other path ends with GPIO 2 high.

The owner also writes what the MAC needs to register and what no other piece wrote:

1. Before each start, the [packet buffer](../../openwrt/gpon/rtl9607c_ponip.c) of the PON: two areas of 1 MiB in DRAM, the transmit scheduler, the SID of OMCI, one queue for each T-CONT of the plan and port 5 of the switch. Every stream stays closed until its own gate opens it.
2. After the reset, the [MAC settings](../../openwrt/gpon/rtl9607c_mac.h) under their write key, the two messages that the MAC sends by itself, and the release of the burst override and of the forced 125 MHz clock. The lane gets a second reset in GPON mode.
3. The step from O1 to O2, taken only once downstream frames arrive before `frames_ms`. Without frames, or while the lane reports no ready flag or loses it again, the start ends with the cause `signal`, so the session owner may retry.
4. The burst header and the response delay before each state change. The pre-assigned delay applies in O3 and O4 only. The header uses ones for type 1, zeros for type 2 and the supplied pattern for type 3. Check the pre-ranging and operating lengths against the literal bytes and the repeat slot before either is used. Unsupported timing returns `-ERANGE` while transmission is inhibited.
5. The [lane values](../../openwrt/gpon/rtl9607c_serdes.h) of revision 2, which the factory code selects for this chip. One that reads back otherwise is logged and tolerated, as the factory never reads them. The lane mode and the burst override must stay. A packet buffer or MAC setting that is refused names its register in the log.

The [timing test](../../tests/driver/test_mac.c), the [lane test](../../tests/driver/test_lane.c) and the [owner test](../../tests/driver/test_uplink.c) run on the host and as MIPS programs. The owner test fails each call of the opening, the closing and the lane preparation once. The [guest](../../tests/vm/guest_uplink.h) takes the owner from refusal through O5, two losses of light and the closing. `check_mac.py` interprets the factory kernel and compares its MAC words, messages, lane fields, burst headers and delays with these files. `check_ponip.py` does the same for the packet buffer: 11,736 bits in 529 words agree, whatever the registers held before. The [buffer test](../../tests/driver/test_ponip.c) refuses each access once.

Known differences from the factory driver:

- It also resets the whole switch at the start of the lane. That would cut Ethernet, so this driver leaves it out.
- The [SDK flow control routine](https://github.com/jf-xf/BPI-RT2/blob/74fcf31586353515e1f41eaa1dadc6d0b6405af6/rtk_openwrt/target/linux/realtek_bb/files-5.10/drivers/net/ethernet/realtek/rtl86900/sdk/src/dal/rtl9607c/dal_rtl9607c_flowctrl.c#L3257-L3274) changes the selector at `0x2d4` together with its pause and drop thresholds. The UF-WIFI retains the LAN thresholds at `0x23200` through `0x2320c` and leaves their selector alone. The MAC driver reads the entire selector word before and after the port settings. A failed read or any change stops the attempt before the automatic messages. The [factory comparison](../../tests/factory/check_mac.py) verifies the factory-only write separately. The effect of the LAN thresholds on sustained fiber traffic still needs measurement.
- A loss in O5 inhibits transmission, retires active routes and starts O6 when the last good observation is recent enough. Time since that observation counts against the 100 ms TO2 window, including a delayed interrupt. The driver requires an empty PLOAM FIFO in O6 before accepting a POPUP. A directed POPUP can restore the existing ONU-ID in O5. A broadcast returns to O4 and needs a fresh ranging grant. A timeout or an unconfirmed transition ends the session. The separate supervision deadline stays in force throughout recovery.
- It adjusts the laser in ways that depend on the bench: the current limits, a repeated offset calibration, the power report to the OLT and the shutdown of the chip. They are not copied, because nobody has measured their effect.

- `uf_uplink_close()` works with the GMAC open. While a mapping or an interrupt of the PON is still pending it returns `-EBUSY`.
- Without light each attempt holds RTNL for up to `frames_ms`. Keep that value small.

## Values from the factory driver

The [board description](../../openwrt/gpon/rtl9607c_fiber.c) fills in every value that the line owner asks for. The factory modules supply them, so none waits for a measurement on the bench.

| Group | Value | Source |
| --- | --- | --- |
| Laser chip | Reset, profile, offset calibration, burst mode and temperature steps in [rtl8290_start.h](../../openwrt/gpon/rtl8290_start.h) | Laser module |
| Light signal | Alarm active high. The bare level of the input is logged when it changes and decides nothing, because nobody has read it here with light | Laser and GPON modules |
| Line | Most significant bit first, SID 127 and T-CONT 31 for OMCI | GPON module |
| Bus | I2C0 at 100 kHz, chip identity `0x8290`. A failed byte is asked again up to four times over 3 ms, except the reset. For the readiness bytes, see [ready-retry.patch](../../openwrt/gpon/ready-retry.patch) | Laser module and the test on the board |
| Queues and T-CONTs | 8 T-CONTs with 8 queues each | GPON module |
| Time limits | Ours. The factory has none | Wide compared with the factory waits |

[check_start.py](../../tests/factory/check_start.py) interprets the factory laser module on the PC and compares every register change and wait of eight start-ups with `rtl8290_start.h`, for firmware 4.11.1 and 4.0.4. It uses invented calibration data. One order differs from the factory: GPIO 2 keeps the transmitter blocked during the whole start of the chip. The effect on its offset calibration is not tested on the board.

## Laser pins of the UF-WIFI

The [pin owner](../../openwrt/gpon/rtl9607c_ufwifi.h) knows the three pins of the rev. A board. Only the [fiber image](#fiber-image) links it.

| Pin | Name in the device | Off level | Evidence |
| --- | --- | --- | --- |
| GPIO 2 | `txdis`, active high | High | The RTL8290 follows it on the board |
| GPIO 4 | `txpwr`, active low | High | Factory name and two public Realtek sources. Its cutoff is not measured |
| GPIO 30 | `chip`, active high | Released | The RTL8290 answers only while it is high |

1. `uf_ufwifi_claim()` drives GPIO 2 and GPIO 4 high, reads both back and only then connects the pads to the GPIO block. After a failure they stay high.
2. `uf_ufwifi_chip()` wakes the RTL8290 only while both laser pins read off. The waits are those of the [test on the board](../bench/LASER-PINS.md).
3. `uf_ufwifi_supply()` describes the wiring for the supply backend. It returns `-ENODATA` while `uf_ufwifi_missing()` still lists a value.
4. `uf_ufwifi_release()` lets the chip sleep and leaves both laser pins driven high.

**No function here drives GPIO 2 low, so this code cannot let the laser transmit.** The board has no input that reports the result instead of the command. The RTL8290 answers instead: it reads the transmit block at its own input, and its status shows whether the transmitter is off, blocked or open. The [board description](#values-from-the-factory-driver) supplies this witness and the times. Nobody has measured the light itself.

The recorded images reserve these pins, so gpiolib refuses the claim there. The [tree of the fiber image](../../openwrt/fiber/uf-wifi-fiber.dts) names them and drops that reservation. The [host and MIPS tests](../../tests/driver/test_ufwifi.c) fail every single access once. The [guest](../../tests/vm/guest_ufwifi.h) claims virtual pads through the real gpiolib and regmap.

## Supervising optical startup

An automatic scheduler must supply a positive `startup_timeout_ms`. The controller starts a boot-time clock deadline immediately before requesting power. The interval covers the initial profile transfer, the wait between attach and start, the checks on both sides of lane preparation and IRQ setup. The five-minute allowance in the diskless guest only accommodates emulation. The board has no assigned timeout.

The same owner must specify positive `settle_us` and `shutdown_timeout_us`. The minimum settling interval must fit strictly inside the startup limit. Before requesting power the controller checks TX inhibition on both sides of the off indication. Settling starts only after the first independent on indication. Each sleep requests at most 1000 µs before the next check of both signals. Scheduler latency may extend the sleep. The final check and the startup deadline still apply. No profile transaction runs during the wait. The synchronous path holds RTNL, so the owner must bound the wait and provide an electrical interlock between samples.

The watchdog starts when attachment succeeds, even before an IRQ exists. It checks TX inhibition and independent supply feedback while the owner has yet to start. Its next check uses the shorter of 50 ms and the remaining startup interval, rounded to kernel ticks. The start path also tests the deadline synchronously. After IRQ setup the regular watchdog takes over. The fast `powered` and `inhibited` callbacks must use independent feedback without optical I²C transactions. A stalled callback or scheduling latency can delay shutdown. The owner must bound individual operations and provide independent hardware protection.

RTNL may be held elsewhere for longer than the supervision limit. The watchdog and the interrupt thread wait for it at most 20 ms at a time. If the limit has expired meanwhile, they call the optional `cut` callback, which only asserts the inhibit and needs no lock. The [board owner](../../openwrt/gpon/rtl9607c_board.c) connects it to the inhibit output. The complete shutdown, its two readbacks and the record still follow under RTNL. While a worker cannot run at all, only the hardware can turn off the light. A check that meets this inhibit in the middle records `watchdog` and not a wrong receiver reading, so a restart may follow.

An automatic scheduler must also provide a positive `supervision_timeout_ms`. Entry into O2 arms this deadline in boot time. The watchdog aims to run at least twice within the interval, subject to kernel tick resolution and the existing 50 ms and TO1 limits. Only a full pass with frame progress, successful GTC dispatch and valid paths may renew it. IRQs and traffic cannot extend the interval.

The GMAC service check and OMCC queue admission read the atomic deadline without RTNL. On expiry the first observer latches it until shutdown. The worker records `last=watchdog` and the phase when it can run. These checks cannot cancel work already admitted or revoke DMA ownership. The five-minute guest interval has no physical timing significance.

On shutdown the controller starts its cutoff timer before closing admission and masking the interrupt. A staged attachment can also fail before admission. The controller halts the line first, before it waits for any queue or worker, and `pon0` closes after that. It checks TX inhibition and requests power removal even after a failed check or an expired deadline. It requires two independent off readings with another inhibit check between them. An error or a final reading later than the cutoff limit blocks further attachments, including the explicit scheduler, for the controller lifetime. The timer detects a late return and cannot preempt a stalled operation. The [host and MIPS checks](../../tests/driver/test_supply.c) use a simulated clock to exercise both boundaries. Detach cancels pending work even when no IRQ was requested.

The administrator-only `onu_guard` attribute reads controller memory under RTNL. `idle`, `prepared`, `running` and `blocked` describe supervision. The first monitored failure in each attempt updates `last`, `phase` and the saturating `trips` count. Phase 0 denotes a check outside the running session. A second fault during shutdown can set `blocked` while retaining the initiating cause. A new session preserves the previous observation until another trip. The fields contain no identities, measurements or credential material. They do not prove optical output or registration.
