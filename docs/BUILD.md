# Build

The result is one file with Linux and all programs. Everything is compiled from source, except the firmware of the Wi-Fi chip.

## 1. Prepare the PC

Use Linux on x86-64, an ordinary user and a path without spaces. Install:

- Bash, Python 3.10 or later, GCC, GNU make, binutils, patch, bison, flex, bc and curl
- tar, xz, zstd, bzip2
- The development headers of OpenSSL, ELF and zlib
- `hexdump` and `lrzsz` for the tests and the installation

On Fedora, also `perl-FindBin perl-IPC-Cmd perl-File-Compare perl-File-Copy perl-Thread-Queue perl-Time-Piece perl-JSON-PP`.

**Rust version** — The kernel records the version of the PC's `rustc`, and the build expects 1.100.0 with LLVM 22.1.8. With another version, extract the `rust-1.100.0-1.fc44.x86_64` package into `work/emulation/rust-pinned/` without installing it. The build finds it there. To use another copy, set `MAKEFLAGS="RUSTC=/absolute/path/to/rustc"`.

**Radio files** — If `regulatory.db` and `regulatory.db.p7s` are missing in `work/uf-wifi-build/radio/`, the build copies them from `/lib/firmware/`. Their [hashes](../openwrt/wifi/radio.sha256) must match.

## 2. Write the two passwords

Create two files in `private/installed/`. They must be yours, with mode 0600. Git ignores them.

| File | Contents |
| --- | --- |
| `UF-WIFI-LuCI.txt` | Three lines: `https://192.168.58.1/`, `Username admin` and `Password `, followed by 24 letters, digits, `_` or `-` |
| `UFiber-AP.txt` | A line with `Wi-Fi password`, two spaces and 12 to 63 letters, digits, `_` or `-` |

To get a random panel password, build `--router` once. That creates `private/UF-WIFI-LuCI.txt`, which you can move to `private/installed/`.

**Never publish an image.** The Wi-Fi password is in it as it is. Of the panel password it only has the hash. You can change both on the panel later.

## 3. Build

Run from the repository root. Only the first command uses the network.

```sh
bash openwrt/build.sh --download
bash openwrt/stack/build.sh
bash openwrt/build.sh
```

The second one takes long and about 16 GB, but only once. The result is in `work/uf-wifi-build/fiber-bank/`:

| File | Contents |
| --- | --- |
| `UF-WIFI-FIBER-BANK1.uImage` | The image to [install](INSTALL.md) |
| `UF-WIFI.dtb` | The device tree in it |
| `SHA256SUMS` | Hashes of both |

A new build replaces the three files together. If it is interrupted, the next one restores the old set first.

## Options

| Command | Effect |
| --- | --- |
| `python3 -B openwrt/fiber_bank.py` | Check the built image |
| `bash openwrt/build.sh --recheck` | Build again and compare byte for byte |
| `bash openwrt/build.sh --wan`, `--router` | Build one of the [other images](develop/IMAGES.md) |
| `JOBS=12 bash openwrt/build.sh` | Use 12 parallel jobs instead of six |

The warning `unit_address_vs_reg` for `/soc` is expected.

## Programs built from source

OpenWrt's build system compiles the compiler, the C library and all programs of release 25.12.6.

- [seed.config](../openwrt/stack/seed.config) chooses the packages and compiler options.
- [tree.patch](../openwrt/stack/tree.patch) removes the need for ncurses.
- [rootfs.py](../openwrt/rootfs.py) refuses programs that differ from [userspace.sha256](../openwrt/stack/userspace.sha256).
- [sources.sha256](../openwrt/sources.sha256) has the hash of every archive.
- The kernel patches come from [OpenWrt commit 571bfe7](https://github.com/openwrt/openwrt/tree/571bfe73483f99db2f062eea13222155ab0ee35c), and its options from [kernel.config](../openwrt/kernel.config) and [build.sh](../openwrt/build.sh).
