# SPDX-License-Identifier: GPL-2.0-only
"""The MIPS uf-dot of the last build against a DNS over TLS server that answers,
stays silent, or cannot prove its name. Run it with tests/run.sh --panel.
"""
import os
from pathlib import Path
import socket
import ssl
import struct
import subprocess as sp
import sys
import tempfile
import threading
import time
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from common import OPENWRT
from test_panel import GUEST, enter, unpack, write

PROGRAM = OPENWRT.parent/'work/uf-wifi-build/uf-dot'
SERVER, HERE = ('127.0.0.2', 853), ('127.0.0.1', 5453)


def query(number, name):
    return struct.pack('>6H', number, 0x100, 1, 0, 0, 0) + b''.join(bytes([len(p)])+p for p in name.split(b'.')) + b'\0\0\x10\0\1'


def whole(link, n):
    data = b''
    while len(data) < n:
        part = link.recv(n-len(data))
        if not part:
            raise EOFError
        data += part
    return data


class Server:
    """Repeats each question, with as many more bytes as its name says."""
    def __init__(self, folder):
        self.context = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
        self.context.load_cert_chain(folder/'cert', folder/'key')
        self.door = socket.create_server(SERVER)
        self.calls, self.questions, self.deaf = 0, [], set()
        self.picky, self.refused = False, 0
        threading.Thread(target=self.work, daemon=True).start()

    def work(self):
        while True:
            link = self.door.accept()[0]
            self.calls += 1
            # A first message with a "pre_shared_key" brings the ticket of an earlier connection.
            if self.picky and b'\0\x29' in link.recv(4096, socket.MSG_PEEK):
                self.refused += 1
                link.close()
                continue
            threading.Thread(target=self.serve, args=(link, self.calls), daemon=True).start()

    def serve(self, link, number):
        try:
            with self.context.wrap_socket(link, server_side=True) as link:
                while True:
                    data = whole(link, int.from_bytes(whole(link, 2), 'big'))
                    self.questions.append(data)
                    if number in self.deaf:
                        continue
                    more = int(data[13:13+data[12]])
                    link.sendall((len(data)+more).to_bytes(2, 'big') + data + b'x'*more)
        except (OSError, EOFError):
            pass


class DotLogging(unittest.TestCase):
    def test_silent_answers(self):
        """Exercise timeout accounting with a fake clock, no sockets or daemon."""
        source = (OPENWRT/'more/uf-dot.c').read_text()
        handling = source[source.index('static void expire_questions('):source.index('static void deliver(')]
        stub = '''
            #include <assert.h>
            #include <stdio.h>
            #include <time.h>
            #define WAITING 8
            #define PATIENCE 8
            #define syslog(level, text) puts(text)
            static struct { time_t since; int guest; } asked[WAITING];
            static unsigned int faults, timeouts;
            static time_t heard, replied;
            static int line, waiting;
            static void hang_up(void) { line = -1; }
            static void leave(int guest) { (void)guest; }
        '''
        main = '''
            int main(void) {
                for (int i = 1; i <= 8; i++) {
                    line = 1;
                    asked[0].since = heard = i * 10;
                    asked[0].guest = -1;
                    waiting = 1;
                    expire_questions(heard + 8);
                    assert(waiting == 1 && line == 1);
                    expire_questions(heard + 9);
                    assert(!waiting && line == -1 && !faults);
                }
                assert(timeouts == 4);
                heard = 92;
                note_answer();
                note_answer();
                assert(!timeouts);
                /* Late expirations from before that answer cannot reopen the warning. */
                for (int i = 0; i < WAITING; i++)
                    asked[i].since = 91;
                waiting = WAITING;
                expire_questions(101);
                assert(!timeouts && !waiting);
                return 0;
            }
        '''
        with tempfile.TemporaryDirectory() as folder:
            test = Path(folder)/'timeouts'
            sp.run(['cc', '-std=c99', '-Wall', '-Wextra', '-Werror', '-x', 'c', '-', '-o', test],
                   input=stub + handling + main, text=True, check=True)
            self.assertEqual(sp.check_output([test], text=True).splitlines(), [
                'The encrypted name server timed out repeatedly.', 'The encrypted name server answers again.'])


