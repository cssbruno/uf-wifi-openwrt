# Laser control pins

What each pin of the UF-WIFI rev. A board does to the laser, and how it was found. The bench tests that produced these results are finished and no longer in the tree. Their code is in the Git history, in the commits named below.

## What the factory firmware shows

The factory optical module sets GPIO 2 and GPIO 4 the same way when it loads, before it configures the RTL8290. The kernel sets a third pin, GPIO 30, at boot.

| Pin | Script parameter | Factory setting |
| --- | --- | --- |
| GPIO 2 | `TXDIS_PIN` | GPIO output, low |
| GPIO 4 | `TXPWR_PIN` | GPIO output, low |
| GPIO 30 | none | GPIO output, high. The kernel message reads `pre-set GPIO_30 to enable RTL8290` |

The three archived modules (4.0.4 and both from 4.11.1) contain one routine that writes these pins, `rtl8290_gpio_init`, and it always writes 0. The kernel's PON mode routine also sets GPIO 4 low. The modules use RTL8290 registers for later transmitter control.

**GPIO 2:** the factory kernel writes 0 to allow transmission and 1 to stop it. So the module's low setting is the enabling level, not a safe one.

**GPIO 4:** only 0 was found in the factory code. Two public sources for other RTL9607C boards agree that 0 turns transmitter power on and 1 turns it off. In [Realtek's PON MAC code](https://github.com/jameywine/GPL-for-GP3000), `_ponmac_txPower_enable` writes those values. The [device tree of the Cudy GP1200](https://github.com/fluffdotrip/rtl960x-openwrt-xpon) marks the same pin active low. The factory script of this board names the pin `TXPWR_PIN`. The driver therefore treats GPIO 4 as transmitter power, with 0 on and 1 off. Whether 1 really cuts the power on this board has not been measured, and the factory code never writes it.

**GPIO 30:** no code was found that sets it low. The earlier read-only images never drove it, so the RTL8290 did not answer there. The router image does. See the bench result below.

The code cannot show whether each track reaches the optics on this board, or whether a signal is inverted on the way.

In the earlier read-only images GPIO 2 and GPIO 4 were not routed as GPIOs, so nothing drove them as such. The [router image](../../openwrt/README.md#fiber-image-for-bank-1) drives GPIO 2 to block and allow light.

## Resting level

On December 23, 2026 a test image routed both pins as inputs, took 64 samples and restored the route. It drove neither pin.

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

### TX_DIS as seen by the chip

Run once on December 23, 2026 with image CRC32 `a3aabd9e` (commit `6ffe4b1`). While GPIO 30 was high, it read the registers used by the factory check `_rtl8290_is_tx_disabled`, plus the transmitter signal and ready flags, twice each. Both passes matched.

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

The test below proves the connection. None of these values shows whether light leaves the port.

## GPIO 2 reaches the chip

Run once on December 23, 2026 with image CRC32 `3127e202`, fiber disconnected and port capped.

| GPIO 2 | TX_DIS seen by the chip | `0x383` | Laser driver enables (`0x254`) | Transmitter signal |
| --- | --- | --- | --- | --- |
| Driven high | High, blocked | `d8` | Off | No |
| Driven low | **Low, not blocked** | `d0` | Off | No |
| Driven high again | High, blocked | `d8` | Off | No |
| Released | High, blocked | `d8` | Off | No |

**Result: `gpio2_link=connected`.** The chip's TX_DIS input follows GPIO 2 without inversion: high blocks, low allows. The released pin returns to the blocked level. The test finished without errors and restored every setting.

This proves that the command reaches the chip. It does not prove that the command stops light, because the laser driver was off throughout. That needs an optical power meter. GPIO 4 was not driven in this test, so its cutoff is still unmeasured.
