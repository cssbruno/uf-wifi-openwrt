"""Offline checks for the bank 1 installer, on a simulated U-Boot and flash."""
import contextlib
import io
from pathlib import Path
import re
import sys
from tempfile import TemporaryDirectory
import unittest
from unittest import mock
import zlib

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from common import OPENWRT
HERE = OPENWRT
import bank
import image
from boot import PROMPT

BANK0, UBOOT, FLASH = b'bank 0', b'loader', 0x2000000
ENV = {'sw_active': '0', 'sw_commit': '0', 'sw_tryactive': '2', 'bootdelay': '1',
       'img0_kernel': '94080000', 'img1_kernel': '95030000', 'fl_kernel1': '80000', 'fl_kernel2': '1030000',
       'fl_kernel1_sz': '400000', 'fl_kernel2_sz': '400000',
       'b0': 'setenv bootargs ${bootargs_base} ${mtdparts0} ${rst2dfl_flg}; bootm ${img0_kernel}',
       'b1': 'setenv bootargs ${bootargs_base} ${mtdparts1} ${rst2dfl_flg}; bootm ${img1_kernel}',
       'bootcmd': 'if itest.s ${sw_tryactive} == 2; then run boot_by_commit;else run boot_by_tryactive;fi',
       'boot_by_commit': 'if itest.s ${sw_commit} == 0;then run set_act0;run b0;else run set_act1;run b1;fi'}


def uimage(name, body):
    raw = image.HEADER.pack(0x27051956, 0, 0, len(body), 0x81000000, 0x81000000, zlib.crc32(body), 5, 5, 2, 0, name)
    return raw[:4] + zlib.crc32(raw).to_bytes(4, 'big') + raw[8:] + body


BLOB = uimage(bank.NAME, bytes(range(256)) * 19000)		# 4.6 MiB, 19 blocks
OLDER = uimage(bank.NAME, b'older' * 1100000)			# 21 blocks
FIBER = uimage(bank.FIBER, b'fiber' * 950000)
FIELD = uimage(bank.FIELD, b'field' * 800000)
KNOWN = bank.wanted(FIELD) + bank.wanted(BLOB) + bank.wanted(OLDER) + bank.wanted(FIBER)
SAVED = bank.MAGIC + b'fictitious record'


class PowerCut(Exception):
    pass


