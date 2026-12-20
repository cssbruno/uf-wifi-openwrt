# Read-only RTL9607C GPON monitor

The [Linux driver](rtl9607c_gpon.c) adds two on-demand debugfs queries to the [RTL960x DSA switch driver](dsa.patch). It uses the existing switch regmap. The [decoder](rtl9607c_gpon.h) accepts only the expected chip revision and a fixed set of fields. It has no write method, arbitrary register input or periodic polling loop.

The [device tree](../uf-wifi.dts) selects read-only monitoring and keeps port 5 out of the Ethernet bridge. The [kernel patch](linux.patch) checks the reserved GPIO mask and removes generic register dumps and manual pin selection. GPIO reservations do not establish the voltage or physical state of the optical transmitter. Keep the fiber disconnected.

## Reading the output

On the verified RAM console, run either command to request a local reading.

```sh
uf-gpon ports
uf-gpon status
```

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

On the host, [guarded.py](guarded.py) verifies the image and the running hardware before reading three samples. The [serial helper](serial_test.py) reports incomplete or inconsistent data with exit status 2. The optional [ubus service](ufiber.uc) publishes `ufiber.status` in tmpfs without opening a network listener. It does not publish the ONU identifier.

The [bench readings](../BENCH.md) showed `RST_DONE=0` and `SOFT_RST=0`. No software reset was requested and completion was unconfirmed. The reader stopped before accessing downstream optical fields. The cause remains unknown.

## Initialization research

The [register map check](check_map.py), [startup analysis](check_init.py) and [optical module check](check_europa.py) inspect local files without executing vendor binaries. The original investigation used firmware 4.11.1 and two identical 4.0.4 slots from a private backup. The duplicate slots count as one observation. None of these external files are needed for the build.

- The factory control flow selects PON mode before initializing the MAC. An error path skips MAC initialization.
- Two SerDes preparation paths reference switch and SerDes reset fields. The code includes two 10 ms waits and a poll at 200 µs intervals for up to 1,000 attempts. The electrical role of `FEP_V2ANALOG` remains unverified.
- The factory module parameters identify GPIO 4 as TXPWR, GPIO 2 as TXDIS, GPIO 8 as an interrupt and I²C bus 0. The RTL8290 code passes the same initial logical value to a GPIO helper for TXDIS and TXPWR. This does not reveal board polarity, startup state or physical inhibition.
- The MAC routine requests and releases reset, then checks completion up to 65,535 times. This is a sample count. It gives no safe timing guarantee.

A separate exploratory reader once lost the serial console before returning any sample. The last register reached was unknown. That reader is excluded from this project. The current monitor uses only the fixed queries described above.

## Reset simulation

The [state machine](reset_flow.h) operates on synthetic events. It checks the model, controller version, isolation, transmitter inhibition and clock before progressing. The [C tests](test_reset.c) cover 35 missing-condition cases, 35 out-of-order cases, read errors, stale completion, timeout and completion on the final allowed sample. The simulator has no hardware reset function.

The host tests run with `bash scripts/test.sh`. Once the firmware toolchain is available, `bash openwrt/gpon/build_reset.sh` also produces a MIPS test executable under `work/gpon/`. It is a CPU-only test program. A previous run on the board left the observed reset fields and Ethernet link mask unchanged.

Active GPON work still requires independent verification of the circuit, transmitter inhibition, clocks and switch dependencies. Registration, OMCI provisioning and GEM forwarding remain unimplemented. Any future active validation needs an isolated optical lab with an appropriate test OLT.

## References

The [RTL9607C register list](https://github.com/jameywine/realtek-registers/blob/main/reglist-rtl9607c.csv) and [field definitions](https://github.com/jameywine/realtek-registers/blob/main/regfieldlist-rtl9607c.csv) document the switch-relative layout. The [GPON version](https://jameywine.github.io/realtek-registers/RTL9607C/register/GPON_VERSION/), [loss-of-signal fields](https://jameywine.github.io/realtek-registers/RTL9607C/register/GPON_GTC_DS_LOS_CFG_STS/) and [superframe counter](https://jameywine.github.io/realtek-registers/RTL9607C/register/GPON_GTC_DS_SUPERFRAME_CNT/) describe the fields queried by the monitor. The [reference implementation for another RTL9607C board](https://github.com/BPI-SINOVOIP/BPI-RT2/blob/main/rtk_openwrt/target/linux/realtek_bb/files-5.10/drivers/net/ethernet/realtek/rtl86900/sdk/src/dal/rtl9607c/dal_rtl9607c_gpon.c#L534-L571) separates reset requests from completion checks. Board wiring is specific to each device.