class Dot(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        unpack()
        write('qemu', Path(os.environ['UF_QEMU_MIPS']).read_bytes(), 0o755)
        write('usr/libexec/uf-dot', PROGRAM.read_bytes(), 0o755)
        folder = Path('/tmp/dot')
        folder.mkdir()
        # The sandbox has no settings for openssl.
        (folder/'config').write_text('[req]\ndistinguished_name = name\n[name]\n')
        sp.run(['openssl', 'req', '-config', folder/'config', '-x509', '-newkey', 'ec', '-pkeyopt', 'ec_paramgen_curve:P-256', '-nodes', '-days', '2', '-subj', '/CN=dns.example',
                '-addext', 'subjectAltName=DNS:dns.example', '-addext', 'basicConstraints=critical,CA:TRUE', '-keyout', folder/'key', '-out', folder/'cert'], check=True, capture_output=True)
        write('etc/ssl/certs/uf-wifi.crt', (folder/'cert').read_bytes())
        cls.server = Server(folder)

    def start(self, name='dns.example'):
        run = sp.Popen(['/qemu', '/usr/libexec/uf-dot', SERVER[0], name], preexec_fn=enter)
        self.addCleanup(run.wait)
        self.addCleanup(run.kill)
        for _ in range(100):
            try:
                socket.create_connection(HERE, 1).close()
                return
            except OSError:
                time.sleep(.1)
        self.fail('uf-dot did not start')

    def ask(self, number, name=b'20', limit=5):
        with socket.socket(type=socket.SOCK_DGRAM) as sock:
            sock.settimeout(limit)
            sock.sendto(query(number, name), HERE)
            try:
                return sock.recv(65535)
            except TimeoutError:
                return None

    def test_answers(self):
        self.start()
        calls = self.server.calls
        for number in 7, 65535:
            self.assertEqual(self.ask(number), query(number, b'20')+b'x'*20)
        with socket.create_connection(HERE, 5) as link:
            # Two questions at once, one of them in pieces, and answers that UDP cannot carry.
            text = b''.join(len(q).to_bytes(2, 'big')+q for q in (query(1, b'60000'), query(2, b'3000')))
            for part in text[:1], text[1:9], text[9:]:
                link.sendall(part)
                time.sleep(.05)
            got = {}
            for _ in range(2):
                data = whole(link, int.from_bytes(whole(link, 2), 'big'))
                got[int.from_bytes(data[:2], 'big')] = data
            self.assertEqual(got, {1: query(1, b'60000')+b'x'*60000, 2: query(2, b'3000')+b'x'*3000})
        self.assertEqual(self.server.calls, calls+1)
        # Nonsense ends its own connection only, and so does a device that leaves too early.
        for bad in b'\xff\xff', b'\0\3abc', b'\0\0':
            with socket.create_connection(HERE, 5) as link:
                link.sendall(bad+b'x'*20)
                try:
                    self.assertEqual(link.recv(10), b'')
                except ConnectionResetError:
                    pass
        for _ in range(40):
            with socket.create_connection(HERE, 5) as link:
                link.sendall(len(query(3, b'60000')).to_bytes(2, 'big')+query(3, b'60000'))
        self.assertEqual(self.ask(9), query(9, b'20')+b'x'*20)

    def test_a_dead_connection(self):
        """New questions do not keep a connection alive that answers none of them."""
        self.start()
        self.assertTrue(self.ask(1))
        self.server.deaf.add(self.server.calls)
        begun = time.monotonic()
        while not self.ask(2, limit=1):
            self.assertLess(time.monotonic()-begun, 20)
        self.assertGreater(time.monotonic()-begun, 5)

    def test_a_refused_ticket(self):
        """A server that hangs up on an old ticket gets a connection without one."""
        self.start()
        self.assertTrue(self.ask(1))
        self.server.deaf.add(self.server.calls)			# From here on only a new connection helps
        self.server.picky, refused = True, self.server.refused
        self.addCleanup(setattr, self.server, 'picky', False)
        begun = time.monotonic()
        while not self.ask(2, limit=1):
            self.assertLess(time.monotonic()-begun, 30)
        self.assertEqual(self.server.refused, refused+1)

    def test_wrong_name(self):
        self.start('other.example')
        before = len(self.server.questions)
        self.assertIsNone(self.ask(1, limit=3))
        self.assertEqual(len(self.server.questions), before)


if __name__ == '__main__':
    if not PROGRAM.exists():
        print('Skipping the encrypted DNS test (no build).', file=sys.stderr)
        sys.exit()
    unittest.main()
