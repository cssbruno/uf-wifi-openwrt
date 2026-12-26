"""Checks on the PC for the WAN image: receive test, settings store and start-up scripts."""
import lzma
import os
from pathlib import Path
import re
import select
import shutil
import stat
import struct
import subprocess as sp
import sys
import tempfile
import unittest
import zlib

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from common import GPON, INCLUDES, OPENWRT, TESTS, requires_dtb, run_c
HERE = OPENWRT
import router
from verify import get_initramfs
import wan


class Native(unittest.TestCase):
    @unittest.skipUnless(shutil.which('node'), 'Needs node')
    def test_stopped_instance_has_no_active_phase(self):
        source = (HERE/'wan/ufwan.uc').read_text()
        controller = source[source.index("const name ="):source.index('\nreturn {\n    status,')]
        check = r"""
const assert = require('assert').strict;
const item = { running: false, command: [path, '600'] };
const type = v => Array.isArray(v) ? 'array' : typeof v;
const length = v => v.length, match = (v, pattern) => v.match(pattern);
const fs = {readfile: () => 'wan=v1 vid=600 phase=active\n', unlink: () => true};
const saved = {state: () => null}, http = {formvalue: () => 'stop'};
let stopped = false;
const ubus = {error: () => false, call: (_, method) => {
    if (method === 'delete') stopped = true;
    return {[name]: {instances: {wan: item}}};
}};
assert.equal(status().phase, 'Starting');
item.running = true;
assert.match(status().phase, /^Connected/);
item.running = false;
assert.equal(update()[0], true);
assert.equal(stopped, true);
"""
        sp.run(['node', '-e', controller + check], check=True, timeout=10)

    @unittest.skipUnless(shutil.which('node'), 'Needs node')
    def test_unconfirmed_identity_and_erase(self):
        source = wan.patched(('ufgpon.uc', 'gpon.ut'), HERE/'wan/gpon-panel.patch')['ufgpon.uc'].decode()
        controller = re.search(r'^function apply\(http\) \{.*?^}', source, re.M | re.S)[0]
        check = """
const assert = require('assert').strict;
const type = v => typeof v, match = (v, pattern) => v.match(pattern), split = (v, sep) => v.split(sep);
const length = v => v.length, substr = (v, pos, len) => v.substr(pos, len), uc = v => v.toUpperCase();
const secret = 'ram', fs = {unlink: () => false, stat: () => ({size: 10})};
const saved = {save: changes => !changes.serial, erase: () => true};
const ready = () => true, read = () => '', write = () => true;
const call = action => apply({formvalue: name => ({action, sn: 'TEST00000000', mac: '', sure: 'yes'})[name]});
assert.equal(call('forget-slid')[0], false);
assert.equal(call('erase-all')[0], false);
assert.match(call('identity')[1], /Check which data/);
"""
        sp.run(['node', '-e', controller + check], check=True, timeout=10)

    def test_nested_profiles(self):
        import fiber_bank

        def current():
            return {key: getattr(router, key) for key in router.BASE_PROFILE}
        with wan.identity():
            for other in (wan, fiber_bank):
                with self.assertRaisesRegex(ValueError, 'interrupted'):
                    with other.identity():
                        self.assertEqual(current(), {**router.BASE_PROFILE, **other.OWN})
                        raise ValueError('interrupted')
                self.assertEqual(current(), wan.OWN)
        self.assertEqual(current(), router.BASE_PROFILE)

    def compile_and_run(self, source, *flags):
        with tempfile.TemporaryDirectory() as folder:
            binary = Path(folder)/'test'
            sp.run(['cc', *INCLUDES, *flags, '-Wall', '-Wextra', '-Werror', '-O2', '-fsanitize=undefined',
                    '-fsanitize-undefined-trap-on-error', TESTS/source, '-o', binary], check=True)
            sp.run([binary], check=True)

    def test_receive(self):
        self.compile_and_run('driver/test_receive.c', '-std=c11', '-pedantic')

    def test_switch_probe_before_spi(self):
        """Run the actual readiness check with an absent, deferred and bound switch."""
        patch = (HERE/'wan/spi.patch').read_text()
        source = '\n'.join(line[1:] for line in patch.splitlines() if line.startswith(('+', ' ')))
        ready = re.search(r'^static bool uf_switch_ready\(void\).*?^}', source, re.M | re.S)[0]
        self.assertRegex(source, r'if \(!uf_switch_ready\(\)\)\s+return -EPROBE_DEFER;\s+ctrl = devm_spi_alloc_host')
        fixture = """
#include <assert.h>
#include <stdbool.h>
#include <string.h>
struct platform_device { int dev; };
static struct device_node { int value; } node;
static struct platform_device sw;
static int stage, nodes, devices, locked;
static bool of_machine_is_compatible(const char *s) {
    assert(!strcmp(s, "ubnt,uf-wifi"));
    return stage >= 0;
}
static struct device_node *of_find_compatible_node(void *a, void *b, const char *s) {
    assert(!a && !b && !strcmp(s, "realtek,rtl9607c-switch"));
    if (!stage) return NULL;
    nodes++;
    return &node;
}
static struct platform_device *of_find_device_by_node(struct device_node *p) {
    assert(p == &node && nodes == 1);
    if (stage == 1) return NULL;
    devices++;
    return &sw;
}
static void of_node_put(struct device_node *p) { assert(p == &node); nodes--; }
static void device_lock(int *p) { assert(p == &sw.dev && !locked); locked++; }
static bool device_is_bound(int *p) { assert(p == &sw.dev && locked == 1); return stage == 3; }
static void device_unlock(int *p) { assert(p == &sw.dev); locked--; }
static void put_device(int *p) { assert(p == &sw.dev && !locked); devices--; }
""" + ready + """
int main(void) {
    for (stage = -1; stage <= 3; stage++) {
        assert(uf_switch_ready() == (stage < 0 || stage == 3));
        assert(!nodes && !devices && !locked);
    }
}
"""
        with tempfile.TemporaryDirectory() as folder:
            source = Path(folder)/'probe.c'
            source.write_text(fixture)
            self.compile_and_run(source, '-std=c11')

    def test_flash_cannot_shadow_reserved_windows(self):
        for start in (0x1030000, 0x1a10000):
            with self.assertRaisesRegex(ValueError, 'Duplicate flash window'):
                wan.flash_nodes(extra=(start, 4096))

    def test_concurrent_profiles(self):
        from concurrent.futures import ThreadPoolExecutor
        from threading import Event
        import fiber_bank

        started = Event()
        entered = Event()

        def build():
            started.set()
            with fiber_bank.identity():
                entered.set()
                return router.FILENAME

        with ThreadPoolExecutor(max_workers=1) as pool:
            with wan.identity():
                task = pool.submit(build)
                self.assertTrue(started.wait(2))
                self.assertFalse(entered.wait(.1))
                self.assertEqual(router.FILENAME, wan.FILENAME)
            self.assertEqual(task.result(timeout=2), fiber_bank.FILENAME)
        self.assertEqual(router.FILENAME, router.BASE_PROFILE['FILENAME'])

    def test_store(self):
        self.compile_and_run('image/test_settings.c', '-std=gnu11', '-D_GNU_SOURCE')

    def test_store_after_damage(self):
        run_c('image/test_settings_damage.c', '-std=gnu11', '-D_GNU_SOURCE')

    def test_settings_tool(self):
        run_c('image/test_settings_tool.c', '-std=gnu11', '-D_GNU_SOURCE')


