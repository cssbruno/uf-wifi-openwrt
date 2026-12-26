# Reading the driver

Run these on the console of the router. The driver reads only on request. It rejects all-ones bus responses before applying any bit masks, including on the verification reads. The largest counter value with the reserved bits clear remains valid.

| Board command | Result |
| --- | --- |
| `uf-gpon dma` | Read the administrator-only `onu_dma` snapshot of OMCC queue counters since controller creation |
| `uf-gpon ingress` | Read the administrator-only `onu_ingress` snapshot of accepted, stale, inactive and rejected PON frames on the in-band Ethernet ring |
| `uf-gpon data` | Read the administrator-only `onu_data` snapshot of posted, completed, discarded and pending PON TX descriptors, full queue events and errors since GMAC ring allocation |
| `uf-gpon gtc` | Read cumulative automatic O5 entries, TO1 expirations, events handled by polling and interrupt route failures from `onu_gtc` |
| `uf-gpon guard` | Read the protection state, last monitored trip, phase and cumulative count for this controller |
| `uf-gpon binding` | Read the active data service without subscriber credentials |
| `uf-gpon wan` | Count IPv4 addresses on the local 802.1Q upper for VID 600 and read its ifindex, permission, service generation, administrative state, carrier and stale IPv4 block. Requires network administration privileges. |
| `uf-gpon irq-status` | Check the switch IRQ number, polarity, mask and successful test count |
| `uf-gpon irq-test` | Test the switch interrupt using the LAN link latch with the GPON lane off |
| `uf-gpon activation-check` | Read the profile status, lane, reset, clock and burst settings, and controller state when available |
| `uf-gpon identity test` | Test the configured serial in a separate simulated session |
| `uf-gpon diagnose` | Human-readable MAC, port 5 and reset summary. Downstream fields appear only after a coherent, ready reading |
| `uf-gpon snapshot` | One JSON sample using the same decoder as the local service |
| `uf-gpon ports` | Raw port masks from the driver |
| `uf-gpon status` | Raw MAC and reset fields from the driver |
| `uf-gpon init-check` | Read lane 0 mode and reset flags from the board. This never starts or resets the MAC |
| `uf-gpon pin-check` | Read GPIO routing, direction and data for pins 2 and 4 only |
| `uf-gpon clock-check` | Read 125 MHz, 155 MHz, GMII and interface clock controls, resets and burst inversion |
| `uf-gpon tx-check` | Read burst overrides, TX disable timing, output enables, signal detect and loss-input configuration |
| `uf-gpon test-reset` | Exercise controller initialization, reset and downstream decoding against a register model in memory |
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

## Check the startup state

Run `uf-gpon init-check` on the console.

The driver verifies the chip and MAC revisions. It reads the five low bits of the first [SDS_CFG register](https://jameywine.github.io/realtek-registers/RTL9607C/register/SDS_CFG/) twice, with a GPON reset reading before and after. The driver rejects a bus error, an all-ones word or a change in the observed bits. Normal status and ubus queries skip the extra mode read.

| Observation | What it establishes |
| --- | --- |
| `sds0_mode=0x1f` | The lane mode selector is off. Check mode preparation before investigating the MAC reset loop |
| `sds0_mode=0x08` | The selector is set to GPON. The lane clock and analog state remain unknown |
| Any other selector value | It differs from the mode used by the two factory GPON paths. Leave the lane untouched |
| `soft_rst=1` | A software reset request is active |
| `rst_done=0 soft_rst=0` | Reset completion is unconfirmed and the software reset request is inactive |

The console check exits with 0 only for mode 8 with reset done and software reset released. It returns 2 for other valid observations and 1 on missing or invalid data. No result verifies optical power, transmission, registration or subscriber traffic.

## Clock and transmitter checks

`uf-gpon clock-check`, `uf-gpon pin-check` and `uf-gpon tx-check` read the clock overrides, the pins and the settings of the transmitter. They leave all control bits unchanged, start no reset, claim no GPIO and do not start GPON. A successful read returns 0. It says nothing about a clock lock or light.

| Reading | How to read the fields |
| --- | --- |
| `pins` | Per pin, `gpio` is the routing bit, `dir` is the bank direction (1 means output) and `data` is the bank data bit. With GPIO routing clear, the direction and data fields do not describe the peripheral output |
| `clock_control` | `stop` is the clock-stop setting. `force125`, `force155`, `force_gmii` and `force_clk` are override selectors. Their paired values cannot establish frequency or lock. The `rstb` fields describe reset controls. `txdis_sel` selects TX disable. `ben_cfg_inv` is the interface's `CFG_BEN_INV` field |
| `tx_control` outputs | `txdis_oe` and `ben_oe` are output-enable fields. `txdis_inv`, `ben_inv` and `txsd_inv` are inversion controls, with `ben_inv` reporting `CFG_FRC_BEN_INV`. The two-bit `txdis_force` and `txsd_force` fields configure overrides for TX disable and optical signal detect |
| `tx_control` burst settings | `ben_force_mode` and `ben_force_value` come from [FORCE_BEN](https://github.com/jameywine/realtek-registers/blob/8da7fc70581e0d0be1adb1dde863e67c0b48692d/regfieldlist-rtl9607c.csv#L1443-L1445), a separate register from `ben_oe`. The value bit alone cannot establish an override. `ben_sync`, `ben_pdown`, `ben_pdown_inv` and `silent_ini` describe burst timing and power-down configuration. `txdis_delay` is a three-bit code with unconfirmed units |
| `tx_control` input overrides | `opt_los_force` selects the optical loss override. `opt_los_value` is its configured value. `opt_los_inv` and `cdr_los_inv` are inversion settings. Check these before interpreting any subsequent loss indication |

The [GPIO patch](../../openwrt/gpon/linux.patch) uses the existing bank reader for direction and data only. It checks that pins 2 and 4 are reserved and rejects inconsistent samples. The switch queries check the chip revision, lane and reset before and after each group. They reject a reset in progress, an unexpected lane assignment or an all-ones bus response.

The clock query reads `WSDS_DIG_00` and `WSDS_DIG_1D`. The transmitter query reads `FORCE_BEN`, `WSDS_DIG_02`, `WSDS_DIG_03` and `WSDS_DIG_18` in that order, then in reverse. A change in any of the 22 selected bits invalidates the entire query. The analog page, indirect commands and PON network processor registers remain excluded. A stable digital configuration cannot prove that the laser is off.

An unclaimed pin can retain bootloader settings. The [Linux GPIO documentation](https://docs.kernel.org/driver-api/gpio/intro.html) explains why the signal may be inverted between a GPIO controller and the device. A zero in the data field cannot by itself establish whether the transmitter is disabled.

## Earlier readings of the reset

The [ubus service](../../openwrt/gpon/ufiber.uc) in the image starts only on request with `uf-gpon serve` and publishes `ufiber.status` locally, without a network listener or an ONU identifier.

The [bench readings](../bench/RESULTS.md) showed `RST_DONE=0` and `SOFT_RST=0`. No software reset was requested and completion was unconfirmed. The reader stopped before accessing downstream optical fields. The cause remains unknown.
