# Documentation

Start with [build and install](../openwrt/README.md) to produce the image, or [project status](STATUS.md) to see what works.

## Guides

| Document | Use it to |
| --- | --- |
| [Build and install](../openwrt/README.md) | Build the image, install it in bank 1, update it and run the tests |
| [Use the router](USAGE.md) | Open the panel, connect to the provider and find each setting |
| [GPON driver](../openwrt/gpon/README.md) | Look up the driver, its commands, registers and tests |
| [Licensing](LICENSING.md) | Check which license covers each file |
| [Related projects](RELATED-PROJECTS.md) | See what other GPON projects taught us and what is still missing |

## Bench

| Document | Use it to |
| --- | --- |
| [Bench guide](bench/BENCH-GUIDE.md) | Compare saved records of tests and read the bench procedures |
| [Preparation](bench/PREPARATION.md) | Prepare each GPON test before connecting the board |
| [Laser control pins](bench/LASER-PINS.md) | See what each pin does to the laser and how it was found |
| [Results](bench/RESULTS.md) | See what was measured, on hardware and in emulation |
| [Recovery](bench/RECOVERY.md) | Get back into a router that does not start |

## Planning

| Document | Use it to |
| --- | --- |
| [Roadmap](planning/ROADMAP.md) | Follow the checklist up to the GPON connection |
| [Backlog](planning/BACKLOG.md) | Read the 29 open items ([CSV](planning/BACKLOG.csv)) |
| [Attempt template](planning/ATTEMPTS.csv) | Record a new test attempt |

The recorded data that the tests read is in [`tests/data/`](../tests/data). The example files are in [`openwrt/examples/`](../openwrt/examples).
