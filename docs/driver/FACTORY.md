# What the factory firmware does

## Initialization research

The [register map check](../../tests/factory/check_map.py), [startup analysis](../../tests/factory/check_init.py) and [optical module check](../../tests/factory/check_europa.py) inspect local files without executing vendor binaries. The original investigation used firmware 4.11.1 and two identical 4.0.4 slots from a private backup. The duplicate slots count as one observation. None of these external files are needed for the build.

The [PLOAM codec](../../openwrt/gpon/rtl9607c_ploam.h) runs in the driver's local activation test and in controller events. Both archived kernels use six 16-bit values for the first twelve octets of a PLOAM message. The first byte of each pair occupies the high eight bits. The checker verifies the field layout and the loops for upstream automatic messages and downstream reads. The codec validates the outgoing frame CRC before packing. On receive, the channel requires a controller that drops messages with bad CRCs. The six values alone cannot prove message integrity. The read-only board binding leaves both hardware queues untouched.

- The factory control flow selects PON mode before initializing the MAC. An error path skips MAC initialization. On both releases the checker matches the array descriptor, lane index 0, field width, off and GPON selections, field write calls, delay slots and shared failure branch in both preparation paths.
- Two SerDes preparation paths reference switch and SerDes reset fields. The code includes two 10 ms waits and a poll at 200 µs intervals for up to 1,000 attempts. The electrical role of `FEP_V2ANALOG` remains unverified.
- In both versions, both SerDes paths increment the counter in the branch delay slot. A first positive poll at 1–999 clears the [125 MHz override selector](https://github.com/jameywine/realtek-registers/blob/8da7fc70581e0d0be1adb1dde863e67c0b48692d/regfieldlist-rtl9607c.csv#L1315) (`force125`, bit 4). A first positive on poll 1,000 skips this operation, as does exhausting the loop with zero readings. The [offline checker](../../tests/factory/check_init.py) verifies the field descriptor, zero argument, read-error branch and shared continuation. An already clear selector cannot establish whether this branch ran or the clock locked.
- In both lane helpers the early, late and exhausted cases reach the same [PON_INBW_LBOUND](https://github.com/jameywine/realtek-registers/blob/8da7fc70581e0d0be1adb1dde863e67c0b48692d/regfieldlist-rtl9607c.csv#L7238) field operation. The factory helper returns the result of that last call. An exhausted poll can therefore produce a success return even though the 125 MHz selector was never cleared. A failed register read or a failed selector change follows a separate error path. The checker verifies both MIPS delay slots and the common return sequence.
- Both factory paths pass 0 for the burst power-down enable and 2 for the TX disable delay code between the off and GPON selections. After GPON selection they reference the transmit and receive interface resets and burst output enable, then pass 0 for burst force mode before polling. The checker verifies the three arguments, including their delay-slot stores and common error branches. These operations occur at different stages. Comparing an idle board with those arguments helps locate differences but cannot identify a safe register sequence.
- The factory module parameters identify GPIO 4 as TXPWR, GPIO 2 as TXDIS, GPIO 8 as an interrupt and I²C bus 0. The RTL8290 helper requests mode 1, GPIO enable 1 and data 0 on both pins. The PON mode path also uses those arguments for pin 4. These are software arguments in the archived code. They do not reveal board polarity, startup state or physical inhibition.
- The MAC routine requests and releases reset, then checks completion up to 65,535 times. Both factory setters range-check the input and pass the original value to the reset field helper. This is a sample count. It gives no safe timing guarantee.

A separate exploratory reader once lost the serial console before returning any sample. The last register reached was unknown. That reader is excluded from this project. The current monitor uses only the fixed queries described above.

### Burst timing on the RTL9607C

The [MAC checker](../../tests/factory/check_mac.py) builds a host library from the driver headers. Its independent Python model checks the header length, all twelve literal bytes and the equalization delay in O3, O4 and O5. Run the fixed boundary cases alone with `--count 0`, or add reproducible samples with the following command.

```sh
python3 -B tests/factory/check_mac.py --timing-only --count 20000
```

This mode needs no kernel image. The driver test `test_burst_timing` runs a shorter sample. With the uncompressed public 4.11.1 kernel at `work/uf-wifi-build/public-kernel.bin`, omit `--timing-only` to compare register writes with the interpreted SDK. The checker counts SDK matches separately from model checks and rejected inputs. It skips direct SDK header comparisons where the SDK rounds guard bits, omits type 1 or 2, or interprets a zero extension as absent.

### Identify the driver selected by the factory script

The optional [metadata check](../../openwrt/gpon/optics_metadata.py) reads a local backup and the factory startup script on the PC. Run the following command only if these three local files are available under the repository root.

- `work/uf-wifi-build/public-kernel.bin` contains the 4.11.1 uncompressed kernel.
- `work/uf-wifi-build/onu.squashfs` contains the corresponding read-only root filesystem.
- `private/stock-v4.0.4/UF-WIFI-32MiB-nor.bin` contains the private 32 MiB device backup. Keep it out of version control.

```sh
python3 -B tests/factory/check_init.py --stock --europa --optics-metadata
```

The checker validates the script hash and examines the [JFFS2 metadata](https://github.com/torvalds/linux/blob/master/include/uapi/linux/jffs2.h) of the config and hardware partitions. It skips file contents and rejects unsupported layouts, bad metadata checksums, unresolved entries and disagreements between the two partitions. The observed filenames select `europa_drv_8290.ko` in the 4.11.1 script. This comparison predicts the software branch for the archived filenames. It cannot prove the fitted optical chip revision, the calibration values, or the driver currently loaded by a different firmware. The script and modules are never executed.

### Factory optical profile

The [native reader](../../openwrt/gpon/rtl8290_profile.h) runs at probe time on the UF-WIFI when the read-only device tree property is set, the lane is off and both reset bits are clear. It uses two fixed NOR ranges. It reads each 4 KiB block twice per pass to catch unstable reads. A temporary 240 KiB buffer holds one partition at a time. Before parsing each block on the second pass the driver compares it byte for byte with the first pass, including erased space. A change returns `-EAGAIN` and leaves the output empty. The kernel wipes the workspace on release. It resolves the latest root directory entry for `europa.data`, checks node and data CRCs and accepts only one complete zlib fragment per partition. A live `rtl8290b.data` entry prevents selection of this layout.

Each file must decompress to exactly 1,600 bytes. When the files match and the A4 length is valid, the driver keeps A0, A2, A4 and the three APC fields in private memory. Failed checks leave the profile unavailable. The driver exports only the result through `/sys/class/net/pon0/onu_optics`, `uf-gpon optics` and LuCI. Even `state=matched` reports `calibration=unverified`. The reader never writes to NOR or the transceiver. It has no path to enable TX.

Run the C reader against synthetic images or compare it with the independent Python reader on a local 32 MiB backup. The second command uses a private file outside the repository.

```sh
python3 -B tests/driver/test_europa.py
python3 -B tests/driver/test_europa.py --backup ../private/stock-v4.0.4/UF-WIFI-32MiB-nor.bin
```

## References

The [RTL9607C register list](https://github.com/jameywine/realtek-registers/blob/main/reglist-rtl9607c.csv) and [field definitions](https://github.com/jameywine/realtek-registers/blob/main/regfieldlist-rtl9607c.csv) document the switch-relative layout. The [GPON version](https://jameywine.github.io/realtek-registers/RTL9607C/register/GPON_VERSION/), [loss-of-signal fields](https://jameywine.github.io/realtek-registers/RTL9607C/register/GPON_GTC_DS_LOS_CFG_STS/) and [superframe counter](https://jameywine.github.io/realtek-registers/RTL9607C/register/GPON_GTC_DS_SUPERFRAME_CNT/) describe the fields queried by the monitor. The [reference implementation for another RTL9607C board](https://github.com/BPI-SINOVOIP/BPI-RT2/blob/main/rtk_openwrt/target/linux/realtek_bb/files-5.10/drivers/net/ethernet/realtek/rtl86900/sdk/src/dal/rtl9607c/dal_rtl9607c_gpon.c#L534-L571) separates reset requests from completion checks. Board wiring is specific to each device.