class Saved(unittest.TestCase):
    """The start-up script against a fake store and driver."""
    FAKE = r'''
uf-settings() {
    case "$1:${2:-}" in
        get:slid-raw) [ -f "$lab/store/slid" ] && printf %s "$(cat "$lab/store/slid")" ;;
        get:*) cat "$lab/store/$2" 2>/dev/null ;;
        status:)
            if [ -f "$lab/broken" ]; then cat "$lab/broken"; return 1; fi
            echo 'settings=v1 state=saved' ;;
        *) echo "$1" >> "$lab/calls"; [ "$1" != set ] || cat > "$lab/given"; [ ! -e "$lab/refuse" ] ;;
    esac
}
logger() { echo "$*"; }
sleep() { echo >> "$lab/waits"; }
'''

    def setUp(self):
        folder = tempfile.TemporaryDirectory()
        self.addCleanup(folder.cleanup)
        self.lab = Path(folder.name)
        for name in ('store', 'pon0', 'tmp'):
            (self.lab/name).mkdir()

    def run_script(self, *args, given='', driver=None, **store):
        for name, value in store.items():
            (self.lab/'store'/name).write_text(value + '\n')
        text = (HERE/'wan/uf-saved').read_text()
        for old, new in (('/sys/class/net/pon0', '$lab/pon0'), ('/tmp/', '$lab/tmp/'),
                         ('/sys/kernel/debug/', '$lab/'), ('PATH=/usr/sbin:/usr/bin:/sbin:/bin', 'PATH=/usr/bin:/bin')):
            self.assertIn(old, text)
            text = text.replace(old, new)
        if driver is not None:
            # A plain file cannot answer. Give the driver's reply after the request.
            before = '        { read -r now_serial now_mac < '
            self.assertEqual(text.count(before), 1)
            text = text.replace(before, f'        mv "$pon/onu_identity" "$lab/request"; echo "{driver}" > "$pon/onu_identity"\n' + before)
        (self.lab/'script').write_text(f'lab={self.lab}\n' + self.FAKE + text)
        return sp.run(['bash', self.lab/'script', *args], input=given, capture_output=True, text=True, timeout=30)

    def request(self):
        path = self.lab/'request'
        return path.read_text() if path.exists() else None

    def test_everything_at_power_on(self):
        done = self.run_script('boot', serial='TEST00ABCDEF', mac='02:00:00:00:00:77', slid='ABCDE12345',
                               driver='TEST00ABCDEF 02:00:00:00:00:77')
        self.assertEqual((done.returncode, done.stdout, done.stderr), (0, '', ''))
        self.assertEqual(self.request(), 'both TEST00ABCDEF 02:00:00:00:00:77')
        slid = self.lab/'tmp/uf-luci/slid'
        self.assertEqual((slid.read_text(), stat.S_IMODE(slid.stat().st_mode)), ('ABCDE12345', 0o600))
        self.assertEqual((self.lab/'tmp/uf-saved').read_text(), 'settings=v1 state=saved\n')

    def test_failed_status_never_publishes_a_partial_line(self):
        state = self.lab/'tmp/uf-saved'
        self.assertEqual(self.run_script('boot').returncode, 0)
        for output in ('', 'settings=v1 state=saved', 'settings=v1 state=saved\n'):
            (self.lab/'broken').write_text(output)
            self.assertEqual(self.run_script('erase').returncode, 0)
            self.assertEqual(state.read_text().split()[:2], ['settings=v1', 'state=unavailable'])
            self.assertTrue(state.read_text().endswith('\n'))
            self.assertEqual(list(state.parent.glob('uf-saved.*')), [])
        (self.lab/'broken').unlink()
        self.assertEqual(self.run_script('boot').returncode, 0)
        self.assertEqual(state.read_text(), 'settings=v1 state=saved\n')

    def test_partial_and_refused_identity(self):
        self.assertEqual(self.run_script('boot', driver='- 02:00:00:00:00:01').stdout, '')
        self.assertIsNone(self.request())
        self.assertFalse((self.lab/'tmp/uf-luci/slid').exists())
        self.assertEqual(self.run_script('boot', mac='02:00:00:00:00:77', driver='- 02:00:00:00:00:77').stdout, '')
        self.assertEqual(self.request(), 'mac 02:00:00:00:00:77')
        done = self.run_script('boot', serial='TEST00ABCDEF', driver='- 02:00:00:00:00:77')
        self.assertIn('did not take', done.stdout)
        # Eight attempts take seven waits.
        self.assertEqual((self.lab/'waits').read_text(), '\n' * 7)
        self.assertNotIn('TEST00', done.stdout + done.stderr)

    def test_vlan_list(self):
        """The worker gets numbers and priorities, never the names."""
        path = self.lab/'tmp/uf-luci/vlans'
        self.assertEqual(self.run_script('boot').stdout, '')
        self.assertFalse(path.exists())
        for kept, text in (('auto', 'auto\n\n'), ('manual,100:4:5456,1200:0:', 'manual 100 1200\n100:4 1200:0\n')):
            for command in 'boot', 'vlans':
                done = self.run_script(command, vlans=kept)
                self.assertEqual((done.returncode, done.stdout, done.stderr), (0, '', ''))
                self.assertEqual((path.read_text(), stat.S_IMODE(path.stat().st_mode)), (text, 0o600))
                path.unlink()

    def test_login(self):
        self.assertEqual(self.run_script('login').returncode, 1)
        self.assertFalse((self.lab/'tmp/uf-pppoe/login').exists())
        self.assertEqual(self.run_script('login', user='u@x', secret='a"b\\c').returncode, 0)
        login = self.lab/'tmp/uf-pppoe/login'
        self.assertEqual((login.read_text(), stat.S_IMODE(login.stat().st_mode)), ('u@x\na"b\\c\n', 0o600))
        self.assertEqual(stat.S_IMODE(login.parent.stat().st_mode), 0o700)

    def test_no_write_while_waiting_for_calibration(self):
        marker = self.lab/'uf_receive'
        marker.write_text('receive=not-run\n')
        for action in ('set', 'erase'):
            self.assertEqual(self.run_script(action).returncode, 1)
        self.assertFalse((self.lab/'calls').exists())
        marker.write_text('receive=running\n')
        self.assertEqual(self.run_script('set', given='serial=\n').returncode, 0)

    def test_set_passes_the_result(self):
        self.assertEqual(self.run_script('set', given='serial=\n').returncode, 0)
        self.assertEqual((self.lab/'given').read_text(), 'serial=\n')
        (self.lab/'refuse').touch()
        self.assertEqual(self.run_script('set', given='serial=\n').returncode, 1)
        self.assertEqual(self.run_script('erase').returncode, 1)
        self.assertEqual(self.run_script('other').returncode, 2)


