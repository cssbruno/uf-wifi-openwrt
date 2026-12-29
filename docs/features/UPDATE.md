# Update

1. Open **System → Update** and choose the new `UF-WIFI-FIBER-BANK1.uImage`.
2. The page shows the checksums of both images. Confirm.
3. The router writes the image and restarts. The internet goes on during the write.

**Do not cut the power during the write.** Two images do not fit in bank 1, so the new one takes the place of the old. After a power cut the router stays at the boot loader, and you need the [serial console](../INSTALL.md#first-installation).

## Only your own images

With a key of your own, this page refuses every image that you did not sign.

1. On the PC: `python3 openwrt/sign.py --new`. The private key stays in `private/`.
2. Paste the public part under **Only my images**, with the panel password.
3. Sign each new image: `python3 openwrt/sign.py work/uf-wifi-build/fiber-bank/UF-WIFI-FIBER-BANK1.uImage`.

If you lose the key, turn the option off there with the panel password. The installer on the serial console does not look at signatures.

## Inside

- The file goes in parts of up to 512 KiB to RAM. A missing or empty part stops assembly. [uf-image](../../openwrt/fiber/uf-image.c) checks the name, addresses, size and checksums. During recovery the previous file stays available until its replacement passes the checks.
- Before erasing the fiber header, the writer puts a temporary marker in the last 64 KiB sector of bank 1 and reads it back. It then marks the first sector and clears the next three. The reverse pass replaces the temporary marker with the new data or erased padding. The new header goes last.
- The [serial installer](../bench/RECOVERY.md#if-the-router-does-not-start) can recognize a cut during the first erase without a copy of the previous build. This depends on the writer in the running firmware. Updating from an earlier writer still uses that earlier procedure.
- The writer tries each sector up to three times and counts it only after verification. Progress stays below 100% until the full comparison succeeds. Losing contact with the panel leaves the result unknown.
- A damaged image with a recognized fiber header blocks normal restarts and allows a confirmed repair. If the router cannot identify the header and has no record of an interrupted write, the panel blocks the write and directs you to serial recovery.
- If a write is refused and the flash cannot be read, restarts stay blocked. Open the Update page again to check the flash without using the previous result.
- If the first operation fails, the writer compares the entire previous image before reporting that it is intact. If only the final read failed, retrying with the same image compares every byte before reporting success, with zero additional erases. A normal update still rejects an identical image.
- If the first sector loses both its header and the temporary marker, keep the router powered on and retry the same file. Before the write, the panel saves the signature requirement and the file's SHA-256 in RAM. If the settings become unreadable, only the exact same image can use that saved policy. The panel verifies any required signature again. If it still cannot verify the image, use the [serial recovery procedure](../INSTALL.md#first-installation).

The [first update on the board](../bench/RESULTS.md#luci-update-to-9fd78408) used wired HTTPS and verified the new checksum after restart. [One test](../../tests/image/test_image_tool.c) cuts the power at every step on a simulated flash, and [another](../../tests/vm/test_update_vm.py) uses the page on the virtual board.
