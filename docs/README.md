# Documentation

## Start here

| Page | What it covers |
| --- | --- |
| [Build](BUILD.md) | Prepare the PC and build the image |
| [Install](INSTALL.md) | Write it to the router, go back to bank 0 |
| [Use](USAGE.md) | Connect to the provider, find each setting |
| [Status](STATUS.md) | What works, what was tested and how |
| [Recovery](bench/RECOVERY.md) | A router that does not start |

## Features

| Page | What it covers |
| --- | --- |
| [Internet](features/INTERNET.md) | Laser, reconnection, VLANs |
| [Wi-Fi](features/WIFI.md) | Password, guests, hours, channel |
| [Home network](features/NETWORK.md) | Devices, port forwarding, backup and undo |
| [Sockets and extra networks](features/NETWORKS.md) | Smart home, television, second internet, guest codes |
| [VPN](features/VPN.md) | Home from outside, chosen devices, a name on the internet |
| [Names](features/NAMES.md) | `printer.lan`, ads and trackers, encrypted DNS |
| [Usage and speed](features/TRAFFIC.md) | Traffic, quality, speed test, smart queue |
| [Security](features/SECURITY.md) | Firewall, sign-in and the choices of the Security page |
| [IPv6](features/IPV6.md) | IPv6 for the LAN |
| [Software](features/SOFTWARE.md) | Packages from OpenWrt's servers |
| [Storage](features/STORAGE.md) | What stays in flash, and what a bad start does |
| [Update](features/UPDATE.md) | New versions from the panel |
| [Panel](features/PANEL.md) | Menus, history, diagnostics, front lights, languages |

## Development

| Page | What it covers |
| --- | --- |
| [Images](develop/IMAGES.md) | The three images and what differs |
| [Tests](develop/TESTS.md) | Which command runs what |
| [Emulated MIPS](develop/EMULATION.md) · [Virtual kernel](develop/VIRTUAL-KERNEL.md) | How those tests work |
| [Console](develop/CONSOLE.md) | Commands on the router |
| [Internet client](develop/INTERNET-CLIENT.md) | DHCP, PPPoE and sharing in detail |
| [Tuning](develop/TUNING.md) | Each speed change and its effect |

## GPON driver

| Page | What it covers |
| --- | --- |
| [Overview](../openwrt/gpon/README.md) | The driver and its rules |
| [Identity](driver/IDENTITY.md) · [OMCI](driver/OMCI.md) · [Services](driver/SERVICES.md) | From the serial number to a provider's service |
| [Data path](driver/DATA-PATH.md) · [Second receive ring](driver/RX-RING.md) | Frames, queues and DMA |
| [Laser](driver/LASER.md) · [Transceiver](driver/TRANSCEIVER.md) · [Reset](driver/RESET.md) | Light, calibration and start-up |
| [Readings](driver/READINGS.md) | What each `uf-gpon` command shows |
| [Factory firmware](driver/FACTORY.md) | What the original software does |

## Bench and planning

| Page | What it covers |
| --- | --- |
| [Bench guides](bench/README.md) | Test procedures and saved records |
| [Results](bench/RESULTS.md) | Every measurement so far |
| [Laser pins](bench/LASER-PINS.md) | What each pin does |
| [Roadmap](planning/ROADMAP.md) · [Backlog](planning/BACKLOG.md) ([CSV](planning/BACKLOG.csv)) | What is still open |
| [Attempt template](planning/ATTEMPTS.csv) | Form for a new test |
| [Related projects](RELATED-PROJECTS.md) · [Licensing](LICENSING.md) | Sources and licenses |