REPORT = '''receive=running signal={} error=0 failed_at=none stop_error=0 profile_error=0
power: rx_dbm={} best_dbm=-27.40 rx_nw=0 kelvin=318
laser: enables=off tx_dis=1 tx_signal=0'''


class Fiber(unittest.TestCase):
    """The fiber script with a fake report, clock and access point."""
    def setUp(self):
        folder = tempfile.TemporaryDirectory()
        self.addCleanup(folder.cleanup)
        self.lab = Path(folder.name)

    def run_script(self, reports, wifi_failures=0, refuse=0):
        """Each read returns the next report. One pass of the loop lasts 10 s."""
        lab = self.lab
        for n, text in enumerate(reports):
            (lab/f'report.{n}').write_text(text)
        (lab/'passphrase').write_text('a_test_passphrase\n')
        text = (HERE/'field/uf-field').read_text()
        for old, new in (('/tmp/', f'{lab}/'), ('/sys/kernel/debug/uf_receive', f'{lab}/node'),
                         ('/www/', f'{lab}/'), ('/etc/uf-field/', f'{lab}/'), ('/etc/init.d/uf-luci', 'restart_page')):
            self.assertIn(old, text)
            text = text.replace(old, new)
        fakes = f'''
: > {lab}/node; : > {lab}/orders
read_report() {{ cat {lab}/report.$(cat {lab}/reads) 2>/dev/null; }}
order() {{ echo "$1" >> {lab}/orders; [ "$(wc -l < {lab}/orders)" -gt {refuse} ]; }}
uptime_s() {{ cat {lab}/clock; }}
sleep() {{
    n=$(($(cat {lab}/reads) + 1)); echo $n > {lab}/reads
    echo $(($(cat {lab}/clock) + 10)) > {lab}/clock
    [ $n -lt {len(reports)} ] || exit 0
}}
netstat() {{ :; }}
restart_page() {{ echo "$1" > {lab}/restarted; }}
uf-ap() {{ IFS= read -r word; echo "$* $word" >> {lab}/ap; [ "$(wc -l < {lab}/ap)" -gt {wifi_failures} ]; }}
echo 0 > {lab}/reads; echo 0 > {lab}/clock
'''
        text = text.replace('    { start_wifi; check_page; } &\n',
                            f'    ( sleep() {{ echo "$1" >> {lab}/delays; }}; start_wifi; check_page )\n')
        body = text.replace('[ "${1:-}" = library ] || main\n', fakes + 'main\n')
        self.assertNotEqual(body, text)
        (lab/'script').write_text(body)
        sp.run(['bash', lab/'script'], check=True, timeout=60)
        return (lab/'orders').read_text().split(), (lab/'fiber.html').read_text()

    def test_start_page_and_wifi(self):
        orders, page = self.run_script(['', 'receive=not-run', REPORT.format('no-light', 'none'),
                                        REPORT.format('receiving', '-27.45'), REPORT.format('receiving', '-27.46')])
        self.assertEqual(orders, ['receive-laser-blocked'])
        for text in ('RECEIVING GPON FRAMES, -27.46 dBm', 'laser: enables=off tx_dis=1 tx_signal=0', 'Wi-Fi: on'):
            self.assertIn(text, page)
        self.assertNotIn('a_test_passphrase', page)
        self.assertEqual((self.lab/'ap').read_text(), 'on --default a_test_passphrase\n')
        self.assertEqual((self.lab/'restarted').read_text(), 'restart\n')

    def test_second_attempts(self):
        dark, search = REPORT.format('no-light', 'none'), REPORT.format('no-frames-ignoring-los', 'none')
        orders, _ = self.run_script([dark] * 9 + [search] * 4 + [dark] * 3)
        self.assertEqual(orders[0], 'ignore-los')
        self.assertIn('use-los', orders)
        orders, _ = self.run_script([REPORT.format('light-no-frames', '-27.50')] * 14)
        self.assertEqual(orders, ['relock'])

    def test_refused_relock_is_retried(self):
        orders, _ = self.run_script([REPORT.format('light-no-frames', '-27.50')] * 20, refuse=1)
        self.assertEqual(orders, ['relock', 'relock'])

    def test_missing_wifi(self):
        _, page = self.run_script([REPORT.format('no-light', 'none')] * 3, wifi_failures=3)
        self.assertIn('use a LAN cable', page)
        self.assertEqual((self.lab/'delays').read_text().splitlines(), ['10', '10', '5'])


