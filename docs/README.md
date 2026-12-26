# Documentation

Start with [build and run](../openwrt/README.md) to produce an image, or [project status](STATUS.md) to see what works.

## Guides

| Document | Use it to |
| --- | --- |
| [Build and run](../openwrt/README.md) | Build the image, run the emulated tests and boot from RAM |
| [Use the running board](USAGE.md) | Open LuCI, run diagnostics and set the local identity and Wi-Fi |
| [GPON driver](../openwrt/gpon/README.md) | Look up the driver, its commands, registers and tests |
| [Licensing](LICENSING.md) | Check which license covers each file |
| [Related projects](RELATED-PROJECTS.md) | See what other GPON projects taught us and what is still missing |

## Bench

| Document | Use it to |
| --- | --- |
| [Bench guide](bench/BENCH-GUIDE.md) | Follow the bench procedures. The recovery kit ships it as its README |
| [Preparation](bench/PREPARATION.md) | Prepare each GPON test before connecting the board |
| [Laser control pins](bench/LASER-PINS.md) | Measure TXDIS and TXPWR with a multimeter before any optical work |
| [Results](bench/RESULTS.md) | See what was measured, on hardware and in emulation |
| [Recovery](bench/RECOVERY.md) | Get back into a unit that does not boot |

## Planning

| Document | Use it to |
| --- | --- |
| [Roadmap](planning/ROADMAP.md) | Follow the checklist up to the GPON connection |
| [Backlog](planning/BACKLOG.md) | Read the 29 open items ([CSV](planning/BACKLOG.csv)) |
| [Attempt template](planning/ATTEMPTS.csv) | Record a new test attempt |

The recorded data that the tests read is in [`tests/data/`](../tests/data). The example files are in [`openwrt/examples/`](../openwrt/examples).
