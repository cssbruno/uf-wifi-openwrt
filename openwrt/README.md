# Build and run the UF-WIFI RAM image

The only target is the Ubiquiti UF-WIFI rev. 1.0 with an RTL9607C rev. A and 256 MiB of RAM. The build uses the [board device tree](uf-wifi.dts), [kernel configuration](kernel.config) and generic and Realtek patches from [OpenWrt commit 571bfe7](https://github.com/openwrt/openwrt/tree/571bfe73483f99db2f062eea13222155ab0ee35c). The [initramfs builder](ramfs.py) selects big-endian MIPS userspace programs from the OpenWrt 25.12.6 Malta archive. It excludes the Malta kernel and kernel modules.

## 1. Prepare a Linux x86-64 host

Use an unprivileged account and a checkout path without spaces. Install Bash, Python 3.10 or later, GCC, GNU make, binutils, patch, tar, xz, zstd, bison, flex, bc, curl and the OpenSSL and ELF development headers. Install `hexdump` and `lrzsz` for the radio and YMODEM tests.

The build checks the [source archive hashes](sources.sha256) before extraction. It also checks the [radio file hashes](wifi/radio.sha256). If `regulatory.db` and `regulatory.db.p7s` are missing from `work/uf-wifi-build/radio/`, the script copies them from `/lib/firmware/`. If the hashes differ, obtain the matching signed pair before continuing. Keep the checks enabled.

## 2. Build and verify on the host

The first build uses the host OpenSSL CLI and generates a unique local LuCI password in `private/UF-WIFI-LuCI.txt` (mode 0600, outside the release). Preserve this file for byte-for-byte rebuilds. Only the salted password hash enters the firmware. The router generates a fresh TLS key and certificate in RAM on each boot. The LuCI dispatcher, rpcd, HTTPS server and Bootstrap styles come from the pinned rootfs. Only the GPON menu and logout are exposed. The image omits the BPF syscall, BPF JIT and System V IPC to fit the 4 MiB bank.

Use a direct management cable and [LuCI](https://192.168.58.1/). The bridge provides leases in 192.168.58.100–149 with neither a default gateway nor DNS. The HTTPS server binds to 192.168.58.1. The VLAN device stays separate. See [the setup guide](gpon/BANCADA.md).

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

### Optional MIPS emulation

After building the image, install Bubblewrap and a static big-endian MIPS user-mode emulator on a Linux host with unprivileged user namespaces. Run as an ordinary user. If the emulator is outside the search path, set `UF_QEMU_MIPS` to its absolute path.

```sh
UF_QEMU_MIPS="$(command -v qemu-mips-static)" bash scripts/test.sh --mips
```

The suite runs in a separate user and network namespace. The guest sees UID 0 for local ubus access and temporary directories for runtime files. The tests use the verified image's BusyBox shell, UCI, jsonfilter, ucode, ubus daemon and client. The [GPON tests](gpon/test_mips.py) use synthetic driver files and a private Unix socket. The [Wi-Fi and Ethernet tests](test_wifi.py) simulate radio, bridge, netifd and link responses. This checks userspace behavior without booting the kernel or transmitting frames.

To exercise real Linux bridge address changes, install iproute2 with `/usr/bin/ip` and make sure `awk` is available. Use the same unprivileged account.

```sh
UF_QEMU_MIPS="$(command -v qemu-mips-static)" bash scripts/test.sh --bridge
```

The [bridge test](test_bridge.py) checks that only loopback exists in a separate network namespace before creating a temporary bridge. The image's MIPS BusyBox changes its MAC twice and restores the initial address. The host's `ip` tool runs inside that namespace to verify each result. The test uses simulated board paths and carrier readings. It has no access to the PC's network interfaces.

### Optional virtual kernel test

The [driver test](gpon/test_vm.py) compiles the native ONU code with a synthetic switch into a temporary x86-64 guest module. It boots a diskless QEMU guest without a NIC, runs the image's MIPS BusyBox and console editor, and checks the kernel interface through sysfs and `ip link`. Only the guest loads the module. The test checks the controls and teardown without emulating the physical RTL9607C.

Run as an ordinary user with `qemu-system-x86_64`, `qemu-mips-static`, GNU cpio, iproute2, kmod, a C compiler, and a readable x86-64 Linux kernel with matching build headers. It uses `/boot/vmlinuz-$(uname -r)` and `/lib/modules/$(uname -r)/build` by default. Set `UF_GUEST_KERNEL` to another installed kernel release if needed. The guest kernel needs module loading, regmap, IRQ simulation (`CONFIG_IRQ_SIM=y`), IPv4, network namespaces and 802.1Q. For modular 802.1Q the builder uses `modprobe --show-depends` to package the dependencies in the guest. The MIPS shell runs the image's VLAN worker. An x86-64 copy of `ip` handles the guest kernel's native-endian VLAN netlink attributes.

```sh
UF_QEMU_MIPS="$(command -v qemu-mips-static)" python3 -B openwrt/gpon/test_vm.py
```

Expect errors for an unset serial, attempts to open without a usable service, an address conflict and a loopback request during active traffic. The first session checks both explicit grant responses. The second uses another serial, a simulated interrupt and the built-in automatic PLOAM transport. It checks the six-word slot and both ONU-ID registers, rejects explicit grants and exercises 20 failure cases. It verifies Ethernet and VLAN frames through `pon0`, rejects the wrong stream and blocks TX after a simulated service expires.

Two independent Linux IP stacks exchange UDP and TCP payloads over `pon0`, `pon0.600` and the learned `pon0.303`. The test also checks the VLAN worker before and after replacing the service. Look for `Guest pon0.600 IP passed` twice, `Guest pon0.303 IP passed`, `Guest verified VLAN learning` and `UF_ONU_VM_OK`. The guest has no external network connection.

## 3. Prepare a bench session

**Keep the fiber disconnected.** Use only a verified board revision, a previously validated UART connection and the original power supply. Do not power the board from the USB serial adapter or handle an exposed board while it is energized. This project does not establish the electrical state of the optical transmitter.

The USB serial adapter must have a stable symlink under `/dev/serial/by-id/` pointing to a `ttyUSB` character device. Set `UF_SERIAL` to the full symlink path of the verified adapter. The loader needs exclusive serial access, `fuser` and the `sb` command from lrzsz. The console uses 115200 baud, 8N1 and no flow control.

**Use the next command only at the idle `9607C/9603C#` U-Boot prompt.** Close other serial programs first. Do not run this command against a Linux shell.

```sh
python3 -B openwrt/gpon/guarded.py boot-ram
```

The [loader](boot.py) checks the U-Boot version, memory map and autostart setting. It transfers the image with YMODEM, checks the header and RAM CRC, and boots from RAM. A normal restart without interrupting U-Boot returns to the installed firmware. This bench unit uses bank 0 and has no second bootable image. See the [recovery notes](RECUPERACAO.md). Do not use this file with sysupgrade or the vendor updater.

## 4. Inspect the running board

For a local check with no host helper, use the board console after booting the RAM image. Leave the fiber disconnected and the radio off.

```sh
uf-check
uf-gpon init-check
uf-gpon test-reset
uf-gpon diagnose
uf-gpon snapshot
```

`uf-gpon init-check` reads the actual lane 0 mode and MAC reset flags. The [startup guide](gpon/README.md#check-the-startup-state) explains how to interpret each reading. The separate `test-reset` command runs controller initialization entirely in memory with synthetic input. Its success can coincide with `RST_DONE=0` on the physical controller. The [GPON test plan](gpon/README.md#testing-the-reset-writer) includes the optional host check and failure cases.

The GPON summary and JSON snapshot each request a fresh reading. Exit status 2 means the reader could not confirm MAC readiness. The driver withholds downstream fields in that case.

Leave the radio disabled for the guarded diagnostics. Use `status` only after the matching RAM image has booted. These commands operate from the host.

```sh
python3 -B openwrt/gpon/guarded.py status --save
python3 -B openwrt/gpon/features.py --live
```

The status check compares the live device tree, pin ownership and GPIO mask with the expected values before taking three readings. It saves parsed readings under `private/reports/`. Exit status 2 indicates incomplete or unstable GPON readings. See the [field guide](gpon/README.md) for interpretation.

- Add `--init-check` to the status command to check lane 0 mode and compare the reset flags against each sample. The host saves the mode with `--save` and returns status 2 for a non-GPON or unstable mode.
- Add `--ubus load` to the status command once per boot to verify and start the optional service bundled in the RAM image. Use `--ubus check` for later comparisons. The service omits the optional lane mode.
- Add `--ethernet` only with a single direct Ethernet cable to the PC and `UF_NIC` set to that dedicated interface. The test checks the learned port and IPv6 link-local addresses before sending three local pings. It does not configure addresses, DHCP or routes.
- Omit `--live` from the feature inventory to inspect only the image on the host.

To compare clock settings and transmitter controls without driving the pins, run `python3 -B openwrt/gpon/controls.py --digital --save` on the host. It compares three settings with the arguments found in both factory startup routines. The [clock and transmitter checks](gpon/README.md#clock-and-transmitter-checks) explain how to interpret differences. A successful digital read cannot establish GPON clock lock or optical power.

### GPON serial and MAC

Use the [native ONU driver](gpon/README.md#native-onu-identity) at the OpenWrt board console with the fiber disconnected, Wi-Fi off and terminal logging disabled. It has no stock firmware dependency.

```sh
uf-gpon identity set
uf-gpon identity status
uf-gpon identity test
```

The prompts take the assigned ONU serial first and the `pon0` MAC second. Add `serial` or `mac` after `set` to change just one. Use `uf-gpon identity restore` to return to the boot defaults. Console edits are staged in RAM. On this installed bench unit, save from the PC with `python3 -B openwrt/gpon/native_id.py salvar` or use the [persistent editor](gpon/BANCADA.md). The test simulates serial assignment and ranging while the link stays down.

To use the [PC editor](gpon/README.md#edit-from-the-bench-pc) instead, close the terminal on the serial port and run `python3 -B openwrt/gpon/native_id.py set` on the host. The PC verifies the RAM image, board and driver before asking for the two values.

For a [read-only hardware check](gpon/README.md#check-the-controller-and-test-the-serial), run `uf-gpon activation-check`. It shows the lane, reset, clock and burst settings. Expect exit status 2 even after a successful read. This build cannot register or carry traffic on fiber.

### RX and TX in RAM

The [local frame test](gpon/README.md#test-rx-and-tx) requires build `f4bf1f71` or a later build containing `onu_loopback`. The earlier identity image `cd8d87dd` lacks this test. With fiber disconnected and the new image already running, close the serial terminal and run `python3 -B openwrt/gpon/native_id.py rx-tx` from the PC. Leave the serial and MAC unset if you only want to test frame handling. Expect three frames and 3,092 bytes in each direction inside the driver.

### Local identity

After a RAM boot, use the board console with logging and local echo disabled. The [identity editor](uf-id) prompts for each value with echo off. Keep passwords, provider credentials and subscriber identifiers out of these fields.

```sh
uf-id set serial
uf-id set label
uf-id status
```

| Field | What changes | Accepted input |
| --- | --- | --- |
| `serial` | Inventory tag for this session only | 1–40 ASCII letters, digits, periods, underscores or hyphens |
| `label` | Local description of the unit | 1–32 of the same characters, plus internal spaces |
| `lan-mac` | Linux bridge `br-lan`, immediately | Locally administered unicast MAC, six colon-separated hex pairs |
| `ap-mac` | Local Wi-Fi access point on its next start | A separate locally administered unicast MAC |
| `ssid` | Local network name on the next AP start | Same format as `label`. Use a name distinct from the WDS uplink |

The inventory fields leave the factory serial and the ONU identity unchanged. They have no effect on provider registration. The image keeps the profile under `/root/.uf-id` in RAM with owner-only permissions. A reboot discards it. The image verifier rejects any build containing that directory.

Use `uf-id set FIELD` to enter a value and `uf-id clear FIELD` to remove it. Replace `FIELD` with a name from the table. Both `uf-id status` and `uf-check` hide values. Use `uf-id get FIELD` only at a private console to print an override. An active AP advertises its SSID and MAC over the air.

**Stop Wi-Fi with `uf-ap off` before editing any network field.** To change or restore the LAN MAC, start with all four Ethernet ports disconnected. Leave the fiber disconnected. Skip this test if a port is in use. The following commands generate an address, check the result and restore the original address.

```sh
uf-id random lan-mac
uf-id status
uf-id clear lan-mac
```

The editor reads the address back from Linux after each change. Clearing `lan-mac` restores the address saved before the first edit, even after several changes. If another process changed the bridge address, the editor stops.

For a custom access point, run `uf-id set ssid` and optionally `uf-id random ap-mac`. Start either Wi-Fi mode below from the console. The controller checks the SSID and any requested AP MAC during startup. Stopping Wi-Fi keeps these preferences. To return to the defaults, stop Wi-Fi and clear each field you set with `uf-id clear ssid` or `uf-id clear ap-mac`.

## 5. Test Wi-Fi separately

The [radio profile](wifi/wireless) starts disabled and contains no key. It uses Brazil's regulatory domain, 2.4 GHz, HT20 and WPA2-CCMP. Only use the profile where those settings are permitted. Live GPON diagnostics require the radio to remain disabled.

| Board console command | Action |
| --- | --- |
| `uf-check` | Report memory, Ethernet carrier, speed, duplex, packet and error counts, radio checks and Wi-Fi status |
| `phy-status` | Read the four Ethernet PHYs |
| `uf-ap check` | Check the MT7603 identity, calibration data and bridge |
| `uf-ap on` | Start the local AP on channel 1 for a wired uplink |
| `uf-ap repeat` | Start a WDS station and the local AP on the upstream channel |
| `uf-ap status` | Check the AP, bridge membership and any WDS association without printing upstream details |
| `uf-ap off` | Stop both interfaces, remove their generated configuration files and restore the keyless profile |

Use the board console with logging and local echo disabled. Both modes use the same radio and bridge. Run `uf-ap off` before changing modes. The controller keeps the active profile in RAM with owner-only permissions. It attempts to restore the disabled profile on startup errors, timeout or interruption.

### Ethernet uplink

Before any upstream bridge or repeater test, stop the local DHCP and HTTPS services with `/etc/init.d/uf-luci stop` over the UART and check that `pidof dnsmasq` returns no PID. Disconnect the upstream network before rebooting. Then use one LAN cable to an upstream router that provides DHCP, DNS and internet access. Run `uf-ap on` and enter a new passphrase for the local AP. Its default network name is `UFiber-AP`.

The [host helper](activate.py) is optional for wired mode. It uses `uf-ap on --default` and stops before sending the passphrase if you configured a custom SSID or AP MAC. It expects a private, owner-only file at `private/UFiber-AP.txt` containing one line starting with `Wi-Fi password`, two spaces and a 12–63 character key made of ASCII letters, digits, underscores or hyphens. Keep this file private. You can use the board prompt instead to avoid saving the key.

### Experimental WDS uplink

Use an isolated test access point you control. It must accept four-address stations, use WPA2-PSK with CCMP and share a fixed channel and compatible beacon interval with the UF-WIFI. Ordinary Wi-Fi client support alone is insufficient. The upstream router provides DHCP.

**Keep every LAN port disconnected throughout this test.** The bridge has no spanning tree protection. The controller checks all four carriers during startup and on request with `uf-ap status`. It does not monitor cables continuously after startup.

Run `uf-ap repeat` on the board and enter these four values when prompted. Never put passphrases in a command line, report or issue.

| Prompt | Accepted input |
| --- | --- |
| Upstream network | 1–32 ASCII letters, digits, periods, underscores, hyphens or internal spaces. Choose a name different from the local AP |
| Channel | Fixed 2.4 GHz channel from 1 to 11 |
| Upstream WPA2 passphrase | 8–63 ASCII letters, digits, spaces or characters from `._-!@#%+=` |
| New local AP passphrase | 12–63 ASCII letters, digits, underscores or hyphens. Use a different key |

The controller allows up to 40 polls for the AP and station. It checks the selected network, channel, association, WPA2-CCMP, four-address mode and membership of both interfaces in `br-lan`. A successful status only confirms the local link.

To check forwarding, join the local AP from a separate test client with cellular data disabled. Confirm it receives a lease from the upstream router, reaches that router and resolves a hostname. Test internet access only if the isolated network provides it. If the station associates but the client receives no lease, check WDS support at the upstream AP. Run `uf-ap off` and confirm `uf-ap status` reports Wi-Fi disabled when finished.

Read the [bench report](BENCH.md) before interpreting a link, visible SSID or driver response as a successful connectivity test.
