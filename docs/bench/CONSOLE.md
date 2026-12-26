# Console, optical test and VLANs

## Console with character filter

Use `python3 scripts/console.py` with Python 3, pySerial, `fuser` and only one CP2102 connected to the PC. The terminal opens at 115200, 8N1, without flow control. If `UF_SERIAL` is set, it must point to the only CP2102 detected. The terminal checks read and write permission and checks the adapter target again after the busy query. Confirm which board the cable is connected to before typing any command.

The filter removes color sequences such as `␛[m` and marks decoding failures with `[RX error]`. It does not recover corrupted bytes. If the warning persists, note whether it begins during startup or only after entering Linux. Exit with **Ctrl+]** before using the installer.

Record the two phases separately. Leave the phase that did not appear as **not observed**. A gap prevents concluding that the whole startup was readable. Omit serial numbers, addresses and credentials.

| Phase | Reference for identifying the phase | First RX failure and time since the start | Result |
| --- | --- | --- | --- |
| U-Boot | Loader banner or its own prompt | Not observed | Not observed |
| Linux | Kernel messages or system prompt | Not observed | Not observed |

The port also has to be free and yours. If the terminal reports no permission, confirm that `UF_SERIAL` names the right adapter. On Fedora, an administrator can give the current user access until the adapter is unplugged:

```sh
sudo setfacl -m "u:$(id -u):rw" "$UF_SERIAL"
```

If the port is in use, close the other terminal first. The tools do not end other programs. A check that takes more than three seconds, warns or fails leaves the use of the port unconfirmed, and the tools stop.

## Before the optical test

The [Broadband Forum](https://www.broadband-forum.org/certifications/bbf-247-gpon-onu-certification) classifies the MitraStar GPT-2741GNAC as an ONU. It can serve as a reference for the technician. To register the UF-WIFI, the other end needs an identified and authorized GPON test OLT.

[Ubiquiti](https://dl.ui.com/qsg/UF-WIFI/UF-WIFI_EN.html) warns against direct connection to the UF-GP-B+ and UF-GP-C+ modules. Do not look into the end of the fiber or the module.

For the next step, record the OLT model, the meter model, the power in dBm at the attenuated output of the bench and the ability to measure ONU bursts. The [laser pins](LASER-PINS.md) page says what is known about TXDIS and TXPWR. The product's power range does not define the values of the internal registers. Do not send passwords or subscriber identifiers.

## Check the factory optical profile

Run `uf-gpon optics` on the console.

Two verified copies mean that the factory files of the board itself passed the integrity checks and are identical. The driver compares each 4 KiB block between the two reads of the partition. If any block changes, it discards the profile. The temporary 240 KiB copy is erased at the end of the check. The driver keeps the validated data in private memory. This query does not write to flash and does not change the laser.

A clock or burst *override* means that the forced control selector is active. The value of the selector does not measure frequency or emission.

## VLANs of the fiber

The image configures VLAN **600** on `pon0.600` at every startup. The `gpon_wan` interface stays outside the local network, without an IP and with startup disabled until GPON service exists. The four Ethernet connectors remain on the LAN.

On the panel, **Internet** holds the VLAN of the connection, and **GPON → Advanced options** up to eight others from 1 to 4083. Both stay in flash. The switch reserves the IDs 4084 to 4094.

Each service admits up to 17 distinct VLANs between 1 and 4083. Creating the interface on the panel does not authorize traffic. The controller needs to receive the session list and specific permission for untagged or priority-only frames. The driver discards unauthorized VLANs, stacked tags and 802.1ad tags in both directions.

When the service ends, the driver disables the VLAN interfaces that were in use. The interfaces created by the image stay disabled even if the following session allows the same ID. The IP address may remain configured and an open TCP connection may still occupy the local port. Before re-enabling the interface, close the connections from the previous test, confirm the new authorization and check the network configuration. The driver also prevents connecting `pon0` and its VLANs to the LAN bridge.

**Automatic and manual** is the initial option. Every five seconds, the service combines the list with up to eight VLANs seen in the frames of an active GPON session. When the session ends, the service removes the inactive interfaces it created only by detection. **Manual only** keeps the extras from the list and 600. The service does not choose the internet VLAN. A name and a priority for each VLAN are explained in the [guide of the image](../features/INTERNET.md#laser).

The manager checks the interface index before removing it. If another interface has been created with the same name and a new index, it preserves it. Avoid changing the interfaces manually during the list update.

In the failure simulation, check the three moments separately.

| Moment | Evidence to record |
| --- | --- |
| Before the failure | Service generation, VLAN in use, route to the test peer and bidirectional traffic. |
| During the failure | Interface disabled, absence of the route and no delivery of new datagrams to the peer. |
| After the new provisioning | New generation, VLAN still disabled and traffic confirmed only after re-enabling and opening a new connection. |

The detector only counts frames of the current data session. It sends no probes and does not change the VLAN. A list with several IDs does not say which of them carries the internet.

The provider may ask for a registration identifier, the GPON password or SLID. [Recommendation G.984.3, appendix VI](https://www.itu.int/rec/T-REC-G.984.3-201401-I/en) describes how it is used. Type it on **Internet** as ten visible ASCII characters without spaces, or as twenty hexadecimal digits. Never put it in the serial or MAC fields. The provider has to confirm the method and the format.
