# Console

The serial console needs no login. None of these commands prints a password.

| Command | What it shows or does |
| --- | --- |
| `uf-check` | Memory, Ethernet links and counters, radio and Wi-Fi |
| `phy-status` | The four Ethernet ports |
| `uf-gpon diagnose` | Summary of the GPON controller, see [all readings](../driver/READINGS.md) |
| `uf-gpon snapshot` | The same as JSON |
| `uf-settings status` | Which settings are saved |
| `uf-settings erase` | Erases everything saved. Follow it with `reboot` |

`uf-gpon` ends with 2 when a reading is complete but the controller is not ready, and with 1 when it could not read.