class StartUp(unittest.TestCase):
    """The waits taken out of the start-up scripts."""
    def setUp(self):
        self.files = {
            router.FAILSAFE: ('file', b'boot_hook_add preinit_main failsafe_wait\n', 0o644),
            router.RC: ('file', b'#!/bin/sh\n. $IPKG_INSTROOT/lib/functions.sh\necho loaded "$2"\n', 0o755)}

    def test_fast_path_watcher_only_sleeps_between_retries(self):
        script = (GPON/'uf-router').read_text() + '''
wan_idx=7
uf-lease() { :; }
router_slow() { echo slow >> calls; return 1; }
nft() { echo uf_ipoe; }
sleep() { echo wait >> calls; }
router_watch
wait "$router_guard"
'''
        with tempfile.TemporaryDirectory() as directory:
            sp.run(['bash', '-c', script], cwd=directory, check=True, timeout=5)
            self.assertEqual((Path(directory)/'calls').read_text().split(), ['slow', 'wait'] * 5 + ['slow'])

    def test_is_pppd_checks_the_session(self):
        body = (HERE/'wan/uf-wan').read_text()
        helper = body[body.index('is_pppd()'):body.index('# Safe to repeat')].replace('/proc/', './')
        with tempfile.TemporaryDirectory() as directory:
            proc = Path(directory)/'143'
            proc.mkdir()
            (proc/'comm').write_text('pppd\n')
            for option, name, expected in [('ipparam', 'session', 0), ('ipparam', 'session2', 1),
                                           ('ipparam', 'other', 1), ('file', 'session', 1)]:
                (proc/'cmdline').write_bytes(f'pppd\0{option}\0/tmp/uf-wan/{name}\0file\0/tmp/example\0'.encode())
                result = sp.run(['bash', '--posix', '-c', helper + '\nsession=/tmp/uf-wan/session\nis_pppd 143'], cwd=directory)
                self.assertEqual(result.returncode, expected)

    def test_stop_between_fork_and_exec(self):
        """A child has a PID before it can publish its PPP arguments."""
        body = (HERE/'wan/uf-wan').read_text()
        helpers = body[body.index('is_pppd()'):body.index('finish()')].replace('/proc/', './')
        # Only the supervisor knows the child. Even the PID file is absent.
        script = r'''
set -eu
client=143 lock=lock session=lock/session net=net port=lan4 dev=lan4
ppp_dev=ppp-wan resolver=dns router_none= original=old
mkdir 143 lock net
echo sh > 143/comm
nft() { return 0; }
router_announce() { return 0; }
kill() {
    echo "signal $*"
    if [ "$*" = 143 ]; then mv 143 retired; fi
}
sleep() {
    [ -d 143 ] || return 0
    echo exec
    printf '%s\0' pppd ipparam "$session" > 143/cmdline
    echo pppd > 143/comm
}
''' + helpers + '\nclear_all\n'
        with tempfile.TemporaryDirectory() as directory:
            result = sp.run(['bash', '--posix', '-c', script], cwd=directory, check=True, text=True,
                            stdout=sp.PIPE, timeout=5)
            self.assertEqual(result.stdout.splitlines(), ['signal -0 143', 'exec', 'signal 143'])

    def test_stale_wan_session_has_one_cleaner(self):
        """A second start must wait while the first is removing the old session."""
        body = (HERE/'wan/uf-wan').read_text()
        acquire = body[body.index('# A new start from the panel'):body.index('# No IPv4, ARP answer')]
        script = r'''
set -eu
lock=wan
sleep() { exit 7; }
fail() { exit 1; }
clear_all() {
    echo "$$" >> cleaners
    echo clearing >&2
    read -r answer || exit 4
    rm "$lock/pid" && rmdir "$lock"
}
''' + acquire + '\nacquire\n'
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            (root/'wan').mkdir()
            (root/'wan/pid').write_text('0\n')
            args = ['sh', '-c', script]
            with sp.Popen(args, cwd=root, stdin=sp.PIPE, stdout=sp.DEVNULL, stderr=sp.PIPE, text=True) as first:
                try:
                    self.assertTrue(select.select([first.stderr], [], [], 5)[0])
                    self.assertEqual(first.stderr.readline(), 'clearing\n')
                    other = sp.run(args, cwd=root, stdin=sp.DEVNULL, capture_output=True, timeout=5)
                    self.assertEqual(other.returncode, 7, other)
                    self.assertEqual((root/'cleaners').read_text(), f'{first.pid}\n')
                finally:
                    first.communicate('continue\n', timeout=5)
                self.assertEqual(first.returncode, 0)
                self.assertEqual((root/'wan/pid').read_text(), f'{first.pid}\n')

    def test_root_filesystem(self):
        router.quicken(self.files)
        self.assertEqual(self.files.keys(), {router.RC})
        self.assertEqual(self.files[router.RC][2], 0o755)
        for path, body in ((router.RC, b'#!/bin/sh\n'), (router.RC, self.files[router.RC][1] * 2)):
            with self.assertRaises(ValueError):
                router.quicken({**self.files, router.FAILSAFE: (), path: ('file', body, 0o755)})

    def test_only_the_question_from_procd_is_skipped(self):
        """A person or a script that asks still gets the answer."""
        router.quicken(self.files)
        body = self.files[router.RC][1].decode()
        with tempfile.TemporaryDirectory() as folder:
            (Path(folder)/'lib').mkdir()
            (Path(folder)/'lib/functions.sh').write_text('')
            for parent, action, output in (('1', 'running', ''), ('1', 'boot', 'loaded boot\n'),
                                           ('77', 'running', 'loaded running\n'), ('77', 'start', 'loaded start\n')):
                script = Path(folder)/'rc.common'
                script.write_text(body.replace('$PPID', parent))
                done = sp.run(['bash', script, 'x', action], env={'IPKG_INSTROOT': folder}, capture_output=True, text=True)
                self.assertEqual((done.returncode, done.stdout, done.stderr), (0, output, ''))

    def test_wait_for_the_regulatory_domain(self):
        """Continue as soon as BR applies, and give a slow one the old second."""
        for text in (wan.access_point().decode(), (HERE/'fiber/uf-start').read_text()):
            part = '    iw reg set BR\n' + text.split('    iw reg set BR\n')[1].split('    done\n')[0] + '    done\n'
            for ready, asked, slept in ((1, 1, 0), (2, 2, 1), (99, 2, 1)):
                fakes = f'''set -eu
echo 0 > asked
slept=0
iw() {{
    [ "$*" != "reg set BR" ] || return 0
    [ "$*" = "reg get" ] || exit 1
    read -r n < asked
    echo $((n+1)) > asked
    if [ $((n+1)) -ge {ready} ]; then echo "country BR: DFS-FCC"; else echo "country 00: DFS-UNSET"; fi
}}
sleep() {{ slept=$((slept + $1)); }}
'''
                with tempfile.TemporaryDirectory() as folder:
                    done = sp.run(['sh', '-c', fakes + part + 'echo "$(cat asked) $slept"'],
                                  cwd=folder, capture_output=True, text=True, check=True)
                self.assertEqual((done.stdout, done.stderr), (f'{asked} {slept}\n', ''))

    def test_archive_fits_the_kernel_decoder(self):
        """One block with CRC32 and an 8 MiB window, which the checker finds."""
        filters = re.findall(r'filter=(\S*)$', (HERE/'build.sh').read_text(), re.M)
        self.assertEqual(filters, ['preset=9e,dict=8MiB,lp=2,lc=2'])
        cpio = b'070701' + bytes(range(256)) * 4096
        for value in filters:
            packed = sp.run(['xz', '--check=crc32', '--lzma2='+value, '-c'], input=cpio, capture_output=True, check=True).stdout
            self.assertEqual(get_initramfs(b'kernel' + packed + b'more'), cpio)
            lzma.LZMADecompressor(memlimit=9*1024**2).decompress(packed)


