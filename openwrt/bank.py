"""Write the PPPoE or the fiber image to bank 1 over the serial cable, or remove it.

Bank 0 keeps the installed firmware and stays the boot choice until every byte
of bank 1 has been read back. The header goes last. The two settings blocks are
never written by an install or an update.
"""
import json
import os
import re
import sys
import zlib

import image
from verify import check

HERE = image.HERE
NAME = b'UF-WIFI PPPOE ON LAN4 BANK 1'
FIBER = b'UF-WIFI FIBER BANK 1'
FIELD = b'UF-WIFI RECEIVE FIELD BANK 1'
FIELD_CRC = 0x19c165dd		# Its 4 MiB area. The file itself is c5bf02e8
K0, K1, KSIZE, BLOCK = 0x80000, 0x1030000, 0x400000, 0x40000
SIZE = 39 * BLOCK		# Bank 1 space, up to 0x19f0000
SLOTS, SLOT = (0x1a10000, 0x1a20000), 0x10000
MAGIC = b'UFCONF1\0'
INSTALLED = (4110823, 0x9c457380)	# Bank 0, see docs/bench/RESULTS.md
BLANK = b'\xff'
# RAM that the bench unit's loader leaves free, after an image of up to 8 MiB.
EMPTY, READBACK, MARKER = 0x82800000, 0x82840000, 0x82880000
MARK = b'UF-WIFI INSTALL\0'.ljust(BLOCK, BLANK)
RECEIVER = b'UF-WIFI receive-only test available, laser blocked, one start per boot'
LINE = b'UF-WIFI fiber line available, laser off until ordered'


def crc(data):
    return zlib.crc32(data)


NOTHING = crc(BLANK * BLOCK)


def settings(c, names):
    import persistent as p
    reply = c.query('printenv '+' '.join(names)).replace(b'\r', b'').split(b'\n')[1:-1]
    values = dict(row.split(b'=', 1) for row in reply if b'=' in row)
    check(len(reply) == len(names) and set(values) == {n.encode() for n in names}, p.MESSAGE)
    return {k.decode(): v.decode() for k, v in values.items()}


def selected(c):
    choice = settings(c, ('sw_active', 'sw_commit', 'sw_tryactive'))
    check(choice['sw_active'] == choice['sw_commit'] in ('0', '1') and
          choice['sw_tryactive'] == '2', 'Unexpected boot choice. Nothing was written.')
    return int(choice['sw_active'])


def layout(c):
    """Everything this tool relies on, read before the first write."""
    import persistent as p
    for expected in (
            {'img0_kernel': '94080000', 'img1_kernel': '95030000'},
            {'fl_kernel1': '80000', 'fl_kernel2': '1030000', 'fl_kernel1_sz': '400000', 'fl_kernel2_sz': '400000'},
            {'b0': 'setenv bootargs ${bootargs_base} ${mtdparts0} ${rst2dfl_flg}; bootm ${img0_kernel}',
             'b1': 'setenv bootargs ${bootargs_base} ${mtdparts1} ${rst2dfl_flg}; bootm ${img1_kernel}'},
            {'bootcmd': 'if itest.s ${sw_tryactive} == 2; then run boot_by_commit;else run boot_by_tryactive;fi',
             'boot_by_commit': 'if itest.s ${sw_commit} == 0;then run set_act0;run b0;else run set_act1;run b1;fi'},
            {'bootdelay': '1'}):
        check(settings(c, tuple(expected)) == expected,
              'The boot options differ from the bench board. Nothing was written.')
    p.checked(c, 'sf probe 0')
    p.match_crc(c, p.BASE, 0x40000, 0x9a932ef4)			# U-Boot
    p.match_crc(c, p.BASE + K0, *INSTALLED)
    check(b'OK' in p.checked(c, 'iminfo 94080000'), 'The firmware in bank 0 does not match. Nothing was written.')
    help_text = c.query('help sf') + c.query('help saveenv')
    check(b'sf update addr offset len' in help_text and
          b'saveenv - save environment variables to persistent storage' in help_text,
          'Unexpected U-Boot. Nothing was written.')


def neighbours(c, slots=True):
    """Checksums of all flash outside the image space and the loader's options."""
    import persistent as p
    # No read crosses the 16 MiB address boundary.
    parts = [(0x44000, 0x3c000), (K0, KSIZE), (0x480000, 0x600000), (0xa80000, 0x580000),
             (0x1000000, 0x30000), (K1 + SIZE, SLOTS[0] - K1 - SIZE), (0x1a30000, 0x5b0000), (0x1fe0000, 0x20000)]
    if slots:
        parts.append((SLOTS[0], 2 * SLOT))
    return [p.read_crc(c, p.BASE + at, size) for at, size in parts]


