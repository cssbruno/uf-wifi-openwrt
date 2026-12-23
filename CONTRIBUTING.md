# Contributing

## Before you start

Test with the fiber disconnected. Read [project status](docs/STATUS.md) and pick an open item from the [backlog](docs/planning/BACKLOG.md).

## Never publish private data

Leave these out of issues, commits and attachments:

- Raw logs and flash dumps
- Passwords, private keys and SLIDs
- MAC addresses and serial numbers
- Optical calibration data

Git ignores `private/` and `work/`. Keep local data there.

## Report a result

Include the board revision, the image CRC32 or SHA-256, what you expected and what happened. Say whether the test ran on hardware, in QEMU or on the PC. A simulated result does not prove hardware behavior.

## Change the code

Run the source tests, which need no board or downloads:

```sh
bash scripts/test.sh
python3 -B scripts/check_backlog.py
python3 -B scripts/test_backlog.py
```

After changing the image, also run `bash scripts/test.sh --full`. See [build and run](openwrt/README.md) for the emulated tests.

Start new source files with an SPDX line, normally `SPDX-License-Identifier: GPL-2.0-only`. By contributing, you agree to license your work under the license that covers the file. See [licensing](docs/LICENSING.md).

## Change the documentation

- Put project documents under [docs/](docs/README.md). Component guides stay next to their code.
- Update `BACKLOG.md` and `BACKLOG.csv` together. The checker compares them word for word.
- Keep the line numbers in `ROADMAP.md` stable, because the backlog links to them.
- After editing `BENCH-GUIDE.md` or `ROADMAP.md`, rebuild the kit with `python3 -B scripts/bench_kit.py`. Record its new size and SHA-256 in the current report. Then run `python3 -B scripts/check_backlog.py --artefatos`. This needs a built image.
