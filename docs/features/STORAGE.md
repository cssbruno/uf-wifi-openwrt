# Storage

The system runs from RAM, and the image never changes. What you change, add or delete outside `/tmp` goes to a separate 5.4 MB file system in flash. [uf-root](../../openwrt/fiber/uf-root) puts it in place at the start.

| Event | What happens |
| --- | --- |
| First start | Used only if it is blank or our own. Otherwise it stays untouched until you erase it on **Software** |
| Three starts that did not finish | The next start leaves your programs and files out, and every page says so. The one after tries again. Three early power-offs count the same |
| Flash full | 192 KB stay reserved, so that the router still starts |
| Update | Settings and files stay. Programs are installed again once the internet works |
| Erase everything | Erases this space too, at the next start. A power cut does not leave remains |

## Good to know

- Settings have their own place, with two copies in turn, so a power cut keeps the last good one.
- A backup has the settings, not your other files.
- The usage counters, the last speed tests and the guests' codes are in `/etc/uf`. They are not in a backup, and **Erase everything** removes them.
- Logs, history and the list of devices stay in RAM, because writing them would wear out the flash.
- Nothing is encrypted.
- `--remove` of the installer does not touch this space. Use **Erase everything** before you give the router away.
