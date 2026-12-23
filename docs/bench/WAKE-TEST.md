# GPON MAC wake test

This separate RAM image asks one question: does the GPON MAC complete its reset once lane 0 selects GPON mode? **Keep the fiber disconnected. Never flash this image.**

The test makes four writes to two register fields.

1. Set the lane 0 mode at `0x270` to `8` and wait 10 ms.
2. Set `SOFT_RST` at `0x70000c`.
3. Clear `SOFT_RST`, then poll `RST_DONE` for up to 50 ms.
4. Set the lane mode back to `0x1f`, whether or not the reset completed.

It leaves the burst override selected with value 0. It does not write the optical pins, clock override, analog page, SerDes reset, switch reset or interrupt masks.

Before the first write, the driver requires the idle values recorded on this board. It rechecks the transmitter fields, clock word and interrupt masks before the reset, after completion and after restoring the lane. A mismatch ends the test and turns the lane off.

**The burst override does not prove that the laser is off.** The TX disable and TX power wiring is [still unverified](LASER-PINS.md). Do not look into the optical port or connect anything to it.

## Build and check

Run from the repository root. The output goes to `work/uf-wifi-build/wake/`, away from the recorded image.

```sh
bash openwrt/build.sh --wake
bash openwrt/build.sh --wake --recheck
```

## Run on the bench

Follow the serial setup in the [RAM build guide](../../openwrt/README.md#3-prepare-a-bench-session). At the idle U-Boot prompt, load the image. This command does not start the test.

```sh
python3 -B openwrt/wake.py --boot-ram
```

On the board's root console, start the test and read the report.

```sh
echo wake-fiber-disconnected > /sys/kernel/debug/uf_wake
cat /sys/kernel/debug/uf_wake
```

A refusal before the first write leaves the attempt available. After any write, the image accepts no second attempt. **Restart the board after the test**, because the image allows only one attempt.

## Read the report

| Field | Meaning |
| --- | --- |
| `wake=awake` | Reset completed and the MAC returned consistent downstream registers |
| `step=poll error=-145` | `RST_DONE` did not appear within 50 ms |
| `step=read error=-6` | Reset completed, but the MAC still returned its no-response word |
| `step=check error=-1` | The transmitter or clock fields differ from the recorded idle values. Nothing was written |
| `reset_lane` | Reset word right after GPON mode was selected. `0x100` means `RST_DONE` rose without a reset request |
| `reset_assert`, `reset_release` | Reset word after setting and after clearing `SOFT_RST` |
| `early_state` | ONU state word before the reset request, read only when `RST_DONE` was already set |
| `restore_error` | Nonzero means the lane shutdown was not confirmed. Remove power |
| `v2analog_before`, `v2analog_after` | The lane flag polled by the factory firmware. Observed only, never required |
| `lan_link_before`, `lan_link_after` | LAN link masks around the test |
| `state_code=1` | O1. The MAC is awake. This does not show optical reception or registration |

## Bench results, 23 December 2026

**The MAC woke on the second run**, image CRC32 `d028cd6e`, with the fiber disconnected.

| Reading | Value |
| --- | --- |
| Reset word after GPON mode, during reset, after release | `0x100`, `0x001`, `0x100` |
| ONU state before and after the reset | `0xff01`, state O1 |
| Memory self-test | `0x00000007`, done with no failure bits |
| Lane flag before and after the reset | 1, 1 |
| LAN link mask before and after | `0x04`, `0x04` |

`RST_DONE` rose when lane 0 entered GPON mode, before any reset request. It cleared during the reset and was set again on the first read after release. It returned to 0 once the lane was off. The transmitter and clock fields did not change.

This does not show optical reception, clock recovery, transmitter inhibition or OLT registration.

### First run

The first image, CRC32 `c442abfd`, stopped after selecting GPON mode with `step=lane error=-149`. On MIPS this is `-EALREADY`: a reset status bit was already set after the lane change. The lane flag also read 1. No reset was requested, and the lane returned to `0x1f` with the transmitter, clock and reset fields unchanged.

`RST_DONE` is the likely bit, since `SOFT_RST` was never written and both bits read 0 after the lane was off. That image did not record which bit it was. The second run confirmed `RST_DONE`.

The [host test](../../openwrt/gpon/test_wake.c) runs the same sequence against a register model with failed reads, lost writes and changing fields.

## Credit

The short sequence, GPON mode followed by a `SOFT_RST` pulse, was first reported to wake a related Realtek MAC in [Mr-T-443/digisol-gr6011-openwrt](https://github.com/Mr-T-443/digisol-gr6011-openwrt). No code was copied.
