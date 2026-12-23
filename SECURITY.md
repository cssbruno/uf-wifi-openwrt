# Security

This is experimental bench firmware. Do not use it on a production network. Only the latest version on `main` receives fixes.

## Report a vulnerability

Do not describe the vulnerability in a public issue. Open an issue that only asks for a private contact, and wait for a reply before sharing details.

Never attach passwords, private keys, serial numbers, MAC addresses or flash dumps.

## Known limits

- The LuCI certificate is self-signed and changes on every boot. Check its fingerprint on the serial console, as described in [recovery](docs/bench/RECOVERY.md#accessing-luci).
- Each build workspace generates its own LuCI password in `private/`. The image contains its hash, so do not share images you build.
