# Read-only RTL9607C GPON monitor

The [Linux driver](rtl9607c_gpon.c) adds two on-demand debugfs queries to the [RTL960x DSA switch driver](dsa.patch). It uses the existing switch regmap. The [decoder](rtl9607c_gpon.h) accepts only the expected chip revision and a fixed set of fields. It has no write method, arbitrary register input or periodic polling loop.

The [device tree](../uf-wifi.dts) selects read-only monitoring and keeps port 5 out of the Ethernet bridge. The [kernel patch](linux.patch) checks the reserved GPIO mask and removes generic register dumps and manual pin selection. GPIO reservations do not establish the voltage or physical state of the optical transmitter. Keep the fiber disconnected.

## Reading the output

Use the verified RAM console with the fiber disconnected and Wi-Fi off. The driver reads only on request. It rejects all-ones bus responses before applying any bit masks, including on the verification reads. The largest counter value with the reserved bits clear remains valid.

| Board command | Result |
| --- | --- |
| `uf-gpon diagnose` | Human-readable MAC, port 5 and reset summary. Downstream fields appear only after a coherent, ready reading |
| `uf-gpon snapshot` | One JSON sample using the same decoder as the local service |
| `uf-gpon ports` | Raw port masks from the driver |
| `uf-gpon status` | Raw MAC and reset fields from the driver |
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

### Three-sample check from the host

[guarded.py](guarded.py) verifies the image and running board before reading three samples. The [serial helper](serial_test.py) checks for changes in the reset bits, state code, raw loss inputs, polarity, enables and filter settings. For short captures it computes adjacent superframe differences modulo 2³⁰, accounting for counter wrap. A jump of half the range or more is ambiguous. Intermittent advances, ambiguous jumps and changing signal fields return status 2. A stationary counter alone can still accompany a complete reset reading. None of these patterns proves traffic.

The [ubus service](ufiber.uc) ships in the same RAM image. It starts only on request and publishes `ufiber.status` locally without a network listener or ONU identifier. Use `--ubus load` once to verify its checksum, start it and compare its response to the last direct reading. Use `--ubus check` if it is already running. No service code is copied over the serial connection.

The [bench readings](../BENCH.md) showed `RST_DONE=0` and `SOFT_RST=0`. No software reset was requested and completion was unconfirmed. The reader stopped before accessing downstream optical fields. The cause remains unknown.

## Initialization research

The [register map check](check_map.py), [startup analysis](check_init.py) and [optical module check](check_europa.py) inspect local files without executing vendor binaries. The original investigation used firmware 4.11.1 and two identical 4.0.4 slots from a private backup. The duplicate slots count as one observation. None of these external files are needed for the build.

- The factory control flow selects PON mode before initializing the MAC. An error path skips MAC initialization.
- Two SerDes preparation paths reference switch and SerDes reset fields. The code includes two 10 ms waits and a poll at 200 µs intervals for up to 1,000 attempts. The electrical role of `FEP_V2ANALOG` remains unverified.
- In both versions, both SerDes paths increment the counter in the branch delay slot. A first positive poll at 1–999 reaches a conditional step. A first positive on poll 1,000 skips it, as does exhausting the loop with zero readings. The [offline checker](check_init.py) verifies the field descriptors, read-error branch and shared continuation. This finding describes the factory code. It does not establish the cause of the observed reset state.
- The factory module parameters identify GPIO 4 as TXPWR, GPIO 2 as TXDIS, GPIO 8 as an interrupt and I²C bus 0. The RTL8290 code passes the same initial logical value to a GPIO helper for TXDIS and TXPWR. This does not reveal board polarity, startup state or physical inhibition.
- The MAC routine requests and releases reset, then checks completion up to 65,535 times. This is a sample count. It gives no safe timing guarantee.

A separate exploratory reader once lost the serial console before returning any sample. The last register reached was unknown. That reader is excluded from this project. The current monitor uses only the fixed queries described above.

## Reset simulation

The [state machine](reset_flow.h) operates on synthetic events. It checks the model, controller version, isolation, transmitter inhibition and clock before progressing. The simulator conservatively stops at SerDes poll 1,000, even on a first positive reading. The separate MAC reset loop still accepts completion on its final sample. The [C tests](test_reset.c) cover both boundaries, 35 missing-condition cases, 35 out-of-order cases, read errors, stale completion and timeouts. The simulator has no hardware reset function.

The host tests run with `bash scripts/test.sh`. Once the firmware toolchain is available, `bash openwrt/gpon/build_reset.sh` also produces a MIPS test executable under `work/gpon/`. It is a CPU-only test program. An earlier version ran on the board and left the observed reset fields and Ethernet link mask unchanged.

Active GPON work still requires independent verification of the circuit, transmitter inhibition, clocks and switch dependencies. Registration, OMCI provisioning and GEM forwarding remain unimplemented. Any future active validation needs an isolated optical lab with an appropriate test OLT.

## References

The [RTL9607C register list](https://github.com/jameywine/realtek-registers/blob/main/reglist-rtl9607c.csv) and [field definitions](https://github.com/jameywine/realtek-registers/blob/main/regfieldlist-rtl9607c.csv) document the switch-relative layout. The [GPON version](https://jameywine.github.io/realtek-registers/RTL9607C/register/GPON_VERSION/), [loss-of-signal fields](https://jameywine.github.io/realtek-registers/RTL9607C/register/GPON_GTC_DS_LOS_CFG_STS/) and [superframe counter](https://jameywine.github.io/realtek-registers/RTL9607C/register/GPON_GTC_DS_SUPERFRAME_CNT/) describe the fields queried by the monitor. The [reference implementation for another RTL9607C board](https://github.com/BPI-SINOVOIP/BPI-RT2/blob/main/rtk_openwrt/target/linux/realtek_bb/files-5.10/drivers/net/ethernet/realtek/rtl86900/sdk/src/dal/rtl9607c/dal_rtl9607c_gpon.c#L534-L571) separates reset requests from completion checks. Board wiring is specific to each device.
