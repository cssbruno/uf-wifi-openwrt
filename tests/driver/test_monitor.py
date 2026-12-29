"""Offline checks. No serial, no user secrets and no access to a GPON line."""
from pathlib import Path
import json
import re
import subprocess
import tempfile
import unittest
from unittest.mock import patch
from contextlib import redirect_stdout
import io
import sys

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from common import EXAMPLES, GPON, INCLUDES, TESTS, offline_cli

HERE = GPON


class TestImage(unittest.TestCase):
    def test_core(self):
        with tempfile.TemporaryDirectory() as folder:
            binary = Path(folder)/'test'
            subprocess.run(['cc', *INCLUDES, '-std=c11','-pedantic','-Wall','-Wextra','-Werror','-O2',
                            TESTS/'driver/test_core.c','-o',binary],check=True)
            subprocess.run([binary],check=True)

    def test_wake(self):
        with tempfile.TemporaryDirectory() as folder:
            binary = Path(folder)/'test'
            subprocess.run(['cc', *INCLUDES, '-std=c11','-pedantic','-Wall','-Wextra','-Werror','-O2',
                            '-fsanitize=undefined','-fsanitize-undefined-trap-on-error',
                            TESTS/'driver/test_wake.c','-o',binary],check=True)
            subprocess.run([binary],check=True)

    def test_pins(self):
        self.check_board_test('test_pins.c')

    def test_chip(self):
        self.check_board_test('test_chip.c')

    def check_board_test(self, source):
        with tempfile.TemporaryDirectory() as folder:
            binary = Path(folder)/'test'
            subprocess.run(['cc', *INCLUDES, '-std=c11','-pedantic','-Wall','-Wextra','-Werror','-O2',
                            '-fsanitize=undefined','-fsanitize-undefined-trap-on-error',
                            TESTS/'driver'/source,'-o',binary],check=True)
            subprocess.run([binary],check=True)

    def test_held_startup(self):
        with tempfile.TemporaryDirectory() as folder:
            binary = Path(folder)/'test'
            subprocess.run(['cc', *INCLUDES, '-std=c11','-pedantic','-Wall','-Wextra','-Werror','-O2',
                            '-fsanitize=undefined','-fsanitize-undefined-trap-on-error',
                            TESTS/'driver/test_held.c',HERE/'reset_writer.c','-o',binary],check=True)
            subprocess.run([binary],check=True)

    def test_activation(self):
        self.run_protocol_test('activation')

    def test_channel(self):
        self.run_protocol_test('channel')

    def test_channel_alarm_display(self):
        """The sampler separates LOM from the LOS/LOF pair before sysfs prints it."""
        source = (HERE/'rtl9607c_onu.c').read_text()
        start = source.index('sysfs_emit(buf, "channel=sampled ')
        emit = source[start:source.index(';', start) + 1]
        header = (HERE/'rtl9607c_channel.h').read_text()
        start = header.index('struct uf_channel_sample {')
        sample = header[start:header.index('};', start) + 2]
        code = f'''#include <stdio.h>
            #define sysfs_emit(buf, ...) printf(__VA_ARGS__)
            #define uf_tx_allowed(ch, sample) 0U
            {sample}
            int main(void) {{
                for (unsigned int i = 0; i < 8; ++i) {{
                    struct uf_channel_sample s = {{ .alarms = i & 3, .lom = i >> 2 }};
                    {emit}
                }}
            }}'''
        with tempfile.TemporaryDirectory() as folder:
            binary = Path(folder)/'alarms'
            subprocess.run(['cc', '-std=c11', '-Wall', '-Werror', '-x', 'c', '-', '-o', binary],
                           input=code, text=True, check=True)
            rows = subprocess.check_output([binary], text=True).splitlines()
        self.assertEqual(len(rows), 8)
        for i, row in enumerate(rows):
            self.assertIn(f' los={i & 1} lof={(i >> 1) & 1} lom={i >> 2} ', row)

    def test_keys(self):
        self.run_protocol_test('keys')

    def test_oam(self):
        self.run_protocol_test('oam')

    def test_storage(self):
        self.run_protocol_test('storage')

    def run_protocol_test(self, name):
        with tempfile.TemporaryDirectory() as folder:
            binary = Path(folder)/name
            subprocess.run(['cc', *INCLUDES, '-std=c11', '-pedantic', '-Wall', '-Wextra', '-Werror', '-O2',
                            TESTS/f'driver/test_{name}.c', HERE/'onu_activation.c', '-o', binary],
                           check=True)
            subprocess.run([binary], check=True)
            if name == 'channel':
                from test_sequence import verify
                verify([binary])

    def test_no_write_methods(self):
        adapter=(HERE/'rtl9607c_gpon.c').read_text()
        self.assertIn('regmap_read(ctx, reg, v)',adapter)
        self.assertNotRegex(adapter,r'regmap_(?!read\()|\b(write[lwbq]|iowrite|ioremap|regmap_update_bits)\b')
        self.assertNotIn('SWITCH_PORT(5',(HERE.parent/'uf-wifi.dts').read_text())

    def test_cli(self):
        subprocess.run(['sh','-n',HERE/'uf-gpon'],check=True)
        p=subprocess.run(['sh',HERE/'uf-gpon','enable'],capture_output=True)
        self.assertEqual(p.returncode,2)
        # Resolve only the fixed attributes in a temporary mock sysfs tree.
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            cli = root/'uf-gpon'
            cli.write_text((HERE/'uf-gpon').read_text().replace('/sys/class/net/pon0', str(root))
                           .replace('/sys/class/net/*/', str(root)+'/*/'))
            query = ['sh', cli, 'gmac']
            self.assertEqual(subprocess.run(query, capture_output=True).returncode, 1)
            for i in range(2):
                dev = root / f'eth{i}'
                dev.mkdir()
                (dev/'uf_gmac_rings').write_bytes(b'gmac=v1 shared=matched\n')
                if not i:
                    self.assertEqual(subprocess.check_output(query), b'gmac=v1 shared=matched\n')
            self.assertEqual(subprocess.run(query, capture_output=True).returncode, 1)
            self.assertEqual(subprocess.run(query+['set'], capture_output=True).returncode, 2)
            for action, record in [('guard', b'guard=idle last=none phase=0 trips=0\n'),
                                   ('gtc', b'gtc=v1 o5=2 to1=1 polled=3 irq_faults=0\n'),
                                   ('dma', b'dma=v1 rx=1 tx=1 stalled=0 stale=0 recovered=0 expired=0\n'),
                                   ('data', b'data=v1 posted=11 completed=7 discarded=3 pending=1 busy=1 faults=2\n'),
                                   ('ingress', b'ingress=v1 accepted=15 stale=3 inactive=1 rejected=2\n'),
                                   ('wan', b'wan=v2 vid=600 ifindex=6 generation=9 allowed=1 up=1 carrier=1 ipv4=1 stale=0\n'),
                                   ('binding', b'binding=unavailable\n')]:
                cmd = ['sh', cli, action]
                self.assertNotEqual(subprocess.run(cmd, capture_output=True).returncode, 0)
                node = root/('onu_'+action)
                node.write_bytes(record)
                before = node.stat().st_mtime_ns
                self.assertEqual(subprocess.check_output(cmd), record)
                self.assertEqual(subprocess.run(cmd+['clear'], capture_output=True).returncode, 2)
                self.assertEqual((node.read_bytes(), node.stat().st_mtime_ns), (record, before))

    def test_dma_history(self):
        from test_vm import FRAMING, STALE_WRITES, check_dma

        rows = [
            b'Guest dma=v1 rx=0 tx=0 stalled=0 stale=0 recovered=0 expired=0',
            b'Guest dma=v1 rx=40 tx=26 stalled=2 stale=9 recovered=0 expired=2',
            b'Guest dma=v1 rx=44 tx=30 stalled=2 stale=9 recovered=2 expired=2',
            b'Guest dma=v1 rx=56 tx=39 stalled=2 stale=9 recovered=2 expired=2',
            b'Guest dma=v1 rx=140 tx=123 stalled=2 stale=9 recovered=2 expired=2',
        ]
        # Only the eight new replies and one completed request may advance
        # TX after the third sample. Three late returns are cancellations.
        output = b'\r\n'.join(rows)
        with redirect_stdout(io.StringIO()):
            check_dma(output)
            old = b'txstream=v1\n' + output.replace(b'rx=140 tx=123', b'rx=143 tx=125')
            new = old.replace(b'rx=143', b'rx=142')
            check_dma(old)
            check_dma(new + b'\n' + FRAMING)
            counted = new.replace(b'stale=9', b'stale=16') + b'\n' + FRAMING + b'\n' + STALE_WRITES
            check_dma(counted)
            check_dma(counted, current=True)
            for bad in (counted.replace(b'stale=16', b'stale=9'), counted.replace(b'stale=16', b'stale=15'),
                        counted + b'\n' + STALE_WRITES):
                with self.assertRaises(RuntimeError):
                    check_dma(bad)
            with self.assertRaises(RuntimeError):
                check_dma(new, current=True)
            with self.assertRaises(RuntimeError):
                check_dma(old.replace(b'stale=9', b'stale=16'), current=True)
            with self.assertRaises(RuntimeError):
                check_dma(new)
            with self.assertRaises(RuntimeError):
                check_dma(old + b'\n' + FRAMING)
            check_dma(output.replace(b'recovered=2', b'recovered=3'))	# A look just before the IRQ
        for n in (38, 40, 41, 42):
            with self.subTest(tx=n), self.assertRaises(RuntimeError):
                check_dma(output.replace(b'tx=39', f'tx={n}'.encode()))
        for bad in (b'\n'.join(rows[:4]), output + b'\n' + rows[-1],
                    output.replace(b'rx=140', b'rx=139'), output.replace(b'tx=123', b'tx=124'),
                    b'\n'.join([rows[0], rows[2], rows[1], rows[3]]),
                    output.replace(b'rx=56', b'rx=55'),
                    output.replace(b'tx=26', b'tx=27'),
                    output.replace(b'tx=30', b'tx=29'),
                    output.replace(b'stalled=2', b'stalled=1'),
                    output.replace(b'stale=9', b'stale=8'),
                    output.replace(b'recovered=2', b'recovered=1'), output.replace(b'recovered=2', b'recovered=6'),
                    output.replace(b'rx=44 tx=30 stalled=2 stale=9 recovered=2', b'rx=44 tx=30 stalled=2 stale=9 recovered=3'),
                    output.replace(b'expired=2', b'expired=0')):
            with self.subTest(log=bad), self.assertRaises(RuntimeError):
                check_dma(bad)

    def test_data_history(self):
        from test_vm import check_data

        missing = b'Guest data=unavailable'
        rows = [b'Guest data=v1 posted=0 completed=0 discarded=0 pending=0 busy=0 faults=0',
                b'Guest data=v1 posted=33 completed=32 discarded=1 pending=0 busy=0 faults=0',
                b'Guest data=v1 posted=46 completed=40 discarded=6 pending=0 busy=1 faults=4',
                b'Guest data=v1 posted=56 completed=47 discarded=9 pending=0 busy=1 faults=4', missing]
        output = b'\r\n'.join(rows)
        with redirect_stdout(io.StringIO()):
            check_data(output)
        for bad in (output[:-1], output.replace(b'=40', b'=39'), output.replace(b'=6 ', b'=06 '),
                    output.replace(b'pending=0', b'pending=1'), output.replace(b'busy=1', b'busy=0'),
                    output.replace(b'=32', b'=4294967296'), output.replace(b'=47', b'=48'),
                    output.replace(b'faults=4', b'faults=0'), output+b'\n'+missing):
            with self.assertRaises(RuntimeError):
                check_data(bad)

    @patch('offline.report')
    def test_recovery_export(self, report):
        from test_vm import Lease, check_recovery, save_recoveries
        import offline
        from zipfile import ZipFile

        case = json.loads((EXAMPLES/'recovery-wan.json').read_bytes())
        report.return_value = {'crc32': case['crc32'], 'physical_trial': False}
        clean = case['after']['wan']
        active = case['after']['wan_active']
        retired = case['during']['wan']
        service = case['after']['onu']
        causes = ['signal', 'supply', 'isolation', 'watchdog']
        leases = {}
        for i in range(5):
            generation = f'generation={10+i}'
            key = service.replace('epoch=3', f'epoch={3+i}').replace('generation=10', generation)
            wan = active.replace('generation=10', generation)
            leases[key] = Lease(clean.replace('generation=10', generation), wan,
                                retired if i < 4 else wan, i < 4)
        rows = []
        grants = list(leases)
        for i, cause in enumerate(causes):
            case['before']['onu'] = grants[i]
            case['after']['onu'] = grants[i+1]
            for phase in ('before', 'during', 'after'):
                n = i + (phase == 'after')
                trip = i + (phase != 'before')
                deferred = sum(key != 'isolation' for key in causes[:trip])
                reason = causes[trip-1] if trip else 'none'
                state = 'idle' if phase == 'during' else 'running'
                case[phase].update(
                    guard=f'guard={state} last={reason} phase={5 if trip else 0} trips={trip}',
                    gtc=f'gtc=v1 o5={1+n} to1=0 polled=0 irq_faults=0',
                    dma=f'dma=v1 rx={8+2*n+deferred} tx={8+2*n} stalled=0 stale=0 recovered=0 expired=0',
                    data=f'data=v1 posted={19+trip} completed=19 discarded={n} pending={trip-n} busy=0 faults=0',
                    ingress=f'ingress=v1 accepted=15 stale=2 inactive={trip} rejected=3')
                for field in ('guard', 'gtc', 'dma', 'data', 'ingress', 'onu'):
                    value = case[phase][field]
                    rows.append(f'Recovery {cause} {phase} {field} {value}')
        log = ('unrelated console text\n' + '\n'.join(rows)).encode()
        with redirect_stdout(io.StringIO()):
            trials = check_recovery(log, leases)
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp)/'records.zip'
            save_recoveries(path, trials)
            with self.assertRaises(FileExistsError):
                save_recoveries(path, trials)
            with ZipFile(path) as archive:
                self.assertEqual(archive.namelist(), [f"qemu-{case['crc32']}-{c}.json" for c in causes])
                self.assertEqual([json.loads(archive.read(name)) for name in archive.namelist()], trials)
                self.assertNotIn(b'unrelated console text', path.read_bytes())
            summary, issues = offline.qemu_series(path.read_bytes(), case['crc32'])
            self.assertEqual(issues, [])
            self.assertEqual(len(summary), 4)
            self.assertEqual([r['management']['until_failure']['rx'] for r in summary], [1, 1, 0, 1])
            self.assertTrue(all(r['management']['resumption'] == {'rx': 2, 'tx': 2} for r in summary))
            self.assertTrue(offline.qemu_series(path.read_bytes(), 'ffffffff')[1])
            def export(items):
                stream = io.BytesIO()
                save_recoveries(stream, items)
                return stream.getvalue()
            from endpoint_history import _failovers
            markers = [f'rxfailover=v1 old={n} copper={2*n}'.encode() for n in range(1, 5)]
            delayed = json.loads(json.dumps(trials))
            for i, item in enumerate(delayed):
                for phase in ('before', 'during', 'after'):
                    value = i + int(phase == 'after')
                    item[phase]['ingress'] = item[phase]['ingress'].replace('stale=2', f'stale={value}')
            archive = export(delayed)
            _failovers(markers, archive, case['crc32'])
            for bad, records in ((markers, None), (markers, export(trials)), (markers[:3], archive),
                                 (markers[::-1], archive), (markers + markers[:1], archive)):
                with self.assertRaises(ValueError):
                    _failovers(bad, records, case['crc32'])
            for phase, group, old, new, issue in (
                    ('during', 'dma', 'rx=9', 'rx=8', 'channel withdrawal'),
                    ('during', 'dma', 'tx=8', 'tx=9', 'channel withdrawal'),
                    ('after', 'dma', 'tx=10', 'tx=9', 'two expected OMCI message pairs'),
                    ('after', 'dma', 'tx=10', 'tx=12', 'More OMCC responses'),
                    ('after', 'dma', 'expired=0', 'expired=1', 'Extra event'),
                    ('after', 'gtc', 'irq_faults=0', 'irq_faults=1', 'Extra event'),
                    ('after', 'gtc', 'to1=0', 'to1=1', 'Extra event')):
                changed = json.loads(json.dumps(trials))
                value = changed[0][phase][group]
                self.assertIn(old, value)
                changed[0][phase][group] = value.replace(old, new)
                # These counts are specific to the scripted QEMU traffic.
                self.assertFalse(offline.compare_recovery(json.dumps(changed[0]), case['crc32'])[1])
                self.assertIn(issue, ' '.join(offline.qemu_series(export(changed), case['crc32'])[1]))
            # The driver without engine status bits drains the queue itself in
            # the last two outages, so the data frame is no longer pending.
            drained = json.loads(json.dumps(trials))
            for n in (2, 3):
                item = drained[n]
                self.assertIn(f'discarded={n} pending=1', item['during']['data'])
                item['during']['data'] = item['during']['data'].replace(
                    f'discarded={n} pending=1', f'discarded={n+1} pending=0')
            self.assertEqual(offline.qemu_series(export(drained), case['crc32'])[1], [])
            # Both of these outages behave alike, and the first two never do.
            for changed in ([*trials[:3], drained[3]], [*drained[:3], trials[3]]):
                self.assertIn('pending DMA', ' '.join(offline.qemu_series(export(changed), case['crc32'])[1]))
            for i in range(2):
                changed = json.loads(json.dumps(drained))
                changed[i]['during']['data'] = changed[i]['during']['data'].replace(
                    f'discarded={i} pending=1', f'discarded={i+1} pending=0')
                self.assertIn('pending DMA', ' '.join(offline.qemu_series(export(changed), case['crc32'])[1]))
            for items in (trials[:3], trials[::-1]):
                with self.assertRaises(ValueError):
                    offline.qemu_series(export(items), case['crc32'])
            for old, new, issue in (('ifindex=6', 'ifindex=7', 'not continuous'),
                                    ('stale=2', 'stale=1', 'went backwards'),
                                    ('inactive=2', 'inactive=1', 'No evidence')):
                # Each edited trial still passes by itself.
                changed = trials.copy()
                raw = json.dumps(changed[1]).replace(old, new)
                self.assertEqual(offline.compare_recovery(raw, case['crc32'])[1], [])
                changed[1] = json.loads(raw)
                self.assertIn(issue, ' '.join(offline.qemu_series(export(changed), case['crc32'])[1]))
            for content, code in ((path.read_bytes(), 0), (export(changed), 1), (b'broken', 2)):
                path.write_bytes(content)
                run = offline_cli('--qemu-series', path, **report.return_value)
                self.assertEqual(run.returncode, code, run.stderr)
                if code != 2:
                    data = json.loads(run.stdout)
                    self.assertEqual(len(data['qemu_series']), 4)
                    self.assertFalse(data['physical_trial'])
        with self.assertRaisesRegex(RuntimeError, 'does not match DHCP grants'):
            check_recovery(log.replace(b'epoch=3 ', b'epoch=2 ', 1), leases)
        with self.assertRaisesRegex(RuntimeError, 'Incomplete WAN'):
            check_recovery(log, dict(list(leases.items())[:-1]))
        for flag in ('?', '1'):
            def altered(key):
                return key.replace('encrypted=0', 'encrypted=' + flag)
            with self.assertRaisesRegex(RuntimeError, 'Unexpected signal recovery findings'):
                check_recovery(altered(log.decode()).encode(), {altered(k): v for k, v in leases.items()})

    def test_dhcp_history(self):
        from test_vm import check_dhcp

        grant = (EXAMPLES/'onu.status').read_bytes().strip()
        rows = []
        for i, lost in enumerate((0, 0, 1, 0, 1, 1, 1, 0)):
            generation = 9 + i
            active = f'Guest WAN wan=v2 vid=600 ifindex=7 generation={generation} allowed=1 up=1 carrier=1 ipv4=1 stale=0'.encode()
            retired = b'Guest WAN wan=v2 vid=600 ifindex=7 generation=0 allowed=0 up=0 carrier=0 ipv4=1 stale=1'
            rows += [b'Guest binding ' + grant.replace(b'generation=9', f'generation={generation}'.encode()),
                     f'wan=v2 vid=600 ifindex=7 generation={generation} allowed=1 up=0 carrier=0 ipv4=0 stale=0'.encode(),
                     active, retired if lost else active,
                     (f'Guest DHCP 600 round={i+1} generation={generation} lease=120 '
                      f'dns=ok cleanup=ok retired={lost}').encode()]
        output = b'\r\n'.join(rows)
        with redirect_stdout(io.StringIO()):
            check_dhcp(output)
        for bad in (output[:-1], output + b'\n' + rows[1], output.replace(b'ipv4=0', b'ipv4=1'),
                    output.replace(b'ifindex=7', b'ifindex=8', 1), output.replace(b'up=0', b'up=1'),
                    output.replace(b'allowed=1', b'allowed=0'), output.replace(b',600,', b',601,'),
                    output.replace(b'ipv4=1', b'ipv4=2'), output.replace(b'generation=0', b'generation=11'),
                    output.replace(b'9 lease=', b'10 lease='), output.replace(b'9 allowed', b'8 allowed'),
                    output.replace(b'lease=120', b'lease=0120'), output.replace(b'retired=1', b'retired=0'),
                    output.replace(b'cleanup=ok', b'cleanup=no'), output.replace(b'dns=ok', b'dns=no')):
            with self.assertRaises(RuntimeError):
                check_dhcp(bad)

    def test_guest_status_contention(self):
        self.run_host_test('guest_status')

    def test_gmac_irq(self):
        self.run_host_test('rx_irq')

    def test_gmac_owner(self):
        self.run_host_test('gmac_owner')

    def test_gmac_doorbell(self):
        # Compile the shipped doorbell and check what it does after a stop.
        patch = (HERE/'gmac.patch').read_text()
        added = ''.join(line[1:]+'\n' for line in patch.splitlines() if line.startswith('+'))
        start = added.index('static int rtl960x_gmac_kick(')
        kick = added[start:added.index('\n}\n', start)+3]
        program = r'''
#include <assert.h>
#include <errno.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
typedef uint32_t u32;
#define __iomem
#define unlikely(x) (x)
#define BIT(n) (1U << (n))
#define GMAC_IO_CMD 0x1434
#define IO_CMD_TX_POLL BIT(0)
#define TX_TIMER_DELAY 1
#define container_of(p, type, field) ((type *)((char *)(p) - offsetof(type, field)))
#define lockdep_assert_held(p) assert(*(p))
struct uf_gmac_tx_port { int unused; };
struct rtl960x_gmac {
    struct uf_gmac_tx_port management;
    void *base;
    u32 io_cmd;
    int tx_lock, tx_timer;
};
static unsigned long jiffies;
static unsigned int timers, writes;
static u32 word;
static char bus[0x1500];
static void mod_timer(int *timer, unsigned long at) { (void)timer; (void)at; timers++; }
static void writel(u32 value, void *at)
{
    assert(at == bus + GMAC_IO_CMD);
    word = value;
    writes++;
}
''' + kick + r'''
int main(void)
{
    struct rtl960x_gmac priv = { .base = bus, .tx_lock = 1, .io_cmd = 0x40000030 };

    assert(!rtl960x_gmac_kick(&priv.management, false) && !timers && writes == 1);
    assert(word == 0x40000031);
    assert(!rtl960x_gmac_kick(&priv.management, true) && timers == 1 && writes == 2);
    priv.io_cmd = 0;
    assert(rtl960x_gmac_kick(&priv.management, true) == -ENETDOWN);
    assert(rtl960x_gmac_kick(&priv.management, false) == -ENETDOWN);
    assert(timers == 1 && writes == 2);
    return 0;
}
'''
        with tempfile.TemporaryDirectory() as tmp:
            binary = Path(tmp)/'doorbell'
            subprocess.run(['cc', *INCLUDES, '-std=gnu11', '-O2', '-Wall', '-Wextra', '-Werror',
                            '-x', 'c', '-', '-o', binary], input=program, text=True, check=True)
            subprocess.run([binary], check=True, timeout=5)
        # The word is set after the engines start and cleared before they stop.
        live = patch.index('+\tpriv->io_cmd = RTL9607C_IO_CMD_CONFIG')
        self.assertLess(patch.index('IO_CMD_RX_ENABLE | IO_CMD_TX_ENABLE);'), live)
        dead = patch.index('+\tpriv->io_cmd = 0;')
        self.assertLess(dead, patch.index(' \trtl960x_gmac_stop_hw(priv);', dead))
        self.assertEqual(patch.count('priv->io_cmd = '), 2)

    def test_gmac_ring2(self):
        self.run_host_test('rx_ring')

    def test_omcc_ring(self):
        self.run_host_test('omcc_ring')

    def test_omcc_duplex(self):
        self.run_host_test('omcc_duplex')

    def test_omcc_gate(self):
        self.run_host_test('omcc_gate')

    def test_queue_map(self):
        self.run_host_test('qmap')

    def test_gem_status(self):
        self.run_host_test('gem')

    def test_supply_gpio(self):
        self.run_host_test('supply_gpio')

    def test_calibration(self):
        self.run_host_test('calibration')
        self.run_host_test('transceiver')

    def test_laser_switch(self):
        self.run_host_test('panel')

    def test_front_lights(self):
        self.run_host_test('lights')

    def test_laser_chip(self):
        self.run_host_test('start')

    def test_board(self):
        self.run_host_test('board')

    def test_session_owner(self):
        self.run_host_test('session')

    def test_provisioning(self):
        self.run_host_test('provision')

    def test_burst_timing(self):
        self.run_host_test('mac')
        subprocess.run([sys.executable, '-B', TESTS/'factory/check_mac.py', '--timing-only', '--count', '1000'],
                       check=True, timeout=15)

    def test_line_owner(self):
        self.run_host_test('uplink')

    def test_packet_buffer(self):
        self.run_host_test('ponip')

    def test_ufwifi_pins(self):
        self.run_host_test('ufwifi')

    def test_lane_guard(self):
        self.run_host_test('lane')

    def test_receiver(self):
        self.run_host_test('receiver')

    def test_stop_causes(self):
        """The page and onu_guard use the same words, one for each cause."""
        guard, panel = ((HERE/f'rtl9607c_{name}.c').read_text() for name in ('controller', 'panel'))
        words = [dict(re.findall(r'\[(UF_TRIP_[A-Z0-9]+)\] = "([a-z]+)"', text)) for text in (guard, panel)]
        causes = re.search(r'enum uf_trip \{([^}]+)\}', (HERE/'rtl9607c_controller.h').read_text())[1]
        self.assertEqual(words[0], words[1])
        self.assertEqual(set(words[0]), set(re.findall(r'UF_TRIP_\w+', causes)))

    def run_host_test(self, name):
        with tempfile.TemporaryDirectory() as tmp:
            binary = Path(tmp)/name
            if name in ('calibration', 'transceiver', 'board', 'start'):
                from test_shared import calibration_types
                calibration_types(Path(tmp))
            if name == 'board':
                from test_shared import board_code
                board_code(Path(tmp))
            if name == 'provision':
                from test_shared import provision_code
                provision_code(Path(tmp))
            if name == 'ponip':
                from test_shared import ponip_code
                ponip_code(Path(tmp))
            if name == 'panel':
                from test_shared import panel_code
                panel_code(Path(tmp))
            if name == 'session':
                from test_shared import session_code
                session_code(Path(tmp))
            if name in ('qmap', 'gem', 'rx_ring'):
                from test_shared import service_types
                service_types(Path(tmp))
            if name == 'omcc_ring':
                from test_shared import omcc_rx_code
                omcc_rx_code(Path(tmp))
            if name == 'omcc_duplex':
                from test_shared import omcc_duplex_code
                omcc_duplex_code(Path(tmp))
            if name == 'uplink':
                from test_shared import uplink_code
                uplink_code(Path(tmp))
            if name in ('lane', 'receiver'):
                from test_shared import line_tests
                line_tests(Path(tmp))
            subprocess.run(['cc', *INCLUDES, '-std=c11', '-O2', '-Wall', '-Wextra', '-Werror', '-I', tmp,
                            TESTS/f'driver/test_{name}.c', *([HERE/'reset_writer.c'] if name == 'lane' else []),
                            '-o', binary], check=True)
            subprocess.run([binary], check=True, timeout=5)

    def test_wan_read_contention(self):
        # Exercise the guest reader in memory. Success after a malformed
        # first row must never be mistaken for a successful retry.
        source = (TESTS/'vm/guest_dhcp.h').read_text()
        reader = source[source.index('static void read_attribute('):source.index('static unsigned int wan_sample(')]
        program = r'''
#define _GNU_SOURCE
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#define WAN_NAME "test"
#define if_nametoindex(name) 6
#define CHECK(ok) do { if (!(ok)) exit(100 + opens); } while (0)
static int opens, reads, waits, fault;
static ssize_t sample(void *cookie, char *buf, size_t size)
{
    const char *data = "wan=v2 vid=600 ifindex=6 generation=9 allowed=1 up=1 carrier=1 ipv4=1 stale=0\n";
    (void)cookie;
    if (reads++)
        return 0;
    if (opens <= fault || (fault == -1 && opens == 1)) {
        errno = fault == -1 ? EIO : EBUSY;
        return -1;
    }
    if (opens == 1 && fault == -2) data = "";
    if (opens == 1 && fault == -3) data = "wan=v2 vid=600";
    if (opens == 1 && fault == -4) data = "wan=v2 vid=600 ifindex=6 generation=9 allowed=1 up=1 carrier=1 ipv4=0 stale=0\n";
    CHECK(strlen(data) < size);
    memcpy(buf, data, strlen(data));
    return strlen(data);
}
static FILE *open_sample(void)
{
    reads = 0;
    opens++;
    return fopencookie(NULL, "r", (cookie_io_functions_t){ .read = sample });
}
#define fopen(path, mode) ((void)(path), open_sample())
#define usleep(us) (++waits)
''' + reader + r'''
int main(int argc, char **argv)
{
    CHECK(argc == 2);
    fault = atoi(argv[1]);
    int generation = wan_read(1, 1, 1, NULL);
    /* Only a rejection inside wan_read may use the CHECK exit codes. */
    if (generation != 9 || waits != fault || opens != fault + 1)
        return 1;
    return 0;
}
'''
        with tempfile.TemporaryDirectory() as tmp:
            binary = Path(tmp)/'wan'
            subprocess.run(['cc', *INCLUDES, '-std=c11', '-O2', '-Wall', '-Wextra', '-Werror',
                            '-x', 'c', '-', '-o', binary], input=program, text=True, check=True)
            for fault, code in ((0, 0), (1, 0), (9, 0), (10, 110), (-1, 101), (-2, 101), (-3, 101), (-4, 101)):
                with self.subTest(fault=fault):
                    self.assertEqual(subprocess.run([binary, str(fault)]).returncode, code)

    def test_lease_timer_history(self):
        from test_vm import check_lease_timer, check_shutdown

        active = (EXAMPLES/'wan.status').read_bytes().strip()
        empty = active.replace(b'ipv4=1', b'ipv4=0')
        rows = [b'Guest WAN ' + active, b'Guest WAN ' + active,
                b'Guest DHCP 600 round=1 generation=9 lease=120 dns=ok cleanup=ok retired=0',
                b'Lease bound ' + active, b'Lease renewed ' + active,
                b'Lease deconfigured ' + empty, b'Lease expired ' + empty,
                b'Lease timing renew_ms=16001 retry_ms=16002 rebind_ms=20003 deconfig_ms=24170 '
                b'checked_ms=32018 unicast=2 broadcast=3', b'Lease recovered ' + active,
                b'Lease released ' + empty, b'Guest WAN ' + active.replace(b'generation=9', b'generation=10')]
        output = b'\r\n'.join(rows)
        renew = b'udhcpc: sending renew to server 198.51.100.2'
        obtained = b'udhcpc: lease of 198.51.100.121 obtained from 198.51.100.2, lease time 32'
        broadcast = b'udhcpc: broadcasting renew'
        lost = b'udhcpc: lease lost, entering init state'
        discover = b'udhcpc: broadcasting discover'
        events = [renew, obtained, rows[4], renew, renew, broadcast, broadcast, broadcast, lost]

        def capture(sequence):
            return b'\r\n'.join([obtained, *rows[:4], *sequence, discover, *rows[5:]])

        with redirect_stdout(io.StringIO()):
            check_lease_timer(output)
            check_lease_timer(capture(events), require_client=True)
        for i in range(len(events)):
            for change in ([], [events[i]] * 2):
                with self.subTest(i=i, change=change), self.assertRaises(RuntimeError):
                    check_lease_timer(capture(events[:i] + change + events[i+1:]), require_client=True)
        for bad in (output, capture(events).replace(b'lease time 32', b'lease time 120'),
                    capture(events).replace(b'198.51.100.2', b'198.51.100.3'),
                    capture(events[:4] + [discover] + events[4:]),
                    capture(events[:4] + [broadcast, renew] + events[6:])):
            with self.assertRaisesRegex(RuntimeError, 'client renewal sequence'):
                check_lease_timer(bad, require_client=True)
        failed = b'\n'.join([rows[3], renew, broadcast, broadcast, broadcast, lost, b'UF_ONU_VM_FAILED'])
        with self.assertRaisesRegex(RuntimeError, 'before first renewal .*1 unicast, 3 broadcast'):
            check_shutdown(failed)
        timeout = b'\r\n'.join([rows[3], renew, broadcast, broadcast, broadcast,
                                 b'IP test line 60: recv(fd, &msg, sizeof(msg), MSG_TRUNC) == sizeof(msg)',
                                 b'ip: Resource temporarily unavailable', b'UF_ONU_VM_FAILED'])
        with self.assertRaisesRegex(RuntimeError, 'first DHCP renewal callback .*1 unicast, 3 broadcast'):
            check_shutdown(timeout)
        for other in (timeout.replace(renew, obtained), timeout.replace(b'recv(', b'send('),
                      timeout.replace(b'Resource temporarily unavailable', b'Invalid argument')):
            with self.assertRaisesRegex(RuntimeError, 'failed test before shutdown'):
                check_shutdown(other)
        with self.assertRaisesRegex(RuntimeError, 'failed test before shutdown'):
            check_shutdown(capture(events) + b'\nUF_ONU_VM_FAILED')
        for bad in (b'\n'.join(rows[:-2]), output + b'\n' + rows[3],
                    output.replace(rows[6], b'Lease expired ' + active),
                    output.replace(rows[5], b'Lease deconfigured ' + active),
                    output.replace(rows[9], b'Lease released ' + active),
                    output.replace(rows[4], rows[4].replace(b'ifindex=7', b'ifindex=9')),
                    output.replace(rows[8], rows[8].replace(b'generation=9', b'generation=10')),
                    output.replace(b'carrier=1', b'carrier=0'), output.replace(b'bound ', b'renewed '),
                    output.replace(b'=16001', b'=9000'), output.replace(b'=32018', b'=29999'),
                    output.replace(b'=16002', b'=21000'), output.replace(b'=24170', b'=35000'),
                    output.replace(b'=24170', b'=20003'), output.replace(b'=20003', b'=16002'),
                    output.replace(b'=32018', b'=42001'), output.replace(b'=16001', b'=016001'),
                    output.replace(b'broadcast=3', b'broadcast=0'), output.replace(b'unicast=2', b'unicast=0'),
                    output.replace(b'unicast=2', b'unicast=18'), output.replace(b'ipv4=1', b'ipv4=01')):
            with self.assertRaises(RuntimeError):
                check_lease_timer(bad)

    def test_queue_trace(self):
        from test_vm import queue_capture

        doc = json.loads((EXAMPLES/'queues.json').read_bytes())
        rows = [b'Guest binding ' + (EXAMPLES/'onu.status').read_bytes().strip(),
                b'Guest queue offer 2 4 9 42 1451 1724 325 0 0 53 87']
        for i, sample in enumerate(doc['readings']):
            active = int(i in (3, 4))
            rows.append(f"Guest queue {i} {sample['ns']} 2 4 9 {active} {active} "
                        f"{int(sample['rx_idle'])} {int(sample['tx_idle'])} "
                        "32769 325 32770 35 0 0 53 87 17 2".encode())
        raw = b'\r\n'.join(rows)
        with redirect_stdout(io.StringIO()):
            self.assertEqual(json.loads(queue_capture(raw, doc['crc32'])), doc)
        for bad in (raw.replace(rows[3], rows[4]), raw.replace(rows[-1], b''),
                    raw.replace(b'42 1451', b'42 1450'), raw.replace(b' 53 87 17', b' 57 88 17'),
                    raw.replace(b' 4 9 1 1 ', b' 4 9 2 1 '), raw + b'\n' + rows[-1],
                    raw.replace(b' 0 0 1 1 32769', b' 0 0 0 1 32769', 1),
                    raw.replace(b' 0 0 1 1 32769', b' 0 0 1 2 32769', 1),
                    raw.replace(b' 4 9 0 0 ', b' 4 9 0 1 '), raw.replace(b'17 2', b'17')):
            with self.assertRaises((RuntimeError, ValueError)):
                queue_capture(bad, doc['crc32'])

    def test_cutover_history(self):
        from test_vm import check_cutover

        initial = b'wan=v2 vid=600 ifindex=6 generation=9 allowed=1 up=0 carrier=0 ipv4=0 stale=0'
        current = b'Cutover wan=v2 vid=600 ifindex=6 generation=10 allowed=1 '
        empty = current + b'up=0 carrier=0 ipv4=0 stale=0'
        rows = [initial, current.replace(b'=10 ', b'=9 ') + b'up=1 carrier=1 ipv4=2 stale=0',
                current + b'up=0 carrier=0 ipv4=2 stale=1', current + b'up=0 carrier=0 ipv4=1 stale=1',
                empty, current + b'up=1 carrier=1 ipv4=1 stale=0', empty]
        output = b'\n'.join(rows)
        with redirect_stdout(io.StringIO()):
            check_cutover(output)
        for bad in (b'\n'.join(rows[:-1]), output + b'\n' + empty, output.replace(rows[3], empty),
                    output.replace(b'ipv4=1 stale=1', b'ipv4=1 stale=0'),
                    output.replace(b'generation=10', b'generation=11'),
                    output.replace(b'stale=1', b'stale=0'), output.replace(b'ifindex=6', b'ifindex=8', 1),
                    output.replace(b'ipv4=2', b'ipv4=02')):
            with self.assertRaises(RuntimeError):
                check_cutover(bad)

    def test_ingress_history(self):
        from test_vm import check_ingress

        rows = [b'Guest ingress=v1 accepted=0 stale=0 inactive=0 rejected=0',
                b'Guest ingress=v1 accepted=515 stale=1 inactive=1 rejected=18',
                b'Guest ingress=v1 accepted=517 stale=61 inactive=1 rejected=18',
                b'Guest ingress=v1 accepted=717 stale=64 inactive=4 rejected=18',
                b'Guest ingress=unavailable']
        output = b'\r\n'.join(rows)
        with redirect_stdout(io.StringIO()):
            check_ingress(output)
        for bad in (output[:-1], output.replace(b'=517', b'=518'), output.replace(b'=61', b'=60'),
                    output.replace(b'=64', b'=63'), output.replace(b'stale=1', b'stale=0'),
                    output.replace(b'=18', b'=018'), output.replace(b'=717', b'=4294967296'),
                    output.replace(b'inactive=4', b'inactive=2'), output+b'\n'+rows[-1]):
            with self.assertRaises(RuntimeError):
                check_ingress(bad)

    def test_gtc_history(self):
        from test_vm import check_gtc

        rows = [
            b'Guest gtc=v1 o5=0 to1=0 polled=0 irq_faults=0',
            b'Guest gtc=v1 o5=82 to1=9 polled=2 irq_faults=7',
            b'Guest gtc=v1 o5=83 to1=9 polled=5 irq_faults=7',
            b'Guest gtc=v1 o5=87 to1=9 polled=6 irq_faults=7',
            b'Guest gtc=v1 o5=88 to1=9 polled=7 irq_faults=7',
        ]
        output = b'\r\n'.join(rows)
        with redirect_stdout(io.StringIO()):
            check_gtc(output)
        for bad in (b'\n'.join(rows[:3]), output+b'\n'+rows[0],
                    output.replace(b'polled=0', b'polled=1'),
                    output.replace(b'polled=5', b'polled=4'),
                    output.replace(b'polled=6', b'polled=4'),
                    output.replace(b'polled=6', b'polled=4294967296'),
                    output.replace(b'o5=87', b'o5=86'),
                    output.replace(b'o5=88', b'o5=87'),
                    output.replace(b'to1=9', b'to1=8'),
                    output.replace(b'irq_faults=7', b'irq_faults=0')):
            with self.assertRaises(RuntimeError):
                check_gtc(bad)

    def test_ipv4_route(self):
        self.run_host_test('route')

    def test_tcp_stats(self):
        self.run_host_test('tcp_stats')

    def test_management(self):
        self.run_host_test('management')

    def test_endpoint_snapshot(self):
        # Simulate a packet crossing each of the two baseline reads. No
        # namespace operation, network traffic, or host statistics access.
        source = (TESTS/'vm/guest_path.h').read_text()
        sample = source[source.index('struct endpoint_sample {'):source.index('/* Queue a window')]
        program = r'''
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#define IFNAMSIZ 16
#define CHECK(ok) do { if (!(ok)) exit(100 + pairs); } while (0)
#define setns(fd, mode) ((fd) < 0)
#define usleep(delay) ((void)(delay))
#define if_nametoindex(name) (strcmp(name, "pon0") ? 4 : 5)
static int fault, pairs, reads, waits;
static unsigned long long clock_ns(void) { return reads; }
static FILE *device(void)
{
    char row[160];
    unsigned int n = reads++ / 2;
    int local = (reads & 1), delta = n && ((fault == 1 && local) || (fault == 2 && !local));
    if (fault == 3) delta = n;
    if (!local) pairs++;
    int len = snprintf(row, sizeof(row), " lo: 0 0\n %s: 512 %d 0 8 0 0 0 0 1024 19 0 1 0 0 0 0\n",
                       local ? "pon0" : "ufwan0", 7 + delta);
    static char buf[320];
    memcpy(buf, row, len);
    if (fault == 7) memcpy(buf+len, row, len);
    return fmemopen(buf, fault == 6 ? 16 : fault == 7 ? len*2 : len, "r");
}
#define fopen(path, mode) device()
static void read_attribute(const char *name, char *line, size_t size)
{
    const char *value = "ingress=v1 accepted=7\n";
    if (strstr(name, "binding"))
        value = fault == 4 && pairs ? "binding=v1 generation=8\n" : "binding=v1 generation=7\n";
    if (strstr(name, "data"))
        value = fault == 5 && !waits++ ? "data=v1 pending=1 busy=0\n" : "data=v1 pending=0 busy=0\n";
    snprintf(line, size, "%s", value);
}
''' + sample + r'''
int main(int argc, char **argv)
{
    CHECK(argc == 2);
    fault = atoi(argv[1]);
    path_snapshot(1, 2, "pon0", "before");
    CHECK(pairs == (fault ? 4 : 2));
    return 0;
}
'''
        with tempfile.TemporaryDirectory() as tmp:
            binary = Path(tmp)/'snapshot'
            subprocess.run(['cc', *INCLUDES, '-std=c11', '-Wall', '-Wextra', '-Werror', '-x', 'c', '-', '-o', binary],
                           input=program.encode(), check=True)
            for fault, expected in enumerate((0, 0, 0, 120, 102, 0, 100, 100)):
                with self.subTest(fault=fault):
                    p = subprocess.run([binary, str(fault)], stdout=subprocess.PIPE, timeout=3)
                    self.assertEqual(p.returncode, expected)
                    if expected:
                        self.assertEqual(p.stdout, b'')
                    else:
                        self.assertEqual(p.stdout.count(b'endpoint=v1'), 2)
                        self.assertIn(b'pending=0', p.stdout)
                        self.assertEqual(p.stdout.count(b'rx=8 '), int(fault in (1, 2)))

    def test_virtual_paths(self):
        from test_vm import check_paths

        ports = ['pon0', 'pon0.600', 'pon0.303', 'pon0.600', 'pon0'] + ['pon0.600'] * 6
        output = b'\r\n'.join(
            f'Guest path {port} udp=32/32 bytes=1024 p50_ns=1000 p95_ns=2000 '
            'tcp=32768 up_ns=327680 down_ns=655360'.encode() for port in ports)
        log = io.StringIO()
        with redirect_stdout(log):
            check_paths(output)
        self.assertIn('352 UDP echoes', log.getvalue())
        self.assertIn('800.00 up, 400.00 down', log.getvalue())
        for bad in (output.split(b'\r\n', 1)[1], output.replace(b'32/32', b'31/32', 1),
                    output.replace(b'pon0.303', b'pon0.600'),
                    output.replace(b'p95_ns=2000', b'p95_ns=999'),
                    output.replace(b'down_ns=655360', b'down_ns=0')):
            with self.assertRaises(RuntimeError):
                check_paths(bad)

    def test_guard_history(self):
        from test_vm import check_guard

        # Startup failures and recovery events in a single controller lifetime.
        output = b'\r\n'.join([
            b'Guest guard=idle last=supply phase=2 trips=9',
            b'Guest guard=running last=supply phase=2 trips=9',
            b'Guest guard=idle last=signal phase=5 trips=10',
            b'Guest guard=running last=signal phase=5 trips=10',
            b'Guest guard=idle last=supply phase=5 trips=11',
            b'Guest guard=running last=supply phase=5 trips=11',
            b'Guest guard=idle last=isolation phase=5 trips=12',
            b'Guest guard=running last=isolation phase=5 trips=12',
            b'Guest guard=idle last=watchdog phase=5 trips=13',
            b'Guest guard=running last=watchdog phase=5 trips=13',
            b'Guest guard=running last=data phase=5 trips=14',
            b'Guest guard=blocked last=shutdown phase=0 trips=15',
            b'Guest guard=blocked last=shutdown phase=0 trips=15',
        ])
        with redirect_stdout(io.StringIO()):
            check_guard(output)
        for bad in (output.split(b'\r\n', 1)[1], output+b'\n'+output,
                    output.replace(b'trips=9', b'trips=0'),
                    output.replace(b'trips=9', b'trips=4294967296'),
                    output.replace(b'trips=11', b'trips=10', 1),
                    output.replace(b'guard=blocked', b'guard=idle'),
                    output.replace(b'last=signal', b'last=supply'),
                    output.replace(b'last=isolation', b'last=data'),
                    output.replace(b'last=watchdog', b'last=omcc'),
                    output.replace(b'phase=5', b'phase=4')):
            with self.assertRaises(RuntimeError):
                check_guard(bad)


if __name__=='__main__':
    unittest.main()
