# Security

This is experimental firmware. Do not use it on a network that others depend on. Only the latest version on `main` receives fixes.

## Report a vulnerability

Do not describe the vulnerability in a public issue. Open an issue that only asks for a private contact, and wait for a reply before sharing details.

Never attach passwords, private keys, serial numbers, MAC addresses or flash dumps.

## Known limits

- The LuCI certificate is self-signed and changes on every boot. Check its fingerprint on the serial console, as described in [recovery](docs/bench/RECOVERY.md#accessing-luci).
- The image contains your Wi-Fi passphrase and the hash of the panel password, so do not share images you build.
- An update from the panel is checked for damage, not for its origin. Install only images that you built.
