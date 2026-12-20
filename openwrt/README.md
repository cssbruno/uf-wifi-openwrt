# Build and run the UF-WIFI RAM image

The only target is the Ubiquiti UF-WIFI rev. 1.0 with an RTL9607C rev. A and 256 MiB of RAM. The build uses the [board device tree](uf-wifi.dts), [kernel configuration](kernel.config) and generic and Realtek patches from [OpenWrt commit 571bfe7](https://github.com/openwrt/openwrt/tree/571bfe73483f99db2f062eea13222155ab0ee35c). The [initramfs builder](ramfs.py) selects big-endian MIPS userspace programs from the OpenWrt 25.12.6 Malta archive. It excludes the Malta kernel and kernel modules.

## 1. Prepare a Linux x86-64 host

Use an unprivileged account and a checkout path without spaces. Install Bash, Python 3.10 or later, GCC, GNU make, binutils, patch, tar, xz, zstd, bison, flex, bc, curl and the OpenSSL and ELF development headers. Install `hexdump` and `lrzsz` for the radio and YMODEM tests.

The build checks the [source archive hashes](sources.sha256) before extraction. It also checks the [radio file hashes](wifi/radio.sha256). If `regulatory.db` and `regulatory.db.p7s` are missing from `work/uf-wifi-build/radio/`, the script copies them from `/lib/firmware/`. If the hashes differ, obtain the matching signed pair before continuing. Keep the checks enabled.

## 2. Build and verify on the host

From the repository root, run the following commands. No serial device or live network interface on the UF-WIFI is needed.

```sh
bash openwrt/build.sh --download
python3 -B openwrt/gpon/guarded.py verify
bash scripts/test.sh --full
bash openwrt/build.sh --recheck
```

- `--download` fetches missing archives. After the first build, omit it to reuse cached sources without downloading anything.
- `--full` includes the image, device tree, serial transfer and radio tests. Run `bash scripts/test.sh` alone for the source-only suite.
- `--recheck` rebuilds in the work directory and compares all three outputs with the previous build. It leaves the existing outputs in place.
- The build defaults to six parallel jobs. Set `JOBS` when running the build script to change that limit.

| Output | Purpose |
| --- | --- |
| `openwrt/UF-WIFI-RAM.uImage` | RAM-only Linux image with a built-in initramfs and appended device tree |
| `openwrt/UF-WIFI.dtb` | The exact device tree embedded in the image |
| [SHA256SUMS](SHA256SUMS) | Hashes of both outputs |

A regular build regenerates the checksum file. Use `git diff HEAD -- openwrt/SHA256SUMS` to compare against the committed reference. Investigate any differences before a hardware test. The upstream device tree emits a known `unit_address_vs_reg` warning for `/soc`.

## 3. Prepare a bench session

**Keep the fiber disconnected.** Use only a verified board revision, a previously validated UART connection and the original power supply. Do not power the board from the USB serial adapter or handle an exposed board while it is energized. This project does not establish the electrical state of the optical transmitter.

The USB serial adapter must have a stable symlink under `/dev/serial/by-id/` pointing to a `ttyUSB` character device. Set `UF_SERIAL` to the full symlink path of the verified adapter. The loader needs exclusive serial access, `fuser` and the `sb` command from lrzsz. The console uses 115200 baud, 8N1 and no flow control.

**Use the next command only at the idle `9607C/9603C#` U-Boot prompt.** Close other serial programs first. Do not run this command against a Linux shell.

```sh
python3 -B openwrt/gpon/guarded.py boot-ram
```

The [loader](boot.py) checks the U-Boot version, memory map and autostart setting. It transfers the image with YMODEM, checks the header and RAM CRC, and boots from RAM. A normal restart without interrupting U-Boot returns to the installed firmware. Never use this image to update flash.

## 4. Inspect the running board

Leave the radio disabled for the guarded diagnostics. Use `status` only after the matching RAM image has booted. These commands operate from the host.

```sh
python3 -B openwrt/gpon/guarded.py status --save
python3 -B openwrt/gpon/features.py --live
```

The status check compares the live device tree, pin ownership and GPIO mask with the expected values before taking three readings. It saves parsed readings under `private/reports/`. Exit status 2 indicates incomplete or unstable GPON readings. See the [field guide](gpon/README.md) for interpretation.

- Add `--ubus load` to the status command once per boot to start the optional local service in tmpfs. Use `--ubus check` for later comparisons.
- Add `--ethernet` only with a single direct Ethernet cable to the PC and `UF_NIC` set to that dedicated interface. The test checks the learned port and IPv6 link-local addresses before sending three local pings. It does not configure addresses, DHCP or routes.
- Omit `--live` from the feature inventory to inspect only the image on the host.

## 5. Test Wi-Fi separately

The [radio profile](wifi/wireless) starts disabled and contains no key. It targets Brazil, 2.4 GHz channel 1, HT20 and WPA2-CCMP. Only use the profile where those settings are permitted. Live GPON diagnostics require the radio to remain disabled.

| Board console command | Action |
| --- | --- |
| `uf-check` | Report the board, memory, interfaces and basic radio checks |
| `phy-status` | Read the four Ethernet PHYs |
| `uf-ap check` | Check the MT7603 identity, calibration data and bridge |
| `uf-ap on` | Request a passphrase without echo and start the AP on `br-lan` |
| `uf-ap off` | Disable the radio and remove the key from the volatile profile |

The AP expects an upstream router to provide DHCP, DNS and internet access. The [host helper](activate.py) is optional. It expects a private, owner-only file at `private/UFiber-AP.txt` containing one line starting with `Wi-Fi password`, two spaces and a 12–63 character key made of ASCII letters, digits, underscores or hyphens. Keep this file private. You can use the board prompt instead to avoid saving the key.

Read the [bench report](BENCH.md) before interpreting a link, visible SSID or driver response as a successful connectivity test.
