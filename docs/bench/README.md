# Bench

Procedures for tests on the board, and how to read what they record. **Keep the fiber disconnected unless a step says otherwise.** Start with [recovery](RECOVERY.md), so that you can always get back in.

## Use the board

| Page | What it covers |
| --- | --- |
| [Console, optical test and VLANs](CONSOLE.md) | Connect safely, and what to check before the light |
| [Readings on the board](READINGS.md) | What each counter of the driver means |
| [Laser pins](LASER-PINS.md) | What each pin does to the laser |
| [Recovery](RECOVERY.md) | A router that does not start |

## Prepare the open tests

The numbers are those of the [backlog](../planning/BACKLOG.md).

| Tests | Page |
| --- | --- |
| GPON-01 to 12 | [Board and transceiver](PREPARE-BOARD.md) |
| GPON-13 to 15 | [Reset and interrupts](PREPARE-RESET.md) |
| GPON-16 to 18 | [Descriptors, queues and isolation](PREPARE-QUEUES.md) |
| GPON-19 to 24 | [OLT, instrumentation and service](PREPARE-SERVICE.md) |
| GPON-25 to 29 | [Network and recording of results](PREPARE-NETWORK.md) |

## Records

| Page | What it covers |
| --- | --- |
| [Checks on the PC](OFFLINE-CHECKS.md) | Compare saved records without a board |
| [Results](RESULTS.md) | Every measurement so far |