@unittest.skipUnless((wan.ROOT/wan.FILENAME).exists(), 'Build the image first')
@requires_dtb
class Image(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.files = wan.verified_files()
        cls.blob = (wan.ROOT/wan.FILENAME).read_bytes()
        cls.tree = (wan.ROOT/wan.image.TREE).read_bytes()

    def test_file_is_private(self):
        self.assertEqual(stat.S_IMODE((wan.ROOT/wan.FILENAME).stat().st_mode), 0o600)

    def test_changed_files_are_refused(self):
        def refuse(path, change):
            files = dict(self.files)
            change(files)
            with self.assertRaises((ValueError, KeyError), msg=path):
                wan.check_files(files)
        for path in ('usr/libexec/uf-saved', 'usr/libexec/uf-field', 'usr/libexec/uf-wan', 'usr/bin/uf-settings',
                     'usr/bin/uf-ap', wan.LUCI+'ufsaved.uc', wan.LUCI+'controller/ufgpon.uc', wan.KEY, wan.LOGIN,
                     'usr/sbin/pppd', 'etc/config/network', router.RC, *wan.LINKS):
            mode, body, extra = self.files[path]
            refuse(path, lambda f: f.update({path: (mode, body + b'x', extra)}))
            refuse(path, lambda f: f.pop(path))
        refuse('failsafe', lambda f: f.update({router.FAILSAFE: (stat.S_IFREG | 0o644, b'', None)}))
        refuse('ipoe', lambda f: f.update({'usr/bin/uf-ipoe': self.files['usr/bin/uf-ap']}))
        refuse('writer', lambda f: f.update({'usr/sbin/flashcp': self.files['usr/bin/uf-ap']}))

    def test_changed_tree_is_refused(self):
        wan.check_tree(self.tree)
        for before, after in ((struct.pack('>II', 0x1a10000, 0x20000), struct.pack('>II', 0x1a10000, 0x30000)),
                              (struct.pack('>II', 0x1a10000, 0x20000), struct.pack('>II', 0x1fa0000, 0x20000)),
                              (b'uf-bank1\0', b'uf-bank2\0')):
            self.assertEqual(self.tree.count(before), 1)
            with self.assertRaises(ValueError):
                wan.check_tree(self.tree.replace(before, after))
        with self.assertRaises(ValueError):
            wan.check_tree(wan.image.BOARD.read_bytes())

    def test_kernel_has_no_other_flash_writer(self):
        kernel, _ = self.enter_check()
        for name in (b'mtdblock', b'mtdparts=', b'uf_wake\0'):
            self.assertFalse(name in kernel, name)

    def enter_check(self):
        with wan.identity():
            return wan.router.check_router(self.blob, self.tree)

    def test_header_matches_what_the_store_expects(self):
        head = self.blob[:64]
        self.assertEqual(zlib.crc32(head[:4] + bytes(4) + head[8:]), int.from_bytes(head[4:8], 'big'))
        self.assertEqual(head[32:].rstrip(b'\0'), wan.NAME)


if __name__ == '__main__':
    unittest.main()
