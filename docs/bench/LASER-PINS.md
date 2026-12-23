# Laser control pins

This survey answers two questions about the UF-WIFI rev. A board. Where do GPIO 2 (TXDIS) and GPIO 4 (TXPWR) go, and which level turns the transmitter off? It uses a multimeter and changes no setting. **Keep the fiber disconnected and the optical port capped. Never look into the port.**

## What the factory firmware shows

The factory optical module sets GPIO 2 and GPIO 4 the same way when it loads, before it configures the RTL8290. The kernel sets a third pin, GPIO 30, at boot.

| Pin | Script parameter | Factory setting |
| --- | --- | --- |
| GPIO 2 | `TXDIS_PIN` | GPIO output, low |
| GPIO 4 | `TXPWR_PIN` | GPIO output, low |
| GPIO 30 | none | GPIO output, high. The kernel message reads `pre-set GPIO_30 to enable RTL8290` |

The three archived modules (4.0.4 and both from 4.11.1) contain one routine that writes these pins, `rtl8290_gpio_init`, and it always writes 0. The kernel's PON mode routine also sets GPIO 4 low. The modules use RTL8290 registers for later transmitter control.

**GPIO 2:** the factory kernel writes 0 to allow transmission and 1 to stop it. So the module's low setting is the enabling level, not a safe one.

**GPIO 4:** only 0 was found in the factory code. High as the off level is an assumption.

