# Tests

No test needs a router. Run them as an ordinary user.

| Command | What it runs | It needs |
| --- | --- | --- |
| `bash tests/run.sh` | Source tests | GCC, `hexdump` |
| `bash tests/run.sh --full` | Everything on the PC | The image, nft, iproute2, unshare, dnsmasq |
| `bash tests/run.sh --panel` | Pages of the panel, and encrypted DNS if the image was built | `UF_QEMU_MIPS`, `stack/build.sh` |
| `bash tests/run.sh --mips`, `--bridge` | [Programs on emulated MIPS](EMULATION.md#optional-mips-emulation) | `UF_QEMU_MIPS`, the `--router` image |
| `bash tests/run.sh --ipoe`, `--router` | [Internet client and sharing](EMULATION.md) | `UF_QEMU_MIPS`, the `--router` image |
| `bash tests/run.sh --pppoe` | PPPoE on the virtual board, after `build-router.sh` | `UF_QEMU_SYSTEM_MIPS` |
| `bash tests/run.sh --perf` | [Instructions per frame](TUNING.md#measure-it) | `UF_QEMU_SYSTEM_MIPS` |
| `bash tests/vm/build-wan.sh --fiber` | [The installed image](#panel-on-the-virtual-board) | `UF_QEMU_SYSTEM_MIPS` |
| `python3 -B tests/vm/test_vm.py` | [GPON driver in a virtual kernel](VIRTUAL-KERNEL.md) | Both images, `UF_QEMU_MIPS`, `qemu-system-x86_64` |

`UF_QEMU_MIPS` and `UF_QEMU_SYSTEM_MIPS` are the absolute paths of `qemu-mips-static` and `qemu-system-mips`.

- The [contents test](../../tests/image/test_budget.py) checks built images for size, leftover files and private data. It skips an image that was not built.
- The [panel polling test](../../tests/image/test_page.js) needs Node.js and is skipped without it.
- The [offline checker](../../openwrt/offline.py) compares saved records, see [status](../STATUS.md#offline-checks).

## Panel on the virtual board

[test_fiber_bank_vm.py](../../tests/vm/test_fiber_bank_vm.py) starts the packaged image with a simulated flash, radio, driver and provider. It does not test the laser, the GPON hardware, the switch or the real radio. Without a name it runs the main scenes. With one it runs only:

| Name | Scenes |
| --- | --- |
| `lan` | Devices, ports, backup |
| `system` | Undo and restarts |
| `guest` | Guest network, hours, channel, with three simulated stations |
| `lock` | Sign-in and WPA3 |
| `guard` | Attacks from inside the home |
| `open` | Floods, scans, PPTP, FTP, TFTP and UPnP from outside |
| `six`, `six-change`, `six-plain` | IPv6 |

`python3 -B tests/vm/test_extra_vm.py` runs two more scenes, or only the one you name, with several machines on the sockets of the virtual board. Each is a network of its own inside the guest, made by [test_apart.c](../../tests/vm/test_apart.c):

| Name | Scenes |
| --- | --- |
| `tunnels` | Both VPNs, counting and limits, names and ads, dynamic name, speed test, smart queue, lights |
| `sockets` | Smart home, second connection, codes for guests, television, erase |

[test_packages_vm.py](../../tests/vm/test_packages_vm.py) installs programs from its own small server. [test_files_vm.py](../../tests/vm/test_files_vm.py) checks the file system in flash with power cuts, bad starts, an update and a full flash.