def blocks(c):
    import persistent as p
    return [p.read_crc(c, p.BASE + K1 + pos, BLOCK) for pos in range(0, SIZE, BLOCK)]


def padded(blob):
    return blob.ljust(-(-len(blob) // BLOCK) * BLOCK, BLANK)


def wanted(blob):
    """Checksum of each block of the image space once the image is in place."""
    full = padded(blob)
    parts = [crc(full[pos:pos+BLOCK]) for pos in range(0, len(full), BLOCK)]
    return parts + [NOTHING] * (SIZE // BLOCK - len(parts))


def recognize(c, now, target, known=()):
    """Refuse any content that this tool or the field installer did not write."""
    import persistent as p
    if now == target:
        return 'current'
    if all(v == NOTHING for v in now):
        return 'blank'
    if now[0] == crc(MARK):
        return 'interrupted'
    info = c.query('iminfo 95030000', 20)
    whole = re.search(rb'Checksum.*OK', info, re.I)
    if whole and FIELD in info and all(v == NOTHING for v in now[KSIZE//BLOCK:]) and \
            p.read_crc(c, p.BASE + K1, KSIZE) == FIELD_CRC:
        return 'field'
    if whole and (NAME in info or FIBER in info):
        return 'older'
    # The power failed while the first block was changing.
    check(all(v in (NOTHING, *target, *known) for v in now[1:]),
          'Bank 1 holds unknown content. Nothing was written.')
    return 'interrupted'


def known_blocks(path):
    """Block checksums of the images on this PC that can be in bank 1."""
    # Images of earlier versions stay in work/uf-wifi-build/older.
    built = HERE.parent/'work/uf-wifi-build'
    others = [built/'wan/UF-WIFI-WAN.uImage', built/'fiber-bank/UF-WIFI-FIBER-BANK1.uImage',
              *sorted((built/'older').glob('*.uImage'))]
    return [v for file in (*others, path) if file.is_file() for v in wanted(file.read_bytes())]


NOTE = 'bank1-blocks.json'


def remembered(folder):
    """Checksums of the last recognized bank 1, noted before it was changed."""
    try:
        note = json.loads((folder/NOTE).read_text())
    except (OSError, ValueError):
        return []
    return note if isinstance(note, list) and all(type(v) is int for v in note) else []


def remember(folder, now):
    """A rebuild replaces the old image on this PC. If the power then fails
    while the first block changes, only this note still identifies the rest."""
    pending = folder/(NOTE+'.new')
    with pending.open('w') as file:
        json.dump(now, file)
        file.flush()
        os.fsync(file.fileno())
    pending.replace(folder/NOTE)


def check_slots(c):
    import persistent as p
    for at in SLOTS:
        check(p.read_crc(c, p.BASE + at, SLOT) == crc(BLANK * SLOT) or
              p.read_crc(c, p.BASE + at, 8) == crc(MAGIC),
              'The space for saved data holds unknown content. Nothing was written. '
              'If this router already runs UF-WIFI, save any page of the panel and repeat.')


def put(c, source, at, size, expected):
    import persistent as p
    check(all(at + size <= start or at >= end for start, end in ((0, K1), (0x1a30000, 0x2000000))) and
          at % SLOT == 0, 'Flash range')
    p.match_crc(c, source, size, expected)
    p.checked(c, f'sf update {source:x} {at:x} {size:x}', 100)
    p.checked(c, f'sf read {READBACK:x} {at:x} {size:x}', 12)
    p.match_crc(c, READBACK, size, expected)


def write_bank(c, target, now):
    """Bring the image space to the target. Bank 0 must be the boot choice."""
    import persistent as p
    check(selected(c) == 0 and len(target) == len(now) == SIZE // BLOCK, 'Bank 0 must be selected.')
    before = neighbours(c)
    p.checked(c, f'mw.b {EMPTY:x} ff {BLOCK:x}')
    p.checked(c, f'mw.b {MARKER:x} ff {BLOCK:x}')
    for pos in range(0, 16, 4):
        p.checked(c, f'mw.l {MARKER + pos:x} {int.from_bytes(MARK[pos:pos+4], "big"):x}')
    # A marked first block tells the next run that this one was interrupted.
    if now[0] != crc(MARK):
        put(c, MARKER, K1, BLOCK, crc(MARK))
        check(neighbours(c) == before, 'The flash changed outside bank 1. Stop and keep the log.')
    todo = [n for n in range(len(now) - 1, 0, -1) if now[n] != target[n]] + [0]
    for done, n in enumerate(todo, 1):
        source = EMPTY if target[n] == NOTHING else p.STAGE + n * BLOCK
        put(c, source, K1 + n * BLOCK, BLOCK, target[n])
        print(f'Block {done}/{len(todo)} written and verified.', flush=True)
    check(blocks(c) == target, 'Bank 1 does not match.')
    check(neighbours(c) == before, 'The flash changed outside bank 1. Stop and keep the log.')


def select(c, bank):
    import persistent as p
    p.checked(c, f'setenv sw_active {bank}')
    p.checked(c, f'setenv sw_commit {bank}')
    check(selected(c) == bank, 'U-Boot did not accept the bank choice.')
    reply = p.checked(c, 'saveenv', 60)
    check(re.search(rb'Saving Environment|OK|done', reply, re.I), 'U-Boot did not confirm the write.')
    check(selected(c) == bank, 'The bank choice was not kept.')


def install(c, blob, send, known=(), note=lambda now: None):
    import persistent as p
    name = blob[32:64].rstrip(b'\0')
    check(blob[:4] == b'\x27\x05\x19\x56' and name in (NAME, FIBER) and
          len(padded(blob)) <= min(SIZE, EMPTY - p.STAGE), 'Unexpected image, or it is too large.')
    layout(c)
    target = wanted(blob)
    now = blocks(c)
    state = recognize(c, now, target, known)
    check_slots(c)
    if state != 'current':
        if state in ('field', 'older'):
            note(now)
        send()
        c.verify(blob)
        p.checked(c, f'mw.b {p.STAGE + len(blob):x} ff {len(padded(blob)) - len(blob) or BLOCK:x}')
        # Never write to the bank that boots. Until here the old image is whole
        # and stays the boot choice.
        if selected(c) == 1:
            select(c, 0)
        write_bank(c, target, now)
    reply = p.checked(c, 'iminfo 95030000', 20)
    check(name in reply and re.search(rb'Checksum.*OK', reply, re.I), 'U-Boot did not accept the image in bank 1.')
    p.match_crc(c, p.BASE + K0, *INSTALLED)
    if selected(c) == 0:
        select(c, 1)


def remove(c, known=(), note=lambda now: None):
    import persistent as p
    layout(c)
    now, target = blocks(c), [NOTHING] * (SIZE // BLOCK)
    state = recognize(c, now, target, known)
    check_slots(c)
    if state in ('field', 'older'):
        note(now)
    if selected(c) == 1:
        select(c, 0)
    if now != target:
        write_bank(c, target, now)
    before = neighbours(c, slots=False)
    p.checked(c, f'mw.b {EMPTY:x} ff {BLOCK:x}')
    for at in SLOTS:
        if p.read_crc(c, p.BASE + at, SLOT) != crc(BLANK * SLOT):
            put(c, EMPTY, at, SLOT, crc(BLANK * SLOT))
    check(neighbours(c, slots=False) == before and blocks(c) == target, 'The flash changed outside bank 1. Keep the log.')


# What each image reports by itself: command, wanted text, tries, problem. The
# echoed command never contains the wanted text.
STORED = (
    ("uf-settings status >/dev/null && echo FLASH'_'OK", (b'FLASH_OK',), 2,
     'the memory for saved data did not respond. The rest works, but nothing is saved'),
    ("uf-settings test >/dev/null && echo STORE'_'OK", (b'STORE_OK',), 1,
     'the test write of saved data failed. The rest works, but nothing is saved'))
REPORTS = {
    NAME: (RECEIVER, (
        ('cat /sys/kernel/debug/uf_receive', (b'receive=running', b'laser: enables=off tx_dis=1 tx_signal=0'), 20,
         'the fiber test did not start. Keep the fiber disconnected'),
        ('cat /tmp/uf-field.wifi', (b'Wi-Fi: on',), 20, 'Wi-Fi did not turn on. Use a cable in LAN1'),
        ("netstat -ltn | grep '58.1:443 ' && test -s /www/fiber.html && echo PAGE'_'OK",
         (b'192.168.58.1:443', b'PAGE_OK'), 10, 'the router page did not open'), *STORED),
        'The image started by itself: receiver on, laser blocked, Wi-Fi on, page ready '
        'and data storage tested.'),
    FIBER: (LINE, (
        ("grep -E 'state=(waiting|receiving|running) error=0 ended=0 ' /sys/kernel/debug/uf_fiber && echo LASER'_'ON",
         (b'fiber=v1 state=', b'LASER_ON'), 30, 'the laser did not turn on. The reason is in dmesg and on the page Internet'),
        ('cat /tmp/uf-start', (b'Wi-Fi: on',), 20, 'Wi-Fi did not turn on. Use a cable in LAN1'),
        ("netstat -ltn | grep '58.1:443 ' && echo PAGE'_'OK", (b'192.168.58.1:443', b'PAGE_OK'), 10,
         'the router page did not open'), *STORED),
        'The image started by itself: laser on, Wi-Fi on, page ready and data storage tested.'),
}


def confirm(c, name=NAME):
    """Watch the restart from bank 1, then read what the image reports by itself."""
    ready, reports, done = REPORTS[name]
    from boot import PROMPT as LOADER
    # The owner chooses the name of the router on the page, and it is kept.
    def shell(seconds):
        text = c.receive(seconds, b':~# ')
        return text, re.search(rb'root@[A-Za-z0-9._-]{1,63}:~# $', text)
    check(os.write(c.fd, b'reset\r') == 6, 'The reboot was not sent.')
    output = bytearray()
    for _ in range(90):
        output.extend(c.receive(1))
        if b'Please press Enter' in output or (b'U-Boot 2011.12.NA' in output and output.endswith(LOADER)):
            break
    # Wi-Fi and the receiver start within this time and print kernel messages.
    output.extend(c.receive(45))
    check(all(m in output for m in (b'Booting kernel from Legacy Image at 95030000', ready, b'Please press Enter')) and
          not any(m in output for m in (b'Kernel panic', b'WARNING: CPU:', b'BUG: ', b'Oops:')),
          'Bank 1 did not start correctly. Install a working image with the same command to keep the saved data. '
          '--remove returns to the previous firmware and erases the saved data.')
    check(os.write(c.fd, b'\r') == 1 and shell(8)[1], 'The Linux console did not respond.')
    for command, wanted_text, tries, problem in reports:
        for _ in range(tries):
            os.write(c.fd, command.encode()+b'\r')
            reply, _ = shell(6)
            if all(text in reply for text in wanted_text):
                break
            # A slow command can finish during the retry delay. The storage
            # test runs only once, so keep its reply even across the timeout.
            reply += c.receive(2)
            if all(text in reply for text in wanted_text):
                break
        else:
            raise SystemExit(f'Image installed, but {problem}.')
    print(done)


def loader(c):
    """Use an idle U-Boot prompt, or stop the countdown of a power-on."""
    from boot import PROMPT
    import watch_boot
    os.write(c.fd, b'\x15\r')
    if not c.receive(2, PROMPT).endswith(PROMPT):
        print('Turn the router off, wait 5 seconds and turn it on again.', flush=True)
        check(watch_boot.listen(c, 180, True) == 0, 'The U-Boot countdown did not appear. Nothing was written.')
        os.write(c.fd, b'\r')
        check(c.receive(3, PROMPT).endswith(PROMPT), 'The countdown passed. Nothing was written. Run the command again.')
    c.identify()


def bench(blob, path):
    """Install the image, or remove it when there is none."""
    sys.path.insert(0, str(HERE/'gpon'))
    import boot
    port = boot.serial_device()
    boot.require_idle(port)
    os.umask(0o077)
    with boot.serial_port(port, transmit=True) as fd, boot.new_log(boot.LOG_DIR) as log:
        print('Private log', log.name, flush=True)
        c = boot.Console(fd, log)
        known = known_blocks(path) + remembered(boot.LOG_DIR)
        note = lambda now: remember(boot.LOG_DIR, now)
        loader(c)
        if blob is None:
            print('Do not turn off the router.', flush=True)
            remove(c, known, note)
            print('Bank 0 selected. Bank 1 and saved data erased. Turn the router off and on.')
            return
        minutes = round(len(blob) / 11000 / 60 + len(padded(blob)) / BLOCK * 0.45 + 3)
        print(f'Do not turn off the router. This takes about {minutes} minutes.', flush=True)
        install(c, blob, lambda: c.send(path), known, note)
        print('Bank 1 verified and selected. Rebooting.', flush=True)
        confirm(c, blob[32:64].rstrip(b'\0'))
