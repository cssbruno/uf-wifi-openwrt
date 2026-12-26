# Tuning

What was changed for speed, and what it saves. The numbers are **instructions in a virtual kernel**. They do not count the waits for memory, so they say nothing about the rate of the real board.

## Each frame

| Change | Effect | Test |
| --- | --- | --- |
| Received TCP frames are not merged ([router.py](../../openwrt/router.py)) | 2,700 instead of 6,740 per forwarded LAN frame | [forward](../../tests/perf/test_forward.py) |
| [flowtable](../../openwrt/gpon/flowtable.patch): uploads skip the PPPoE and VLAN devices | 2,540 instead of 3,660 with PPPoE on a VLAN | [forward](../../tests/perf/test_forward.py) |
| [fastpath](../../openwrt/gpon/fastpath.patch): shorter lookup, no needless NAT checksum work | 2,108 instead of 2,452 | [fastpath](../../tests/driver/test_fastpath.py) |
| [memcmp](../../openwrt/gpon/memcmp.patch): compares words, not bytes | 9% less per forwarded frame | [memcmp](../../tests/driver/test_memcmp.py) |
| [memmove](../../openwrt/gpon/memmove.patch): moves both MAC addresses at once | 17 instead of over 90 per tag | [memmove](../../tests/driver/test_memmove.py) |
| [dsa-receive](../../openwrt/gpon/dsa-receive.patch): LAN frames skip a queue | With memmove, 2,980 instead of 3,230 | [dsa](../../tests/driver/test_dsa_receive.py) |
| [gmac-queue](../../openwrt/gpon/gmac-queue.patch): no queue above the transmit ring | 235 less, 9% | [rings](../../tests/driver/test_rings.py) |
| `DEBUG_SECTION_MISMATCH` and `HIGHMEM` are off | 5% less, plus about 210 per frame for its buffers | [config](../../tests/image/test_config.py) |
| Compiled with `-O2` for interAptiv, without MIPS16 | 3% less in the kernel. Hashing 35% and compression 22% less in the programs, which are 13% larger | |

## Ethernet and fiber drivers

| Change | Effect | Test |
| --- | --- | --- |
| [gmac-rx](../../openwrt/gpon/gmac-rx.patch): makes the frame's record on arrival | 11% less per received frame, 2.7 waits for memory instead of 10.9 in a cache model | [gmac_rx](../../tests/driver/test_gmac_rx.py) |
| [gmac-tx](../../openwrt/gpon/gmac-tx.patch): reads each descriptor once | 900 instead of 1,024 per sent frame | [gmac_tx](../../tests/driver/test_gmac_tx.py) |
| [gmac-hash](../../openwrt/gpon/gmac-hash.patch): the driver hashes the connection | 72 instead of 1,409 | [gmac_hash](../../tests/driver/test_gmac_hash.py) |
| [gmac-doorbell](../../openwrt/gpon/gmac-doorbell.patch): one signal for up to eight frames | 16,258 instead of 196,500 in the test | [rings](../../tests/driver/test_rings.py) |
| [passing](../../openwrt/gpon/passing.patch) and [gmac-passing](../../openwrt/gpon/gmac-passing.patch): a forwarded payload is not written back again | 6 cache lines instead of 48 | [passing](../../tests/driver/test_passing.py) |
| [cache-lines](../../openwrt/gpon/cache-lines.patch): fixed 32-byte cache lines | 346 instead of 488 per receive buffer | [cache_lines](../../tests/driver/test_cache_lines.py) |
| [pon-tx](../../openwrt/gpon/pon-tx.patch): prepares fiber frames outside the lock | 356 instead of 396, plus 65 less in locks | [pon_tx](../../tests/driver/test_pon_tx.py) |
| [onu-receive](../../openwrt/gpon/onu-receive.patch): removes both tags in one step | 450 less with a customer VLAN, 170 without | [onu_receive](../../tests/driver/test_onu_receive.py) |

## Waiting

| Change | Effect | Test |
| --- | --- | --- |
| [pon-queue](../../openwrt/gpon/pon-queue.patch): shorter queue for uploads | 86 ms instead of 240 ms at 20 Mbit/s, with the line as full | [pon_slow](../../tests/driver/test_pon_slow.c) |
| [pon-short](../../openwrt/gpon/pon-short.patch): short frames pass a full upload | None lost, 105 ms at most | [pon_short](../../tests/driver/test_pon_short.c) |
| Wi-Fi interrupt and sender on the second core ([uf-router](../../openwrt/gpon/uf-router)) | 0.13 ms wait instead of 0.65 ms under load | |
| `SCHED_SMT` | Fills both cores before it doubles up on one | [config](../../tests/image/test_config.py) |

## Connections, idle time and start

| Change | Effect | Test |
| --- | --- | --- |
| [conntrack](../../openwrt/gpon/conntrack.patch): short keyed hash, simpler firewall rules | 12,740 instead of 18,300 for a new TCP connection, 11,800 instead of 17,330 for a DNS question | [conntrack](../../tests/driver/test_conntrack.py) |
| Idle services start no programs | 2.8 million a second instead of 22.3 million | [idle](../../tests/image/test_idle.py) |
| No fixed pauses at the start | Panel at 3.7 s instead of 4.9 s and Wi-Fi at 4.3 s instead of 6.8 s, on the virtual board | |
| 8 MiB compression window | 93 KB less to read from flash | |

## Fixes found on the way

- [gmac-timer](../../openwrt/gpon/gmac-timer.patch): the timer for a lost interrupt could stay off.
- [gmac-open](../../openwrt/gpon/gmac-open.patch): a frame that arrived during opening could wait for the next one.
- [pon-slow](../../openwrt/gpon/pon-slow.patch): an upload below 6.3 Mbit/s closed the service.

The memory protections of the kernel stay on. Without them it would save less than 1% more.

## Measure it

After a [router build](IMAGES.md):

```sh
UF_QEMU_SYSTEM_MIPS="$(command -v qemu-system-mips)" bash tests/run.sh --perf
```

[test_forward.py](../../tests/perf/test_forward.py) builds a small kernel with the same patches and rules and forwards a connection directly, over a VLAN and over PPPoE. It fails if a frame changes or needs over 0.5% more instructions than recorded (2% outside the fast path). It then keeps 200 connections from different devices open and checks that every answer reaches the right one.

The kernel stays in `work/uf-wifi-build/perf`, about 1.1 GB. Name another folder after `--perf` to move it. The first run compiles the whole kernel. Later ones take under a minute.