class Board:
    def __init__(self, bank1=b'', slots=b'', fault=None):
        self.fault, self.env, self.saved, self.writes, self.booting = fault, dict(ENV), [], 0, set()
        self.flash = bytearray(b'\xff' * FLASH)
        for at, data in ((0, UBOOT), (bank.K0, BANK0), (bank.K1, bank1), (bank.SLOTS[0], slots),
                         (0x1fa0000, b'keep'), (0x1fe0000, b'unit')):
            self.flash[at:at+len(data)] = data
        if bank1:
            self.env.update(sw_active='1', sw_commit='1')
        self.persistent = self.env.copy()
        self.ram = bytearray(b'\x5a' * 0x900000)

    def view(self, at, size):
        base, data = (bank.BASE, self.flash) if at >= bank.BASE else (bank.STAGE, self.ram)
        assert base <= at and at - base + size <= len(data)
        return data[at-base:at-base+size]

    def verify(self, blob):
        if self.ram[:len(blob)] != blob:
            raise SystemExit('RAM')

    def fill(self, at, data):
        assert bank.STAGE <= at and at - bank.STAGE + len(data) <= len(self.ram)
        self.ram[at-bank.STAGE:at-bank.STAGE+len(data)] = data

    def query(self, command, timeout=0):
        name, *args = command.split()
        out = b''
        if name == 'printenv':
            out = b''.join(f'{k}={self.env[k]}\r\n'.encode() for k in args)
        elif name == 'setenv':
            assert args[0] in ('sw_active', 'sw_commit') and args[1] in ('0', '1')
            self.env[args[0]] = args[1]
        elif name == 'saveenv':
            if self.fault != 'save':
                self.persistent = self.env.copy()
            self.saved.append(self.env['sw_active'] + self.env['sw_commit'])
            out = b'Save failed' if self.fault == 'save' else b'Saving Environment to SPI Flash...\r\n'
        elif name == 'crc32':
            at, size = (int(v, 16) for v in args)
            assert at < bank.BASE or (at-bank.BASE)//0x1000000 == (at-bank.BASE+size-1)//0x1000000
            out = f'crc32 for {at:08x} ==> {zlib.crc32(self.view(at, size)):08x}\r\n'.encode()
        elif name == 'mw.b':
            at, value, size = (int(v, 16) for v in args)
            self.fill(at, bytes([value]) * size)
        elif name == 'mw.l':
            self.fill(int(args[0], 16), int(args[1], 16).to_bytes(4, 'big'))
        elif name == 'iminfo':
            at = int(args[0], 16)
            if args[0] == '94080000':
                out = b'Verifying Checksum ... OK\r\n'
            else:
                head = bytes(self.view(at, 64))
                size = int.from_bytes(head[12:16], 'big')
                if head[:4] != b'\x27\x05\x19\x56':
                    out = b'Bad Magic Number\r\n'
                elif zlib.crc32(head[:4] + bytes(4) + head[8:]) != int.from_bytes(head[4:8], 'big'):
                    out = b'Bad Header Checksum\r\n'
                else:
                    good = size <= bank.SIZE - 64 and zlib.crc32(self.view(at + 64, size)) == int.from_bytes(head[24:28], 'big')
                    out = b'Image Name:   ' + head[32:].rstrip(b'\0') + f'\r\nData Size:    {size} Bytes\r\n'.encode() + \
                          b'Verifying Checksum ... ' + \
                          (b'OK' if good else b'Bad Data CRC') + b'\r\n'
        elif name == 'help':
            out = b'sf update addr offset len\r\nsaveenv - save environment variables to persistent storage\r\n'
        elif command == 'sf probe 0':
            pass
        elif name == 'sf':
            ram, at, size = (int(v, 16) for v in args[1:])
            if args[0] == 'read':
                self.fill(ram, self.flash[at:at+size])
            else:
                assert args[0] == 'update'
                assert bank.K1 <= at and at + size <= bank.K1 + bank.SIZE or at in bank.SLOTS and size == bank.SLOT
                self.writes += 1
                self.booting.add(self.persistent['sw_active'])
                data = bytes(self.view(ram, size))
                if self.fault == ('cut', self.writes):
                    self.flash[at:at+size] = data[:size//3] + b'\xff' * (size//3) + self.flash[at+size//3*2:at+size]
                    assert len(self.flash) == FLASH
                    self.env = self.persistent.copy()
                    raise PowerCut
                self.flash[at:at+size] = data
                if self.fault == ('bit', self.writes):
                    self.flash[at+9] ^= 1
                if self.fault == 'spill' and self.writes == 1:
                    self.flash[bank.K0+0x3ffff0] ^= 1
        else:
            raise AssertionError(command)
        return command.encode() + b'\r\n' + out + PROMPT


class Installer(unittest.TestCase):
    def setUp(self):
        loader = zlib.crc32(UBOOT.ljust(0x40000, b'\xff'))
        real = bank.match_crc
        self.enterContext(mock.patch.object(bank, 'INSTALLED', (len(BANK0), zlib.crc32(BANK0))))
        self.enterContext(mock.patch.object(bank, 'FIELD_CRC', zlib.crc32(FIELD.ljust(bank.KSIZE, b'\xff'))))
        self.enterContext(mock.patch.object(bank, 'match_crc', lambda c, at, size, crc:
                                            real(c, at, size, loader if crc == 0x9a932ef4 else crc)))
        self.enterContext(contextlib.redirect_stdout(io.StringIO()))

    def install(self, board, blob=BLOB, known=KNOWN, note=lambda now: None):
        def send():
            board.ram[:len(blob)] = blob
            if board.fault == 'transfer':
                board.ram[70] ^= 1
        bank.install(board, blob, send, known, note)

    def outside(self, board):
        return bytes(board.flash[:bank.K1]), bytes(board.flash[bank.K1+bank.SIZE:])

    def installed(self, board, blob=BLOB):
        self.assertEqual(bytes(board.flash[bank.K1:bank.K1+bank.SIZE]), blob.ljust(bank.SIZE, b'\xff'))
        self.assertEqual((board.env['sw_commit'], board.saved[-1:]), ('1', ['11']))
        self.assertLessEqual(board.booting, {'0'})

    def test_every_accepted_start(self):
        for start, blob in ((b'', BLOB), (FIELD, BLOB), (OLDER, BLOB), (FIBER, BLOB), (b'', FIBER), (FIELD, FIBER),
                            (OLDER, FIBER), (BLOB, FIBER)):
            board = Board(start, SAVED)
            before = self.outside(board)
            self.install(board, blob)
            self.installed(board, blob)
            self.assertEqual(self.outside(board), before)		# With the settings
            writes = board.writes
            self.install(board, blob)					# Nothing left to do
            self.assertEqual(board.writes, writes)
            bank.remove(board, KNOWN)
            self.assertEqual(bytes(board.flash[bank.K1:0x1a30000]), b'\xff' * (0x1a30000-bank.K1))
            self.assertEqual((bytes(board.flash[:bank.K1]), bytes(board.flash[0x1a30000:])),
                             (before[0], before[1][0x1a30000-bank.K1-bank.SIZE:]))
            self.assertEqual((board.saved[-1], board.booting), ('00', {'0'}))

    def test_aligned_image_needs_no_padding(self):
        board = Board()
        blob = uimage(bank.NAME, bytes(bank.BLOCK - image.HEADER.size))
        self.install(board, blob)
        self.installed(board, blob)
        self.assertEqual(board.ram[bank.BLOCK:2*bank.BLOCK], b'\x5a' * bank.BLOCK)

    def test_restored_original(self):
        original = uimage(b'UF-WIFI GPON MONITOR V3 RAM', b'original' * 513844)
        with mock.patch(__name__ + '.BANK0', original), mock.patch.object(
                bank, 'INSTALLED', (len(original), zlib.crc32(original))):
            for action in (self.install, lambda b: bank.remove(b, KNOWN)):
                for at in (len(original), bank.SIZE - 1, 512, None):
                    board = Board(original, SAVED)
                    before = self.outside(board)
                    if at is not None:
                        board.flash[bank.K1 + at] ^= 1
                        with self.assertRaises(ValueError):
                            action(board)
                        self.assertEqual(board.writes, 0)
                    else:
                        action(board)
                        self.assertGreater(board.writes, 0)
                        self.assertEqual(self.outside(board)[0], before[0])

    def test_luci_sector_marker_without_old_build(self):
        known = bank.wanted(FIBER)
        for sectors in range(1, 4):
            end = sectors * bank.SLOT
            for action in (lambda b: self.install(b, FIBER, known), lambda b: bank.remove(b, known)):
                board = Board(bank.MARK[:end] + OLDER[end:], SAVED)
                action(board)
                self.assertEqual(board.booting, {'0'})
        # A prefix without the erased padding is not enough to claim a bank.
        board = Board(bank.MARK[:16] + OLDER[16:], SAVED)
        with self.assertRaisesRegex(ValueError, 'unknown content'):
            bank.remove(board, known)
        self.assertEqual(board.writes, 0)

    def test_luci_last_sector_of_restored_original(self):
        original = uimage(b'UF-WIFI GPON MONITOR V3 RAM', b'original' * 513844)
        with mock.patch(__name__ + '.BANK0', original), mock.patch.object(
                bank, 'INSTALLED', (len(original), zlib.crc32(original))):
            for first in (bank.MARK[:bank.SLOT], b'\xff' * bank.SLOT):
                for action in (lambda b: self.install(b, FIBER, []), lambda b: bank.remove(b)):
                    board = Board(first + original[bank.SLOT:], SAVED)
                    before = self.outside(board)[0]
                    action(board)
                    self.assertEqual(self.outside(board)[0], before)
                    self.assertEqual(board.booting, {'0'})
            for offset in (bank.SLOT, len(original), bank.SIZE - 1):
                board = Board(b'\xff' * bank.SLOT + original[bank.SLOT:], SAVED)
                board.flash[bank.K1 + offset] ^= 1
                with self.assertRaisesRegex(ValueError, 'unknown content'):
                    bank.remove(board)
                self.assertEqual(board.writes, 0)

    def test_luci_cut_before_first_marker_without_history(self):
        last = bank.K1 + bank.SIZE - bank.SLOT
        old = uimage(bank.FIBER, b'prior version' * 400000)
        for start in (old[:bank.SLOT], b'\xff' + old[1:bank.SLOT], b'\xff' * bank.SLOT,
                      bank.MARK[:7].ljust(bank.SLOT, b'\xff'), bank.MARK[:16] + old[16:bank.SLOT]):
            for install in (True, False):
                board = Board(start + old[bank.SLOT:], SAVED)
                board.flash[last:last+bank.SLOT] = bank.PREPARE
                before = self.outside(board)
                if install:
                    self.install(board, FIBER, [])
                    self.installed(board, FIBER)
                    self.assertEqual(self.outside(board), before)
                else:
                    bank.remove(board)
                    self.assertEqual(self.outside(board)[0], before[0])
                    self.assertEqual(bank.blocks(board), bank.wanted(b''))
                self.assertEqual(board.booting, {'0'})
        for bad in (0, 15, 16, bank.SLOT - 1):
            board = Board(b'\xff' * bank.SLOT + old[bank.SLOT:], SAVED)
            board.flash[last:last+bank.SLOT] = bank.PREPARE
            board.flash[last+bad] ^= 1
            with self.assertRaisesRegex(ValueError, 'unknown content'):
                bank.remove(board)
            self.assertEqual((board.saved, board.writes), ([], 0))

    def test_luci_second_marker_cannot_claim_another_image(self):
        foreign = uimage(b'OTHER FIRMWARE', b'other' * 20000)
        start = foreign.ljust(bank.SIZE - bank.SLOT, b'\xff') + bank.PREPARE
        known = bank.wanted(start)[1:]
        for action in (lambda b: self.install(b, FIBER, known), lambda b: bank.remove(b, known)):
            board = Board(start, SAVED)
            with self.assertRaisesRegex(ValueError, 'unknown content'):
                action(board)
            self.assertEqual((board.saved, board.writes), ([], 0))

    def test_luci_power_cut_while_preparing_last_sector(self):
        last = bank.SIZE - bank.SLOT
        for size in (last, last + 1, bank.SIZE):
            old = uimage(bank.FIBER, b'P' * (size - 64))
            for tail in (b'\xff' * bank.SLOT, bank.PREPARE[:5].ljust(bank.SLOT, b'\xff')):
                board = Board(old[:last] + tail, SAVED)
                self.install(board, FIBER, [])
                self.installed(board, FIBER)
        # A failed body check alone is insufficient for this exception.
        for size, change in ((last, None), (bank.SIZE, 5), (bank.SIZE, 16), (bank.SIZE, 29), (bank.SIZE, 59)):
            old = bytearray(uimage(bank.FIBER, b'Q' * (size - 64)))
            old[-1] ^= 1
            if change is not None:
                old[change] ^= 1
                if change != 5:
                    old[4:8] = zlib.crc32(old[:4] + bytes(4) + old[8:64]).to_bytes(4, 'big')
            board = Board(old, SAVED)
            with self.assertRaisesRegex(ValueError, 'unknown content'):
                bank.remove(board)
            self.assertEqual((board.saved, board.writes), ([], 0))

    def test_power_cut_at_every_write(self):
        for start, blob in ((b'', BLOB), (FIELD, BLOB), (OLDER, FIBER)):
            total = Board(start)
            self.install(total, blob)
            for step in range(1, total.writes + 1):
                board = Board(start, SAVED, ('cut', step))
                before = self.outside(board)
                with self.assertRaises(PowerCut):
                    self.install(board, blob)
                self.assertEqual((board.env['sw_commit'], self.outside(board)), ('0', before))
                board.fault = None
                if step % 2:
                    self.install(board, blob)
                    self.installed(board, blob)
                else:
                    bank.remove(board, KNOWN)
                    self.assertEqual(bytes(board.flash[bank.K1:0x1a30000]), b'\xff' * (0x1a30000-bank.K1))

    def test_power_cut_after_a_rebuild(self):
        # The PC only has the new file. The note tells what was there before.
        known = bank.wanted(FIBER)
        for change in (lambda b, note: self.install(b, FIBER, known, note), lambda b, note: bank.remove(b, known, note)):
            whole = Board(OLDER)
            change(whole, lambda now: None)
            for step in (1, 2, 3, whole.writes // 2, whole.writes):
                with TemporaryDirectory() as folder:
                    folder = Path(folder)
                    self.assertEqual(bank.remembered(folder), [])
                    note = lambda now: bank.remember(folder, now)
                    board = Board(OLDER, SAVED, ('cut', step))
                    with self.assertRaises(PowerCut):
                        change(board, note)
                    board.fault = None
                    if step == 1:
                        # The simulated cut wrote a third of a block, enough
                        # for the first sector marker. The serial installer
                        # records the old blocks on the PC before this write.
                        self.assertEqual(bank.recognize(board, bank.blocks(board), known), 'interrupted')
                        board.flash[bank.K1+16:bank.K1+bank.SLOT] = OLDER[16:bank.SLOT]
                        with self.assertRaises(ValueError):
                            self.install(board, FIBER, known)
                    # The next run must not replace the note by the damaged state.
                    before = bank.remembered(folder)
                    self.install(board, FIBER, known + before, note)
                    self.installed(board, FIBER)
                    self.assertEqual(bank.remembered(folder), before)
        with TemporaryDirectory() as folder:
            for text in ('', '{}', '[1, "x"]', '[1'):
                (Path(folder)/bank.NOTE).write_text(text)
                self.assertEqual(bank.remembered(Path(folder)), [])

    def test_faults_never_select_bank_1(self):
        for fault in ('transfer', 'spill', *(('bit', n) for n in range(1, 21))):
            board = Board(fault=fault)
            before = self.outside(board)
            with self.assertRaises((ValueError, SystemExit)):
                self.install(board)
            self.assertEqual((board.env['sw_commit'], board.saved), ('0', [] if fault == 'transfer' else ['00']), fault)
            # It stops at the first bad block instead of writing on.
            self.assertEqual(board.writes, {'transfer': 0, 'spill': 1}.get(fault) if isinstance(fault, str) else fault[1])
            if fault != 'spill':
                self.assertEqual(self.outside(board), before)

    def test_failed_transfer_keeps_the_old_image(self):
        """Nothing was written yet, so the image that works stays the boot choice."""
        board = Board(FIBER, SAVED)
        board.env.update(sw_active='1', sw_commit='1')
        before, board.fault = bytes(board.flash), 'transfer'
        with self.assertRaises((ValueError, SystemExit)):
            self.install(board)
        self.assertEqual((board.env['sw_commit'], board.saved, board.writes, bytes(board.flash) == before), ('1', [], 0, True))
        # The next try works, and the bank that boots is still never written.
        board.fault = None
        self.install(board)
        self.installed(board)

    def test_unknown_boards_are_left_alone(self):
        def refuse(board, action):
            before = bytes(board.flash)
            with self.assertRaises(ValueError):
                action(board)
            self.assertEqual((bytes(board.flash), board.saved, board.writes), (before, [], 0))
        remove = lambda board: bank.remove(board, KNOWN)
        for change in ({'sw_active': '1'}, {'sw_tryactive': '0'}, {'img1_kernel': '94080000'},
                       {'fl_kernel2': '80000'}, {'bootdelay': '0'}, {'b1': 'run b0'}):
            for action in (self.install, remove):
                board = Board()
                board.env.update(change)
                refuse(board, action)
        other = uimage(b'SOMETHING ELSE', b'other' * 100000)
        for start in (other, FIELD[:-1] + b'X', b'junk' * 100000):
            refuse(Board(start), self.install)
            refuse(Board(start), remove)
        for at in (0, bank.K0, bank.K1 + 0x500000, bank.SLOTS[0] + 5, bank.SLOTS[1] + 0x8000):
            for action in (self.install, remove):
                board = Board()
                board.flash[at] ^= 1
                refuse(board, action)

    def test_never_writes_the_bank_that_boots(self):
        board = Board(FIELD)
        with self.assertRaises(ValueError):
            bank.write_bank(board, bank.wanted(b''), bank.blocks(board))
        self.assertEqual(board.writes, 0)

    def test_failed_save_is_reported(self):
        with self.assertRaises(ValueError):
            self.install(Board(fault='save'))

    def test_failed_save_then_retry_at_same_prompt(self):
        for action in (self.install, lambda b: bank.remove(b, KNOWN)):
            board = Board(FIBER, SAVED, fault='save')
            for _ in range(2):
                with self.assertRaises(ValueError):
                    action(board)
                self.assertEqual((board.env['sw_commit'], board.persistent['sw_commit'], board.writes), ('0', '1', 0))
            board.fault = None
            action(board)
            self.assertEqual(board.booting, {'0'})
            self.assertEqual(board.env, board.persistent)

    def test_failed_save_of_current_image(self):
        board = Board(FIBER, SAVED, fault='save')
        board.persistent.update(sw_active='0', sw_commit='0')
        with self.assertRaises(ValueError):
            self.install(board, FIBER)
        board.fault = None
        self.install(board, FIBER)
        self.assertEqual((board.persistent['sw_commit'], board.writes), ('1', 0))

    def test_wrong_images(self):
        for blob in (FIELD, BLOB[:4000][:32] + b'X' * 32, uimage(bank.NAME, bytes(9 << 20))):
            board = Board()
            with self.assertRaises(ValueError):
                self.install(board, blob)
            self.assertEqual(board.writes, 0)

    def test_store_matches_the_settings_tool(self):
        text = (HERE/'wan/settings.h').read_text()
        self.assertEqual(re.search(r'UF_MAGIC "(.*)"', text)[1].encode() + b'\0', bank.MAGIC)
        self.assertEqual(re.search(r'UF_IMAGE_NAME "(.*)"', text)[1].encode(), bank.NAME)
        tree = (HERE/'wan/flash.dtsi').read_text()
        self.assertIn(f'reg = <{bank.K1:#x} 0x10000>;', tree)
        self.assertIn(f'reg = <{bank.SLOTS[0]:#x} {2*bank.SLOT:#x}>;', tree)
        self.assertLess(bank.K1 + bank.SIZE, bank.SLOTS[0])
        build = (HERE/'build.sh').read_text()
        self.assertEqual(re.search(r'-DUF_IMAGE_NAME=.*"(UF-.*?)\\?"', build)[1].encode(), bank.FIBER)
        writer = (HERE/'fiber/uf-image.c').read_text()
        self.assertIn('#define PREPARE "' + bank.PREPARE.rstrip(b'\xff\0').decode() + '"', writer)


class Line:
    """A console that answers from a table. Every other command gets nothing."""
    def __init__(self, answers, start):
        self.answers, self.pending, self.fd = answers, start, 7

    def receive(self, timeout, end=None):
        data, self.pending = self.pending, b''
        return data


class Confirmation(unittest.TestCase):
    FIBER = {'uf_fiber': b'fiber=v1 state=receiving error=0 ended=0\r\nLASER_ON', 'uf-start': b'Wi-Fi: on',
             'netstat': b'192.168.58.1:443\r\nPAGE_OK', 'settings status': b'FLASH_OK', 'settings test': b'STORE_OK'}
    GOOD = {'uf_receive': b'receive=running\r\nlaser: enables=off tx_dis=1 tx_signal=0',
            'uf-field.wifi': b'Wi-Fi: on', 'netstat': b'192.168.58.1:443\r\nPAGE_OK',
            'settings status': b'FLASH_OK', 'settings test': b'STORE_OK'}
    BOOT = b'Booting kernel from Legacy Image at 95030000\r\n' + bank.RECEIVER + b'\r\nPlease press Enter'

    def run_with(self, answers, start=BOOT, name=bank.NAME, host='uf-wifi-ram'):
        LINUX = f'root@{host}:~# '.encode()
        line = Line(answers, start)
        def write(fd, data):
            text = data.decode()
            if text == '\r':
                line.pending = LINUX
            for key, reply in answers.items():
                if key in text:
                    line.pending = data + b'\n' + reply + b'\r\n' + LINUX
            return len(data)
        with mock.patch('bank.os.write', write), contextlib.redirect_stdout(io.StringIO()) as out:
            bank.confirm(line, name)
        return out.getvalue()

    def test_reports(self):
        self.assertIn('data storage tested', self.run_with(self.GOOD))
        for key in self.GOOD:
            with self.assertRaises(SystemExit) as failure:
                self.run_with({**self.GOOD, key: b''})
            self.assertIn('Image installed, but', str(failure.exception))
        for bad in (b'', self.BOOT + b'Kernel panic', self.BOOT.replace(b'95030000', b'94080000')):
            with self.assertRaises(ValueError):
                self.run_with(self.GOOD, bad)

    def test_storage_reply_crosses_timeout(self):
        receive = Line.receive
        def delayed(line, timeout, end=None):
            if timeout == 6 and b'STORE_OK' in line.pending:
                split = line.pending.index(b'STORE_OK') + 3
                reply, line.pending = line.pending[:split], line.pending[split:]
                return reply
            return receive(line, timeout, end)
        with mock.patch.object(Line, 'receive', delayed):
            self.assertIn('data storage tested', self.run_with(self.GOOD))
            with self.assertRaises(SystemExit):
                self.run_with({**self.GOOD, 'settings test': b'STORE_'})

    def test_fiber_reports(self):
        start = self.BOOT.replace(bank.RECEIVER, bank.LINE)
        for host in ('UF-WIFI', 'Sala', 'my-router.2'):
            self.assertIn('laser on', self.run_with(self.FIBER, start, bank.FIBER, host))
        with self.assertRaises(ValueError):
            self.run_with(self.FIBER, start, bank.FIBER, 'not a name')
        for key in self.FIBER:
            with self.assertRaises(SystemExit) as failure:
                self.run_with({**self.FIBER, key: b''}, start, bank.FIBER)
            self.assertIn('Image installed, but', str(failure.exception))
        with self.assertRaises(SystemExit):
            self.run_with({**self.FIBER, 'uf_fiber': b''}, start, bank.FIBER)
        with self.assertRaises(ValueError):		# Factory data unreadable, or the other image
            self.run_with(self.FIBER, self.BOOT, bank.FIBER)


if __name__ == '__main__':
    unittest.main()
