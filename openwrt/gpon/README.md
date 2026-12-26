# RTL9607C GPON driver

Linux driver for the fiber side of the UF-WIFI. It uses no Ubiquiti or Realtek binary.

| Part | Files |
| --- | --- |
| Monitor, read only | [rtl9607c_gpon.c](rtl9607c_gpon.c), in the [switch driver](dsa.patch) |
| `pon0` interface | [rtl9607c_onu.c](rtl9607c_onu.c) |
| Controller | [rtl9607c_controller.c](rtl9607c_controller.c), [rtl9607c_channel.h](rtl9607c_channel.h) |
| Laser, only in the router image | [rtl9607c_fiber.c](rtl9607c_fiber.c), [rtl8290_start.h](rtl8290_start.h) |
| Kernel changes | `*.patch`, see [tuning](../../docs/develop/TUNING.md) |

## Rules

- Light is blocked until the provider authorizes the ONU.
- A shutdown that is not confirmed blocks the next start.
- Frames of an old session never pass in a new one.
- Only granted VLANs pass, and the fiber never joins the LAN bridge.
- Unknown chip revisions are refused.

## Guides

| Page | What it covers |
| --- | --- |
| [Readings](../../docs/driver/READINGS.md) | Every `uf-gpon` command and field |
| [Identity](../../docs/driver/IDENTITY.md) | Serial, MAC, modes, VLANs and registration |
| [OMCI](../../docs/driver/OMCI.md) | The provider's management channel |
| [Services](../../docs/driver/SERVICES.md) | From the provider's settings to a connection |
| [Data path](../../docs/driver/DATA-PATH.md) | Sending and receiving frames |
| [Second receive ring](../../docs/driver/RX-RING.md) | Sharing the Ethernet engine |
| [Laser](../../docs/driver/LASER.md) | Who turns the light on, and what blocks it |
| [Transceiver](../../docs/driver/TRANSCEIVER.md) | RTL8290 status, calibration and power |
| [Reset](../../docs/driver/RESET.md) | Starting the GPON controller |
| [Factory firmware](../../docs/driver/FACTORY.md) | What the original software does |
