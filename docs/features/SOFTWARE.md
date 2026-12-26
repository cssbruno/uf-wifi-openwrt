# Software

**System → Software** installs programs from OpenWrt's official servers. They and their settings [stay in flash](STORAGE.md) and work without the internet.

- **Space** — About 5 MB, where programs take half their size. The page refuses what does not fit.
- **Kernel modules** — Not possible. Programs that need one are refused.
- **The router's own programs** — Cannot be replaced. [packages.py](../../openwrt/packages.py) fixes their versions.
- **Pages of LuCI** — `luci-app-…` works without a kernel module. Sign out and in again to see it in the menu.
- **SSH** — Install `dropbear`. The user is `root`, with the panel's password.
- **Power cuts** — An order that was interrupted is finished at the next start.
- **Undo and backup** — They include up to 24 program names and about 3 KB of changed settings. Beyond that they only keep the names, and the page says so.

Every list and package needs OpenWrt's signature. A program still runs as root and can do everything, so install only what you trust. The firewall does not open for it.