**GPIO 30:** no code was found that sets it low. The recorded OpenWrt image never drives it, so the RTL8290 does not answer there. See the bench result below. The separate [reserved build](#reserve-gpio-30) keeps other drivers from claiming it.

The code cannot show whether each track reaches the optics on this board, or whether a signal is inverted on the way.

In the recorded RAM image GPIO 2 and GPIO 4 are not routed as GPIOs, so nothing drives them as such.

## Resting level

On December 23, 2026 a separate RAM image routed both pins as inputs, took 64 samples and restored the route. It drove neither pin. Build it with `openwrt/build.sh --pins`.

| Pin | Reading | Samples | Route restored |
| --- | --- | --- | --- |
| GPIO 2 | High | 64 of 64 | Yes |
| GPIO 4 | High | 64 of 64 | Yes |

High on GPIO 2 is the level the factory kernel uses to stop transmission. This does not prove that the laser is off. A pull-up inside the SoC would read the same as a resistor on the board, and the reading does not show where the tracks go.

## GPIO 30 enables the RTL8290

Run once on December 23, 2026 with image CRC32 `afa2ba22` (commit `4cd9eac`), fiber disconnected and port capped.

| GPIO 30 | Chip on I2C0, address `0x55` | ID | Version |
| --- | --- | --- | --- |
| Undriven, reads low | No answer | | |
| Driven high | **RTL8290** | `8290` | `0` |
| Released | No answer | | |

GPIO 30 high is what makes the chip answer. GPIO 2 and GPIO 4 stayed undriven and high throughout, so the chip's digital side does not need GPIO 4 low. The version matches the RTL8290, not the RTL8290B. All settings were restored, and the lane and transmitter readings matched before and after.

This does not show whether GPIO 30 switches a supply, a reset or a chip enable. It does not show what GPIO 4 controls or whether the laser emits light.

### Procedure

`openwrt/build.sh --chip` builds the separate RAM image. One request does this, once per boot:

1. Check that the lane is off, bursts are held, and GPIO 2 and GPIO 4 are inputs that read high. Otherwise stop before any change.
2. Read GPIO 30 as an input.
3. Ask the RTL8290 for its ID over I2C at 100 kHz: address `0x55`, registers `0x90`, `0x91` and `0x94`.
4. Drive GPIO 30 high, wait 100 ms and ask again.
5. Release GPIO 30, wait 200 ms and ask a third time.
6. Restore the pin route, the I2C settings and GPIO 30.

It never drives GPIO 2 or GPIO 4 and never writes an RTL8290 register. It checks both pins around every step and releases GPIO 30 if either stops reading high as an input. **Raising GPIO 30 may power the laser chip, and its state before a profile is loaded is unknown.** Keep the port capped and the fiber disconnected.

| Undriven | Driven high | Released | Meaning |
| --- | --- | --- | --- |
| No answer | RTL8290 | No answer | GPIO 30 enables the chip |
| No answer | RTL8290 | RTL8290 | GPIO 30 enables it, and the supply or enable stays up for at least 200 ms |
| RTL8290 | RTL8290 | RTL8290 | The chip runs without GPIO 30 being driven |
| No answer | No answer | No answer | Unknown. GPIO 4 low may also be needed, or the bus differs |

### TX_DIS as seen by the chip

Run once on December 23, 2026 with image CRC32 `a3aabd9e` (commit `6ffe4b1`). Later builds contain the same test code with a different CRC. This `--chip` image adds one read-only step while GPIO 30 is high. It reads the registers used by the factory check `_rtl8290_is_tx_disabled`, plus the transmitter signal and ready flags, twice each. Both passes matched.

| Register | Value | Reading |
| --- | --- | --- |
| `0x383` | `d8` | TX_DIS input high. Bits 7:5 match the factory ready value |
| `0x25e` | `00` | TX_DIS is active high |
| `0x254` | `81` | The pin is obeyed. The laser driver enables, ENLD_L and TX_POW_CTL, are both 0 |
| `0x255` | `30` | Not interpreted |
| `0x39b` | `15` | Not interpreted |
| `0x3c2` | `80` | No transmitter signal reported |
| `0x301` | `ea` | Ready |

**Result: `tx_dis_input=blocked`.** With no profile loaded, the chip has two reasons not to transmit: its TX_DIS input is high, and its laser driver enables are off. The transmitter signal flag may not work before the chip is configured, so it is weak evidence.

| Report | Meaning |
| --- | --- |
| `tx_dis_input=blocked` | The chip's TX_DIS input asks for transmission to stop. This fits GPIO 2 reaching the chip, but an internal pull-up could read the same |
| `tx_dis_input=allowed` | The input does not ask for a stop although GPIO 2 rests high. The track may be open or inverted, or the default polarity may differ |
| `tx_dis_input=ignored` | The chip is set to ignore the pin |

The test below proves the connection. None of these values shows whether light leaves the port.

### Reserve GPIO 30

`openwrt/build.sh --reserved` builds the monitor with GPIO 30 added to the reserved lines. The kernel's GPIO layer then refuses any request for the pin, and the boot check expects mask `0x4000031f` instead of `0x0000031f`. The build does not drive the pin or change its level.

The output is `UF-WIFI-RESERVED-RAM.uImage` under `work/uf-wifi-build/reserved/`, CRC32 `52227984`. The recorded image `21d1b9a1` is unchanged, because its test records are tied to that exact file. It started once from RAM on December 23, 2026 with fiber disconnected. The kernel log contained `UF-WIFI GPIO mask confirmed 0x4000031f`, and the live device tree listed GPIO 30 as reserved. No driver had claimed pin 30. The lane was off, bursts were held, and GPIO 2 and GPIO 4 were inputs that read high. No attempt was made to request GPIO 30, so the refusal itself was not exercised on the board.

## GPIO 2 reaches the chip

Run once on December 23, 2026 with image CRC32 `3127e202`, fiber disconnected and port capped.

| GPIO 2 | TX_DIS seen by the chip | `0x383` | Laser driver enables (`0x254`) | Transmitter signal |
| --- | --- | --- | --- | --- |
| Driven high | High, blocked | `d8` | Off | No |
| Driven low | **Low, not blocked** | `d0` | Off | No |
| Driven high again | High, blocked | `d8` | Off | No |
| Released | High, blocked | `d8` | Off | No |

**Result: `gpio2_link=connected`.** The chip's TX_DIS input follows GPIO 2 without inversion: high blocks, low allows. The released pin returns to the blocked level. The test finished without errors and restored every setting.

This proves that the command reaches the chip. It does not prove that the command stops light, because the laser driver was off throughout. That needs an optical power meter. What GPIO 4 controls is still unknown.

### Procedure

`openwrt/build.sh --txdis` builds the separate RAM image. It repeats the chip test and adds one step while GPIO 30 is high:

1. Continue only if the chip reports TX_DIS high, active high and obeyed, both laser driver enables off and no transmitter signal.
2. Drive GPIO 2 high and read the chip.
3. Drive GPIO 2 low for four short I2C readings, a few milliseconds, then high again. Read the chip at each level.
4. Release GPIO 2, read the chip once more, then finish the chip test as before.

**This test lifts one of the two blocks.** While GPIO 2 is low, only the laser driver enables keep the chip from transmitting. The test reads them first and last at each level. If an enable turns on, the transmitter signal appears, GPIO 4 stops reading high or a reading fails, it raises GPIO 2 and stops. A stuck I2C transfer can hold GPIO 2 low for about 30 ms before the test gives up on it. GPIO 4 is never driven and no chip register is written. Keep the port capped and the fiber disconnected.

| `gpio2_link` | Meaning |
| --- | --- |
| `connected` | The chip's TX_DIS level follows GPIO 2, without inversion |
| `not-seen` | The chip's level stays high while GPIO 2 is low. GPIO 2 cannot be used to stop the laser |
| `refused` | A condition in step 1 failed. GPIO 2 was not driven |
| `unclear`, `unknown` | The readings do not fit either case, or the test stopped early |

## What to measure

You need a multimeter with fine probes, clear photos of both sides of the board and access to the serial console.

1. **Power off, adapter unplugged.** Photograph the optical module, the RTL8290 and every small transistor and resistor between them. Write down the markings.
2. Still unpowered, find the 3.3 V supply of the optical section. A small transistor in series with that supply is the likely target of TXPWR.
3. Record the resistance from each candidate point to ground and to 3.3 V. This finds the pull resistors.
4. Choose a ground point that a clip can hold. Then measure DC voltage at each candidate, touching one point at a time, in the three states below.

| State | How to reach it | TXDIS candidate | TXPWR candidate | Optical 3.3 V after the transistor |
| --- | --- | --- | --- | --- |
| U-Boot | Stop at `9607C/9603C#` | | | |
| RAM image | Load the recorded image over YMODEM | | | |
| Factory firmware | Let the board boot normally and wait two minutes | | | |

Do not bridge pins with the probe, inject a voltage or lift a component. Stop if a point is too small to touch safely.

## How to read the result

| Observation | Meaning |
| --- | --- |
| A point is near 0 V in the factory firmware and near 3.3 V in the RAM image | Candidate for one of the two signals, with a pull-up that keeps it high when undriven |
| Optical supply is present in the factory firmware and absent in the RAM image | GPIO 4 low or GPIO 30 high turns power on. This cannot tell them apart |
| Optical supply is present in all three states | Neither pin cuts that supply when undriven. The pins or the point are not confirmed |
| A point is near 0 V in every state | Pull-down, unconnected or the wrong point. It confirms nothing |

Voltage alone does not separate TXDIS from TXPWR if both follow the same pattern. Trace each one to its destination. Turning the laser off still needs a separate test that drives each pin and confirms the result with an independent reading.

Record the values in a private copy of the [map template](../../openwrt/gpon/mapa-transceptor.json), under `medido`. Leave unknown fields as `null`.
