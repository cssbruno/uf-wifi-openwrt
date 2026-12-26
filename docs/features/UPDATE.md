# Update

1. Open **System → Update** and choose the new `UF-WIFI-FIBER-BANK1.uImage`.
2. The page shows the checksums of both images. Confirm.
3. The router writes the image and restarts. The internet goes on during the write.

**Do not cut the power during the write.** Two images do not fit in bank 1, so the new one takes the place of the old. After a power cut the router stays at the boot loader, and you need the [serial console](../INSTALL.md#first-installation).

## Inside

- The file goes in parts of 512 KiB to RAM. [uf-image](../../openwrt/fiber/uf-image.c) checks its name, addresses, size and checksums.
- The first 256 KiB are marked as unfinished first. The blocks follow from the end, and the header is last.
- Every block is read back and tried up to three times. Then the whole image is compared.
- If the write fails, the router goes on from RAM. Every page says so, nothing restarts it, and you can write again.

No update has run on a real board yet. [One test](../../tests/image/test_image_tool.c) cuts the power at every step on a simulated flash, and [another](../../tests/vm/test_update_vm.py) uses the page on the virtual board.
