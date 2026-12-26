"""Checks on the PC for the fiber image of bank 1: start-up scripts, store and packaged files."""
import calendar
import fcntl
from pathlib import Path
import json
import re
import shutil
import struct
import stat
import subprocess as sp
import tempfile
import unittest
import unittest.mock
import sys

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from common import GPON, INCLUDES, OPENWRT, TESTS, requires_dtb, run_c

import fiber_bank
import panel
import translation
import wan

HERE = OPENWRT


class Store(unittest.TestCase):
    FLAGS = ('-std=gnu11', '-D_GNU_SOURCE', '-DUF_LONE_VLAN', '-DUF_FILES', f'-DUF_IMAGE_NAME="{fiber_bank.NAME.decode()}"')

    def test_store_after_damage(self):
        run_c('image/test_settings_damage.c', *self.FLAGS)

    def test_settings_tool(self):
        run_c('image/test_settings_tool.c', *self.FLAGS)

    def test_image_tool(self):
        run_c('image/test_image_tool.c', *self.FLAGS)

    def test_store_with_a_lone_vlan(self):
        """The whole store test again, under this image's own rules."""
        with tempfile.TemporaryDirectory() as folder:
            sp.run(['cc', *INCLUDES, '-Wall', '-Wextra', '-Werror', '-O2', *self.FLAGS, '-fsanitize=undefined',
                    '-fsanitize-undefined-trap-on-error', TESTS/'image/test_settings.c', '-o', folder+'/test'], check=True)
            sp.run([folder+'/test'], check=True)


class Scripts(unittest.TestCase):
    def setUp(self):
        folder = tempfile.TemporaryDirectory()
        self.addCleanup(folder.cleanup)
        self.lab = Path(folder.name)

    def run_script(self, name, fakes, *args, timeout=20):
        text = (HERE/'fiber'/name).read_text()
        for old, new in (('/tmp/', f'{self.lab}/'), ('/sys/class/net/pon0/', f'{self.lab}/'), ('/etc/uf-field/', f'{self.lab}/'),
                         ('/etc/config/', f'{self.lab}/'), ('/usr/share/uf-wifi/', f'{self.lab}/original-'),
                         ('/etc/init.d/uf-luci', 'restart_page'), ('. /usr/libexec/uf-note', ':'), ('/usr/libexec/uf-guard', ':'), ('/usr/libexec/uf-saved', 'uf_saved'),
                         ('PATH=/usr/sbin:/usr/bin:/sbin:/bin', 'PATH=/usr/bin:/bin')):
            text = text.replace(old, new)
        (self.lab/'script').write_text(fakes + text)
        return sp.run(['bash', self.lab/'script', *args], capture_output=True, text=True, timeout=timeout)

    def test_incomplete_overlay_uses_ram(self):
        script = (HERE/'fiber/uf-root').read_text().split('case "$#:', 1)[0]
        (self.lab/'etc').mkdir()
        state = self.lab/'etc/uf-files'
        for fail, expected, mounts in [('none', '/joined', 2), ('/joined/overlay', str(self.lab), 1),
                                       ('/joined/rom', str(self.lab), 2)]:
            with self.subTest(fail=fail):
                state.write_text('flash\n')
                result = sp.run(['sh', '-c', script + '''
low=$1 state=flash fail=$2
mount() { echo "move $4" >&2; [ "$4" != "$fail" ]; }
umount() { echo "release $1" >&2; }
choose_root
''', 'check', str(self.lab), fail], capture_output=True, text=True, check=True)
                self.assertEqual(result.stdout.strip(), expected)
                self.assertEqual(result.stderr.count('move '), mounts)
                self.assertEqual(state.read_text(), 'flash\n' if fail == 'none' else 'other\n')
                self.assertEqual('release /joined/overlay' in result.stderr, fail == '/joined/rom')

    def test_cleanup_retries_before_removing_lists(self):
        script = (HERE/'fiber/uf-root').read_text().split('case "$#:', 1)[0]
        upper = self.lab/'upper'
        packages = upper/'lib/apk/packages'
        packages.mkdir(parents=True)
        (upper/'tool').touch()
        entries = packages/'tool.list'
        entries.write_text('/tool\n')
        run = script + """
flash=$1 low=$1/low
rm() { if [ "$3" = tool ]; then return 1; fi; command rm "$@"; }
update
"""
        refused = sp.run(['bash', '-c', run, 'check', self.lab], capture_output=True, timeout=5)
        self.assertNotEqual(refused.returncode, 0)
        self.assertTrue(entries.exists())
        sp.run(['sh', '-c', script + '\nflash=$1 low=$1/low\nupdate', 'check', self.lab], check=True, timeout=5)
        self.assertFalse(entries.exists())
        self.assertFalse((upper/'tool').exists())

    def test_torn_last_rule_discards_the_list(self):
        source = (HERE/'fiber/uf-lists').read_text()
        for end, expected in (('\n', '1.1.1.1'), ('', '')):
            (self.lab/'lan').write_text('10\ndns 1.1.1.1\nquiet 02000000000a'+end)
            result = sp.run(['sh', '-uc', source + '\nrouter_opts=$1\nrouter_read\necho "$router_dns"', 'check', self.lab],
                            check=True, text=True, capture_output=True)
            self.assertEqual(result.stdout.strip(), expected)

    def test_reload_reports_save_errors(self):
        for name in ('init-keep', 'init-cron', 'init-packages'):
            source = (HERE/'panel'/name).read_text().replace('/usr/libexec/uf-keep', 'save').replace('/usr/libexec/uf-packages', 'save')
            for status in (0, 3):
                result = sp.run(['sh', '-c', source + """
save() { echo refused; return "$result"; }
logger() { cat; }
start() { echo restarted; }
result=$1
reload_service
""", 'check', str(status)], capture_output=True, text=True)
                self.assertEqual(result.returncode, status, name)
                self.assertEqual('restarted' in result.stdout, name == 'init-cron', 'Tasks count at once, saved or not')
                self.assertIn('refused', result.stdout)

    def test_certificate_must_be_complete(self):
        script = (HERE/'luci/https').read_text().replace('dir=/tmp/uf-luci', 'dir=$1').replace('exec /usr/sbin/uhttpd', 'echo served')
        stub = """
date() { echo 2000000000; }
px5g() {
    echo generated
    echo key > "$dir/key"
    echo certificate > "$dir/cert"
    [ "$fail" = 0 ]
}
fail=$2
"""
        for failure, expected in ((1, True), (0, True), (0, False)):
            result = sp.run(['sh', '-c', stub + script, 'check', self.lab, str(failure)], capture_output=True, text=True)
            self.assertEqual(('generated' in result.stdout, 'served' in result.stdout), (expected, not failure))
            self.assertEqual(result.returncode, failure)

    def test_update_after_failed_status_rename(self):
        # Keep every command in the lab, including the restart after a successful write.
        source = (HERE/'fiber/uf-update').read_text().replace('/tmp/uf-update', str(self.lab))
        source = source.replace('exec /usr/libexec/uf-restart now', 'echo restart; exit 0')
        stub = """
logger() { :; }
uf-image() { return 0; }
mv() { if grep -q '^done$' "$1"; then return 1; fi; command mv "$@"; }
"""
        result = sp.run(['bash', '-c', stub + source, 'check', 'write', '00000000'], capture_output=True, text=True, check=True)
        self.assertEqual(result.stdout, 'restart\n')
        self.assertFalse((self.lab/'state').exists())

    def test_failed_delay_does_not_mark_boot(self):
        script = (HERE/'fiber/init-root').read_text()
        command = re.search("procd_set_param command /bin/sh -c '([^']+)'", script)[1]
        command = command.replace('/usr/libexec/uf-root good', 'echo good')
        for status, expected in ((0, 'good\n'), (1, '')):
            result = sp.run(['sh', '-c', f'sleep() {{ return {status}; }}\n' + command],
                            capture_output=True, text=True, timeout=5)
            self.assertEqual((result.returncode, result.stdout), (status, expected))

    def test_incomplete_note(self):
        path = self.lab/wan.luci.NOTE
        path.write_text('test\nincomplete\n')
        path.chmod(0o600)
        with self.assertRaisesRegex(ValueError, 'Check private LuCI access file'):
            wan.luci.auth(self.lab)

    def test_failed_compile_rename_removes_temporary_file(self):
        source = (HERE/'panel/uf-compile').read_text()
        compile_one = re.search(r'^compile\(\) \{.*?^}', source, re.M | re.S)[0]
        path = self.lab/'test'
        path.write_text('source')
        sp.run(['sh', '-c', compile_one + """
ucode() { echo compiled > "$3"; }
mv() { return 1; }
compile "$1" 644
""", 'check', path], check=True)
        self.assertEqual(path.read_text(), 'source')
        self.assertFalse((self.lab/'test.new').exists())

    def test_failed_log_append_does_not_trigger_collection(self):
        source = (HERE/'fiber/uf-note').read_text().replace('/tmp/uf-events', str(self.lab))
        (self.lab/'new').mkdir()
        result = sp.run(['sh', '-c', source + """
tidy() { echo collected; }
notes=15
note line up
echo "$notes"
"""], text=True, capture_output=True, check=True)
        self.assertEqual(result.stdout, '15\n')

    def test_lan_snapshot(self):
        """Only a complete, successful read may replace the active leases and rules."""
        folder = self.lab/'uf-router'
        calls = self.lab/'calls'
        def refresh(text, status=0):
            calls.write_text('')
            (self.lab/'snapshot').write_text(text)
            return self.run_script('uf-lan', f'''
uf-settings() {{
    echo "$*" >> {calls}
    [ "$*" = "get lan" ] || return 1
    cat {self.lab}/snapshot
    return {status}
}}
''').returncode

        def active():
            return [(folder/name).read_text() for name in ('hosts', 'lan')]

        self.assertEqual(refresh('02000000000a:50::0:\nt:80:80:50:8080:\n1.1.1.1\n'), 0)
        self.assertEqual(calls.read_text(), 'get lan\nget guard\n')
        before = active()
        self.assertEqual(before[0], '02:00:00:00:00:0a,192.168.58.50\n')
        self.assertEqual(before[1].splitlines()[1:], ['tcp 80 80 50 8080', 'dns 1.1.1.1 '])
        for bad, status in [('', 1), ('\n\n\n', 1), ('\n\n', 0), ('\n\n1.1', 0), ('\n\n\n\n', 0)]:
            self.assertEqual(refresh(bad, status), 1)
            self.assertEqual(active(), before)
        hosts = (folder/'hosts').stat().st_ino
        self.assertEqual(refresh('02000000000a:50::0:\nt:81:81:50:8080:\n1.1.1.1\n'), 0)
        self.assertEqual((folder/'hosts').stat().st_ino, hosts)
        self.assertIn('tcp 81 81 50 8080', active()[1])
        self.assertEqual(refresh('\n\n\n'), 0)
        self.assertEqual(active()[0], '')
        self.assertEqual(len(active()[1].splitlines()), 1)

    def test_moment_of_a_save(self):
        """The time goes with the settings once the clock is right, and a text cut on its way stays without its last line."""
        text = fiber_bank.overlay()['usr/libexec/uf-saved'][1].decode()
        for old, new in (('/tmp/', f'{self.lab}/'), ('PATH=/usr/sbin:/usr/bin:/sbin:/bin', f'PATH={self.lab}/bin:/usr/bin:/bin')):
            text = text.replace(old, new)
        (self.lab/'script').write_text(text)
        (self.lab/'bin').mkdir()
        for name, body in {'uf-settings': f'echo "$*" >> {self.lab}/calls; [ "$1" = status ] || cat > {self.lab}/given; [ ! -e {self.lab}/refuse ]',
                           'date': '[ "$*" = +%s ] && echo 1797620000'}.items():
            (self.lab/'bin'/name).write_text('#!/bin/sh\n'+body+'\n')
            (self.lab/'bin'/name).chmod(0o755)
        def run(action, text):
            done = sp.run(['sh', self.lab/'script', action], input=text, capture_output=True, text=True, timeout=20)
            self.assertEqual(done.stdout + done.stderr, '')
            return done.returncode, (self.lab/'given').read_text()
        self.assertEqual(run('set', 'user=u\nsecret=s'), (0, 'saved=\nuser=u\nsecret=s'))
        self.assertEqual(run('undo', '7\n'), (0, '7 \n'))
        (self.lab/'uf-clock').touch()
        self.assertEqual(run('set', 'dns=\n'), (0, 'saved=1797620000\ndns=\n'))
        self.assertEqual(run('undo', '7\n'), (0, '7 1797620000\n'))
        self.assertEqual(run('erase', ''), (0, ''))
        (self.lab/'refuse').touch()
        self.assertEqual(run('set', 'dns=\n')[0], 1)
        self.assertEqual(run('undo', '7\n')[0], 1)
        self.assertEqual((self.lab/'calls').read_text().split(), [word for action in ('set', 'undo')*2 + ('erase', 'set', 'undo')
                                                                  for word in (action, 'status')])

    def test_same_addresses_at_every_power_on(self):
        data, calls, pon = self.lab/'eeprom', self.lab/'calls', self.lab/'pon0'
        pon.mkdir()
        status = 'rtl9607c-onu-v1 serial=unset mac={} mode=0x1f rst_done=0 soft_rst=0 driver_tx=disabled registration=unsupported\n'
        def addresses(mac='random', busy=0):
            """The LAN's address and the WAN's. The driver refuses "busy" times."""
            calls.write_text('')
            (pon/'onu_status').write_text(status.format(mac) if mac else '')
            (pon/'onu_identity').unlink(missing_ok=True)
            (pon/'onu_identity').touch()
            (pon/'onu_identity').chmod(0o400 if busy else 0o600)
            (self.lab/'busy').write_text('x'*busy)
            text = (HERE/'fiber/init-mac').read_text().replace('/sys/kernel/debug/ieee80211/phy0/mt76/', f'{self.lab}/')
            text = text.replace('/sys/class/net/pon0', str(pon)).replace('/usr/libexec/uf-extra network', 'true')
            fakes = f"""ip() {{ echo "$*" >> {calls}; }}
sleep() {{ left=$(cat {self.lab}/busy); printf %s "${{left%x}}" > {self.lab}/busy; [ -n "${{left%x}}" ] || chmod 600 {pon}/onu_identity; }}
"""
            done = sp.run(['sh', '-c', f'{fakes}{text}\nstart'], capture_output=True, text=True)
            self.assertEqual((done.returncode, done.stdout, done.stderr), (0, '', ''))
            lines = [line.split() for line in calls.read_text().splitlines()]
            self.assertTrue(all(line[:3] == ['link', 'set', 'dev'] and line[4] == 'address' for line in lines))
            self.assertIn([line[3] for line in lines], ([], ['eth0', 'lan1', 'lan2', 'lan3', 'lan4']))
            return *{line[5] for line in lines}, (pon/'onu_identity').read_text()
        self.assertEqual(addresses(), ('',))		# No radio: the drivers' own addresses stay
        data.write_bytes(bytes(1023))
        self.assertEqual(addresses(), ('',))
        data.write_bytes(bytes(1024))
        lan, wan = addresses()
        self.assertRegex(lan, r'^02(:[0-9a-f]{2}){5}$')
        self.assertEqual(wan, 'mac 06'+lan[2:])
        self.assertEqual(addresses(), (lan, wan))
        self.assertEqual(addresses(busy=2), (lan, wan))
        self.assertEqual(addresses(busy=3), (lan, ''))
        self.assertEqual((self.lab/'busy').read_text(), 'x')
        # One that came from flash is not replaced, and an unreadable driver ends the wait.
        self.assertEqual(addresses(mac='configured'), (lan, ''))
        self.assertEqual(addresses(mac=''), (lan, ''))
        shutil.rmtree(pon)
        pon.mkdir()
        data.write_bytes(bytes(1023) + b'x')
        self.assertNotIn(lan, addresses())

    def test_saved_logging_settings_apply(self):
        """The log starts before the owner's file is back. It restarts only if that file asks for something else."""
        text = (HERE/'panel/init-keep').read_text().replace('/usr/libexec/uf-keep', 'keep').replace('> /dev/console ', '')
        for path in ('system', 'log'):
            text = text.replace(f'/etc/init.d/{path} ', f'{path} ')
        size, server = "system.@system[0].log_size='1024'", "system.@system[0].log_ip='192.168.58.50'"
        for before, after, expected in (([size], [size], ['system reload']), ([size], [size, "system.@system[0].hostname='x'"], ['system reload']),
                                        ([size], [size, server], ['system reload', 'log reload']), ([size], [], ['system reload', 'log reload'])):
            (self.lab/'file').write_text('\n'.join(before)+'\n')
            (self.lab/'owner').write_text('\n'.join(after)+'\n')
            fakes = f'uci() {{ cat {self.lab}/file; }}; keep() {{ cp {self.lab}/owner {self.lab}/file; }}\n' + \
                'system() { echo "system $1"; }; log() { echo "log $1"; }\n'
            done = sp.run(['bash', '--posix', '-c', fakes+text+'\nstart_service'], capture_output=True, text=True)
            self.assertEqual((done.stdout.splitlines(), done.stderr), (expected, ''), after)

    def test_clock_is_known_only_after_an_answer(self):
        """The daily hours of the devices wait for this mark."""
        mark = self.lab/'clock'
        script = (HERE/'fiber/uf-clock').read_text().replace('/tmp/uf-clock', str(mark))
        for event, stratum, known in (('', None, False), ('unsync', '16', False), ('stratum', '16', False), ('periodic', '16', False),
                                      ('stratum', '2', True), ('periodic', '15', True), ('step', '3', True)):
            env = {'PATH': '/usr/bin:/bin'} | ({'stratum': stratum} if stratum else {})
            done = sp.run(['sh', '-c', script, 'uf-clock', event], env=env, capture_output=True)
            self.assertEqual((done.returncode, done.stderr, mark.exists()), (0, b'', known), event)
            mark.unlink(missing_ok=True)

    def test_wifi_at_power_on(self):
        (self.lab/'passphrase').write_text('a_test_passphrase\n')
        for failures, answer in ((0, 'Wi-Fi: on\n'), (2, 'Wi-Fi: on\n'), (3, 'Wi-Fi: failed to start, use a LAN cable\n')):
            (self.lab/'ap').write_text('')
            (self.lab/'delays').write_text('')
            done = self.run_script('uf-start', f'''
sleep() {{ echo "$1" >> {self.lab}/delays; }}; netstat() {{ :; }}; restart_page() {{ echo "$1" > {self.lab}/restarted; }}
uf-keep() {{ [ "$1" = mark ]; }}
uf-ap() {{ [ "$1" != check ] || return 0; IFS= read -r word; echo "$* $word" >> {self.lab}/ap; [ "$(wc -l < {self.lab}/ap)" -gt {failures} ]; }}
''')
            self.assertEqual((done.returncode, done.stdout, done.stderr), (0, '', ''))
            self.assertEqual((self.lab/'uf-start').read_text(), answer)
            self.assertEqual((self.lab/'ap').read_text(), 'on --default a_test_passphrase\n' * min(failures + 1, 3))
            self.assertEqual((self.lab/'delays').read_text().splitlines(), ['10'] * min(failures, 2) + ['5'])
            self.assertEqual((self.lab/'restarted').read_text(), 'restart\n')

    def test_wifi_with_the_owners_settings(self):
        """The saved file is used, 'off' is respected, and a file that does not work gives way to the original."""
        (self.lab/'passphrase').write_text('a_test_passphrase\n')
        (self.lab/'original-wireless').write_text('original\n')
        off = "wireless.radio0.disabled='1'"
        network_off = "wireless.home=wifi-iface\nwireless.home.disabled='1'"
        on = "wireless.home=wifi-iface"
        own = 'Wi-Fi: on, with your settings\n'
        for settings, radio, network, answer, calls in (
                (on, 0, 'hostapd.phy0-ap0', own, ['check', 'up']),
                (off, 0, '', 'Wi-Fi: turned off on the page\n', []),
                (network_off, 0, '', 'Wi-Fi: turned off on the page\n', []),
                ('', 0, '', 'Wi-Fi: turned off on the page\n', []),
                # The guest network is no reason to wait for a network, nor to go on without one.
                (network_off + "\nwireless.guest=wifi-iface", 0, '', 'Wi-Fi: turned off on the page\n', []),
                (on + "\nwireless.guest=wifi-iface\nwireless.guest.disabled='1'", 0, 'hostapd.phy0-ap0', own, ['check', 'up']),
                (on, 0, '', 'Wi-Fi: on\n', ['check', 'up', 'off', 'check', 'on --default']),
                (on, 3, 'hostapd.phy0-ap0', own, ['check'] * 4 + ['up']),
                (on, 99, '', 'Wi-Fi: failed to start, use a LAN cable\n', ['check'] * 60)):
            (self.lab/'calls').write_text('')
            (self.lab/'wireless').write_text('')
            (self.lab/'settings').write_text(settings + '\n')
            done = self.run_script('uf-start', f'''
note() {{ echo "$*" >> {self.lab}/calls; }}
sleep() {{ :; }}; netstat() {{ :; }}; restart_page() {{ :; }}; iw() {{ :; }}; wifi() {{ note "$1"; }}
ubus() {{ echo "{network}"; }}
uci() {{ case "$*" in *radio0.disabled) sed -n "s/.*radio0.disabled='\\(.*\\)'/\\1/p" {self.lab}/settings ;; *) cat {self.lab}/settings ;; esac; }}
uf-keep() {{ case "$1" in wireless) echo saved > {self.lab}/wireless ;; mark) cp {self.lab}/wireless {self.lab}/marked ;; esac; }}
uf-ap() {{ note "$*"; [ "$1" != check ] || [ "$(grep -c check {self.lab}/calls)" -gt {radio} ]; }}
''')
            self.assertEqual((done.returncode, done.stdout, done.stderr), (0, '', ''))
            self.assertEqual((self.lab/'uf-start').read_text(), answer)
            self.assertEqual((self.lab/'calls').read_text().splitlines(), calls, settings)
            self.assertEqual((self.lab/'marked').read_text(), 'saved\n' if settings != on or network else 'original\n')

    def test_client_is_kept(self):
        """It waits for the first grant, joins one that is already there, and stops cleanly."""
        (self.lab/'onu_binding').write_text('binding=unavailable\n')
        done = self.run_script('uf-online', f'''
tidy() {{ :; }}
runs=0; sleep() {{ :; }}
uf-ipoe() {{
    echo "$*" >> {self.lab}/calls
    n=$(wc -l < {self.lab}/calls)
    [ $n != 2 ] || echo binding=v1 > {self.lab}/onu_binding
    [ $n -lt 4 ] || {{ trap 'command sleep .3; echo cleaned >> {self.lab}/calls; exit 0' TERM; kill -TERM $$; command sleep 5 & wait $!; command sleep 5; }}
}}
''', 'await', '600')
        self.assertEqual(done.returncode, 0, done)
        self.assertEqual((self.lab/'calls').read_text().splitlines(),
                         ['await 600', 'await 600', 'watch 600', 'watch 600', 'cleaned'])
        for args in ((), ('watch', '600'), ('await',)):
            self.assertEqual(self.run_script('uf-online', 'uf-ipoe() { exit 9; }\n', *args).returncode, 2)

    def service(self, login=0, **store):
        for file in self.lab.glob('store.*'):
            file.unlink()
        for name, value in store.items():
            (self.lab/f'store.{name}').write_text(value + '\n')
        fakes = f'''
uf-settings() {{ cat {self.lab}/store.$2 2>/dev/null; }}
uf_saved() {{ echo "saved $*"; return {login}; }}
procd_open_instance() {{ echo "open $*"; }}; procd_close_instance() {{ echo close; }}
procd_set_param() {{ echo "$*"; }}
'''
        text = self.run_script('init-ipoe', fakes)
        self.assertEqual((text.returncode, text.stdout), (0, ''))
        with (self.lab/'script').open('a') as f:
            f.write('start_service\n')
        return sp.run(['bash', self.lab/'script'], capture_output=True, text=True).stdout.splitlines()

    def test_service_needs_saved_data(self):
        self.assertEqual(self.service(), [])
        self.assertEqual(self.service(user='u'), [])
        lines = self.service(vlan='600', user='u')
        self.assertIn('command /usr/libexec/uf-online await 600', lines)
        self.assertIn('env UF_IPOE_ACCESS=pppoe UF_IPOE_SIX=0', lines)
        self.assertNotIn('open six', lines)
        self.assertEqual(lines[0], 'saved login')
        lines = self.service(vlan='untagged')
        self.assertIn('command /usr/libexec/uf-online await auto', lines)
        self.assertIn('env UF_IPOE_ACCESS=dhcp UF_IPOE_SIX=0', lines)
        lines = self.service(vlan='600', user='u', six='on')
        self.assertIn('env UF_IPOE_ACCESS=pppoe UF_IPOE_SIX=1', lines)
        self.assertIn('open six', lines)
        self.assertEqual(self.service(login=1, vlan='600', user='u'), ['saved login'])


class Panel(unittest.TestCase):
    def setUp(self):
        self.menu, self.permissions = (
            json.loads((HERE/'panel'/name).read_text()) for name in ('menu.json', 'acl.json'))

    def test_menu_is_complete(self):
        """Every entry has its page, its permission and its English title."""
        for path, entry in self.menu.items():
            action = entry.get('action', {})
            if action.get('type') == 'view':
                self.assertIn(action['path'], panel.VIEWS)
            for name in entry.get('depends', {}).get('acl', ()):
                self.assertIn(name, self.permissions)
            if 'title' in entry:
                self.assertRegex(entry['title'], r'^[A-Z][A-Za-z ()-]+$')

    def test_permissions(self):
        self.assertEqual(self.permissions['unauthenticated'].keys(), {'description', 'read'})
        self.assertEqual(self.permissions['unauthenticated']['read'], {'ubus': {'session': ['access'], 'luci': ['getFeatures']}})
        for name, entry in self.permissions.items():
            write = entry.get('write', {})
            self.assertLessEqual(set(write.get('uci', ())), {'wireless', 'system', 'luci'}, name)
            tasks = {'uf-tasks': {'/etc/crontabs/root', '/etc/init.d/cron reload'}, 'uf-update': {'/tmp/uf-update/part[0-9][0-9]'}}.get(name, set())
            self.assertLessEqual(set(write.get('file', {})), {'/bin/kill', '/sbin/wifi'} | tasks, name)
            for path in entry.get('read', {}).get('file', {}):
                self.assertFalse(any(word in path for word in ('uf-', 'rpcd', 'shadow', '/tmp', 'debug')), path)

    def test_starts_in_english(self):
        """The other language is only a choice, and only its own file has its words."""
        text = (HERE/'panel/luci.conf').read_text()
        self.assertEqual(re.findall(r"option lang '(.*)'", text), ['en'])
        languages = text.split("config internal 'languages'\n")[1].split('\n\n')[0]
        self.assertEqual(languages.strip(), "option en 'English'\n\toption pt_br 'Português do Brasil'")
        self.assertEqual([path for path in panel.overlay() if 'i18n' in path or 'pt-br' in path], [translation.CATALOGUE, translation.SCRIPT])
        for name in {*panel.OWN.values()} - {'luci.conf'}:
            self.assertNotRegex((HERE/'panel'/name).read_text(), r'pt_br|[\u00c0-\u00d6\u00d8-\u00f6\u00f8-\u00ff]', name)

    def test_panel_icons(self):
        """Every icon that a page names has its place in the style sheet, or it would show as a full square."""
        style = (HERE/'panel/uf.css').read_text()
        known = set(re.findall(r'\.i-([a-z]+) \{ --n:[0-9]+ \}', style))
        used = set()
        for name in ('net.ut', 'gpon.ut', 'connection.ut', 'access.ut', 'devices.ut', 'forwards.ut', 'security.ut', 'backup.ut', 'wifi.ut', 'restart.ut', 'update.ut', 'guide.ut', '05_internet.js', 'uf-page.js'):
            text = (HERE/'panel'/name).read_text()
            used.update(re.findall(r'\bi-([a-z]+)', text))
            for names in re.findall(r"const icons = \[(.*?)\];|, '([a-z]+)', now\.steps", text):
                used.update(re.findall('[a-z]+', ' '.join(names)))
        kinds = re.findall(r"[a-z]: \[ '[^']*', '([a-z]+)' \]", (HERE/'panel/ufseen.uc').read_text())
        self.assertEqual(len(kinds), 7)
        used.update(kinds, re.findall(r"\?\? '(unknown)'", (HERE/'panel/devices.ut').read_text()))
        self.assertLessEqual({'provider', 'globe', 'laser'}, used)
        used.update(re.findall(r"\? '(done)' : '(todo)'", (HERE/'panel/guide.ut').read_text())[0])
        self.assertEqual(used, known)

    def test_words_of_the_menu(self):
        """The search of the menu knows every page by more words than its title, and no page that is not there."""
        text = (HERE/'panel/uf-menu.js').read_text()
        words = dict(re.findall(r"^\t\t'([a-z_/]+)': '([a-z -]+)',?$", text, re.M))
        self.assertEqual({'admin/'+path for path in words},
                         {path for path, entry in self.menu.items() if 'title' in entry and path.count('/') == 2})
        for word, path in (('password', 'system/admin'), ('dmz', 'network/forwards'), ('virus', 'network/security'), ('speed', 'status/connection'), ('reboot', 'system/reboot')):
            self.assertIn(word, (words[path] + ' ' + self.menu['admin/'+path]['title'].lower()).split())

    def test_addresses_follow_the_contents(self):
        """A browser keeps scripts and styles by address, so an update must change it."""
        header = panel.overlay()[panel.HEADER][1].decode()
        self.assertIn(f"pkgs_update_time = '{panel.version()}';", header)
        for name in ('header.ut', 'net.ut', 'gpon.ut', 'access.ut', 'devices.ut', 'forwards.ut', 'security.ut', 'backup.ut', 'wifi.ut', 'restart.ut'):
            for address in re.findall(r'uf(?:\.css|-(?:page|file|menu|wifi)\.js)[^"]*', (HERE/'panel'/name).read_text()):
                self.assertTrue(address.endswith('?v={{ pkgs_update_time }}'), (name, address))
        before = panel.version()
        with unittest.mock.patch.dict(panel.OWN, {panel.WWW+'bootstrap/uf.css': 'uf-page.js'}):
            self.assertNotEqual(panel.version(), before)

    @unittest.skipUnless(shutil.which('node'), 'Needs node')
    def test_address_lookup_only_when_online(self):
        """Count WAN lookups, including when an old address might still exist."""
        source = (HERE/'fiber/ufnet.uc').read_text()
        functions = '\n'.join(re.findall(r'^function (?:summary|status)\(.*?^}', source, re.M | re.S))
        check = '''
        const _ = text => text, fault = () => null, saved = { state: () => ({}) };
        let line, step, calls = 0;
        const laser = { status: () => line };
        function wan_address() { calls++; return { ip: '192.0.2.1' }; }
        function require() { return { status: () => ({ step }) }; }
        const results = [];
        for (const [on, phase, client] of [[false, 0, 'active'], [true, 3, 'active'], [true, 5, 'auth'], [true, 5, 'active']]) {
            line = { on, phase };
            step = client;
            results.push([status().summary.address, calls]);
        }
        console.log(JSON.stringify(results));
        '''
        output = sp.check_output(['node', '-e', functions + check], text=True)
        self.assertEqual(json.loads(output), [[None, 0], [None, 0], [None, 0], [{'ip': '192.0.2.1'}, 1]])

    def test_summary_only_reads(self):
        """rpcd runs as root for every session. Two methods, no laser, and the only argument is the language."""
        text = (HERE/'panel/uf-panel.uc').read_text()
        self.assertEqual(re.findall(r'(\w+): \{\s+(?:args: (.*),\s+)?call:', text), [('summary', "{ lang: 'en' }"), ('traffic', '')])
        self.assertEqual(re.findall(r'request\b.*', text), ['request) => {', 'request.args.lang);'])
        for word in ('laser', 'writefile', 'popen', 'system'):
            self.assertNotIn(word, text)
        self.assertEqual({name: entry['read']['ubus']['uf-panel'] for name, entry in self.permissions.items()
                          if 'uf-panel' in entry.get('read', {}).get('ubus', {})}, {'uf-base': ['summary', 'traffic']})
        self.assertFalse([name for name, entry in self.permissions.items()
                          if 'uf-panel' in entry.get('write', {}).get('ubus', {})])
        self.assertNotIn('admin/network/wan/summary', self.menu)


class Restart(unittest.TestCase):
    """uf-restart with a pretend clock. 2027-01-04 is a Monday."""
    FAKES = """T={start} U={uptime}
sleep() {{ T=$((T + $1)) U=$((U + $1)); {event} [ "$U" -lt {limit} ] || {{ echo end; exit; }}; }}
export TZ=UTC0
date() {{ case "$1" in -d) command date -u -d "$2" "$3" ;; *) command date -u -d "@$T" "$1" ;; esac; }}
flock() {{ [ ! -e {lab}/busy ]; }}
killall() {{ echo "killall $*"; [ -e {lab}/deaf ] || rm -f {lab}/link; }}
reboot() {{ echo "reboot $(command date -u -d "@$T" '+%a %H:%M')"; exit; }}
logger() {{ echo "$*" >> {lab}/log; }}
"""

    def setUp(self):
        folder = tempfile.TemporaryDirectory()
        self.addCleanup(folder.cleanup)
        self.lab = Path(folder.name)
        (self.lab/'uf-clock').touch()
        (self.lab/'mtd1').touch()
        (self.lab/'uf-pppoe').mkdir()
        (self.lab/'uf-note').write_text((HERE/'fiber/uf-note').read_text().replace('/tmp/', f'{self.lab}/'))

    def run_from(self, day, hour, minute, *args, uptime=90000, hours=24, event=''):
        start = calendar.timegm((2027, 1, 3+day, hour, minute, 0))
        text = (HERE/'fiber/uf-restart').read_text().replace('/tmp/', f'{self.lab}/')
        # Keep every 30-second tick, but use bash's built-in UTC formatter
        # instead of 20,160 subshells and date processes per simulated week.
        for old, new in (('< /proc/uptime', '<<< "$U.05 1.00"'),
                         ("since $(date '+%u %H %M')", """printf -v tick '%(%u %H %M)T' "$T"; since $tick"""),
                         ('/usr/libexec/uf-note', f'{self.lab}/uf-note'), ('/sys/class/net/ppp-wan', f'{self.lab}/link'),
                         ('/dev/mtd1', f'{self.lab}/mtd1'), ('PATH=/usr/sbin:/usr/bin:/sbin:/bin', 'PATH=/usr/bin:/bin')):
            self.assertEqual(text.count(old), 1, old)
            text = text.replace(old, new)
        fakes = self.FAKES.format(lab=self.lab, start=start, uptime=uptime, limit=uptime+3600*hours, event=event)
        (self.lab/'script').write_text(fakes + text)
        shutil.rmtree(self.lab/'uf-events', True)
        done = sp.run(['bash', '--posix', self.lab/'script', *args], capture_output=True, text=True, timeout=300)
        self.assertEqual(done.stderr, '')
        self.code = done.returncode
        notes = self.lab/'uf-events/new'
        self.notes = re.findall(r'^[0-9.]+ (.+) [.]$', notes.read_text(), re.M) if notes.exists() else []
        return done.stdout.splitlines()

    def test_days_and_hours(self):
        self.assertEqual(self.run_from(1, 3, 0, 'plan', '7f0400'), ['reboot Mon 04:00'])
        self.assertEqual(self.run_from(1, 4, 11, 'plan', '7f0400'), ['reboot Tue 04:00'])
        self.assertEqual(self.run_from(1, 20, 0, 'plan', '400830', hours=140), ['reboot Sun 08:30'])
        self.assertEqual(self.run_from(7, 23, 0, 'plan', '010009'), ['reboot Mon 00:09'])
        self.assertEqual(self.run_from(3, 5, 0, 'plan', '030400', hours=36), ['end'])
        # A plan just before midnight belongs to its own day.
        (self.lab/'busy').touch()
        busy = f'[ $T -lt {calendar.timegm((2027, 1, 11, 0, 2, 0))} ] || rm -f {self.lab}/busy;'
        self.assertEqual(self.run_from(7, 23, 0, 'plan', '402358', event=busy), ['reboot Mon 00:02'])
        self.assertEqual(self.run_from(6, 23, 50, 'plan', '012358', hours=1), ['end'])

    def test_never_early_nor_twice(self):
        # Two hours of work come first.
        self.assertEqual(self.run_from(1, 3, 59, 'plan', '7f0400', uptime=0, hours=20), ['end'])
        self.assertEqual(self.run_from(1, 2, 15, 'plan', '7f0400', uptime=0, hours=20), ['end'])
        self.assertEqual(self.run_from(1, 1, 55, 'plan', '7f0400', uptime=0, hours=20), ['reboot Mon 04:00'])
        # After the restart the same time comes again, because the clock went back one hour.
        back = '[ $U != 3510 ] || T=$((T - 3600));'
        self.assertEqual(self.run_from(1, 4, 2, 'plan', '7f0400', uptime=30, hours=20, event=back), ['end'])
        # No time from the internet, no restart.
        (self.lab/'uf-clock').unlink()
        self.assertEqual(self.run_from(1, 3, 0, 'plan', '7f0400'), ['end'])
        self.assertEqual(self.notes, [])

    def test_busy_flash(self):
        (self.lab/'busy').touch()
        self.assertEqual(self.run_from(1, 3, 0, 'plan', '7f0400', hours=20), ['end'])
        free = f'[ $T -lt {calendar.timegm((2027, 1, 4, 4, 5, 0))} ] || rm -f {self.lab}/busy;'
        self.assertEqual(self.run_from(1, 3, 0, 'plan', '7f0400', event=free), ['reboot Mon 04:05'])
        # The owner's own order waits for a save, but not forever.
        (self.lab/'busy').touch()
        start = calendar.timegm((2027, 1, 4, 12, 0, 0))
        free = f'[ $T -lt {start+8} ] || rm -f {self.lab}/busy;'
        self.assertEqual(self.run_from(1, 12, 0, 'now', event=free), ['reboot Mon 12:00'])
        self.assertFalse((self.lab/'busy').exists())
        (self.lab/'busy').touch()
        (self.lab/'log').unlink()
        self.assertEqual(self.run_from(1, 12, 0, 'now'), ['reboot Mon 12:00'])
        self.assertIn('still busy', (self.lab/'log').read_text())

    def test_end_of_the_session(self):
        """pppd says goodbye first. One that does not is not waited for."""
        (self.lab/'link').touch()
        self.assertEqual(self.run_from(1, 12, 0, 'now'), ['killall pppd', 'reboot Mon 12:00'])
        self.assertTrue((self.lab/'uf-pppoe/hangup').exists())
        (self.lab/'link').touch()
        (self.lab/'deaf').touch()
        self.assertEqual(self.run_from(1, 3, 50, 'plan', '7f0400'), ['killall pppd', 'reboot Mon 04:00'])

    def test_history(self):
        """After the start the router says that it was the plan. A power cut at another time, or a plan saved later, says nothing."""
        self.run_from(1, 4, 2, 'plan', '7f0400', uptime=40, hours=1)
        self.assertEqual(self.notes, ['restart planned'])
        for hour, minute, uptime in ((4, 40, 40), (3, 59, 20), (4, 30, 1700)):
            self.run_from(1, hour, minute, 'plan', '7f0400', uptime=uptime, hours=1)
            self.assertEqual(self.notes, [], (hour, minute, uptime))

    def test_answer_for_the_wifi(self):
        """uf-wifi asks whether the start was the planned one. A person's restart close to the time is not."""
        def planned(plan, hour, minute, uptime):
            (self.lab/'plan').write_text(plan)
            tool = f'uf-settings() {{ [ "$*" = "get restart" ] && grep . {self.lab}/plan; }}'
            return self.run_from(1, hour, minute, 'was-planned', uptime=uptime, event='}\n' + tool + '\nunused() {')
        code = lambda *args: (planned(*args), self.code)[1]
        self.assertEqual(code('7f0400', 4, 2, 60), 0)
        self.assertEqual(code('7f0400', 6, 2, 7260), 0)     # The clock came two hours later
        self.assertEqual(code('7f0400', 4, 8, 60), 1)
        self.assertEqual(code('7f0400', 3, 59, 60), 1)
        self.assertEqual(code('020400', 4, 2, 60), 1)       # Only on Tuesdays
        self.assertEqual(code('', 4, 2, 60), 1)
        self.assertEqual(code('x', 4, 2, 60), 1)

    def test_wrong_orders(self):
        for args in ((), ('now', 'x'), ('plan',), ('plan', ''), ('plan', '7f040'), ('plan', '7f0400;reboot'),
                     ('plan', '800400'), ('plan', '000400'), ('plan', '7f2400'), ('plan', '7f2959'), ('then',)):
            text = (HERE/'fiber/uf-restart').read_text().replace('. /usr/libexec/uf-note', 'reboot() { echo reboot; }')
            done = sp.run(['sh', '-c', text, 'uf-restart', *args], capture_output=True, text=True, timeout=5)
            self.assertEqual((done.returncode, done.stdout), (2, ''), args)

    def test_service_only_with_a_plan(self):
        def start(answer):
            fakes = f'uf-settings() {{ [ "$*" = "get restart" ] && {answer}; }}\nprocd_open_instance() {{ echo open; }}\n' \
                    'procd_set_param() { echo "$*"; }\nprocd_close_instance() { :; }\n'
            return sp.run(['bash', '-c', fakes + (HERE/'fiber/init-restart').read_text() + '\nstart_service'],
                          capture_output=True, text=True).stdout.splitlines()
        self.assertEqual(start('false'), [])
        self.assertEqual(start('echo 7f0400')[:2], ['open', 'command /usr/libexec/uf-restart plan 7f0400'])


class KeepLaser(unittest.TestCase):
    """The service that turns the laser on, with a pretend driver and a clock without waits."""
    STATE = 'fiber=v1 state={} error=0 ended=0 restarts=0 releases=0 registration=0 last=none'

    def run_service(self, before, answers, stop=False, guard='last=none phase=0 trips=0', held=''):
        """Returns the waits and orders in turn, and what the service said."""
        # The service opens its own lock on descriptor 9.
        with (tempfile.TemporaryDirectory() as folder, (Path(folder)/'lock').open('w') as lock,
              open(fcntl.fcntl(lock, fcntl.F_DUPFD_CLOEXEC, 10), 'w') as page):
            root = Path(folder)
            # Hold the page's lock for either one simulated sleep or the
            # entire run. The first sleep can release the shared file lock.
            if held:
                fcntl.flock(page, fcntl.LOCK_EX)
            release = f'flock -u {page.fileno()}' if held == 'once' else ':'
            (root/'line').write_text(self.STATE.format(before)+'\n' if before else '')
            for i, (code, state, text) in enumerate(answers):
                (root/f'answer{i}').write_text(f'{code} {state} {text}\n')
            interrupt = ''
            if stop:
                signal = f': > {root}/ready' if stop == 'starting' else 'kill $PPID'
                interrupt = f'trap "echo cut >> {root}/trace; exit 0" TERM; {signal}; for i in 1 2 3 4 5 6 7 8 9; do sleep.real .1; done'
            tools = {
                # Each order takes the next answer. After the last one the test ends.
                'ucode': f"""n=$(cat {root}/n 2>/dev/null || echo 0); echo $((n+1)) > {root}/n; echo order >> {root}/trace
[ -e {root}/answer$n ] || {{ kill $PPID; exec sleep.real 5; }}
{interrupt}
read -r code state text < {root}/answer$n
echo "{self.STATE.format('$state')}" > {root}/line; echo "$text"; exit $code""",
                'sleep': f"""echo "$1" >> {root}/trace
n=$(grep -c . {root}/trace); [ $n != 1 ] || {release}
[ $n -lt 40 ] || kill $PPID""",
                'sleep.real': f'exec {shutil.which("sleep")} "$@"',
            }
            for name, body in tools.items():
                (root/name).write_text('#!/bin/sh\n'+body+'\n')
                (root/name).chmod(0o755)
            (root/'uf-note').write_text((fiber_bank.HERE/'fiber/uf-note').read_text().replace('/tmp/', folder+'/'))
            (root/'guard').write_text(f'guard=idle {guard}\n')
            script = (fiber_bank.HERE/'fiber/uf-laser').read_text()
            for old, new in (('/usr/libexec/uf-note', f'{root}/uf-note'), ('/sys/class/net/pon0/onu_guard', f'{root}/guard'),
                             ('PATH=/usr/sbin:', f'PATH={root}:/usr/sbin:'), ('/sys/kernel/debug/uf_fiber', f'{root}/line'),
                             ('/tmp/uf-laser.log', f'{root}/said'), ('/tmp/uf-laser.lock', f'{root}/lock')):
                self.assertEqual(script.count(old), 1)
                script = script.replace(old, new)
            if stop == 'starting':
                # Deliver TERM in the parent after the child installs its trap but before the PID assignment.
                script = script.replace('            child=$!', f"""
            while [ ! -e {root}/ready ]; do sleep.real .01; done
            kill -TERM "$$"
            child=$!""")
            (root/'service').write_text(script)
            done = sp.run(['sh', root/'service'], capture_output=True, text=True, timeout=30,
                          pass_fds=(page.fileno(),) if held == 'once' else ())
            self.assertEqual((done.returncode, done.stderr), (0, ''))
            notes = root/'uf-events/new'
            self.notes = re.findall(r'^[0-9.]+ (.+) [.]$', notes.read_text(), re.M) if notes.exists() else []
            return (root/'trace').read_text().split(), done.stdout.splitlines()

    def test_tries_until_it_works(self):
        trace, said = self.run_service('off', [(1, 'off', 'no chip')]*4+[(0, 'running', 'on')])
        self.assertEqual(trace[:14], 'order 10 10 order 20 10 order 40 10 order 60 10 order 10'.split())
        self.assertEqual(set(trace[14:]), {'10'})        # On, so it only looks
        self.assertEqual(said, ['no chip', 'on'])        # The same answer once
        self.assertEqual(self.notes, ['laser refused']*4 + ['laser on', 'line down'])

    def test_line_that_ended(self):
        for state in 'ended', 'stuck':
            trace, _ = self.run_service(state, [(0, 'waiting', 'on')])
            self.assertEqual((trace[0], set(trace[1:])), ('order', {'10'}))
            self.assertEqual(self.notes, ['laser '+state, 'laser on', 'line down'])

    def test_accepted_orders_that_end_again(self):
        """The pause grows also when the driver takes every order. Only a line that works makes it short again."""
        trace, _ = self.run_service('ended', [(0, state, 'on') for state in ('ended', 'stuck', 'ended', 'ended')])
        self.assertEqual(trace[:12], 'order 10 10 order 20 10 order 40 10 order 60 10'.split())
        # The first look after a start is no proof.
        trace, _ = self.run_service('ended', [(0, 'ended', 'on')]*3 + [(0, 'receiving', 'on')])
        self.assertEqual(trace[9:12], ['order', '60', '10'])

    def test_line_that_works_or_is_busy(self):
        for state in 'waiting', 'receiving', 'running', '':
            self.assertEqual(set(self.run_service(state, [])[0]), {'10'}, state)
            self.assertEqual(self.notes, ['laser on', 'line down'] if state else [])

    def test_order_of_the_page(self):
        """While the page gives its orders the service gives none. If the page dies in between, the service goes on from there."""
        trace, _ = self.run_service('off', [(0, 'running', 'on')], held='always')
        self.assertEqual(set(trace), {'10'})
        trace, _ = self.run_service('off', [(0, 'running', 'on')], held='once')
        self.assertEqual(trace[:2], ['10', 'order'])
        self.assertEqual(trace.count('order'), 1)

    def test_stop_with_its_cause(self):
        """Each change is written once, in 40 looks at the same state."""
        self.run_service('running', [], guard='last=burst phase=5 trips=3')
        self.assertEqual(self.notes, ['stop last=burst phase=5 trips=3', 'laser on', 'line down'])

    def test_stop_during_an_order(self):
        """No order may come after the service was stopped."""
        for when in (True, 'starting'):
            self.assertEqual(self.run_service('off', [(0, 'running', 'on')], stop=when), (['order', 'cut'], []))


@unittest.skipUnless((fiber_bank.ROOT/fiber_bank.FILENAME).exists(), 'Build the image first')
@requires_dtb
class Image(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.files = fiber_bank.verified_files()
        cls.blob = fiber_bank.verified_image()
        cls.tree = (fiber_bank.ROOT/fiber_bank.image.TREE).read_bytes()

    def test_file_is_private(self):
        self.assertEqual(stat.S_IMODE((fiber_bank.ROOT/fiber_bank.FILENAME).stat().st_mode), 0o600)
        self.assertEqual(self.blob[32:64].rstrip(b'\0'), fiber_bank.bank.FIBER)
        # What uf-image wants of its successor, and the mark that it shares with the installer.
        self.assertEqual((self.blob[16:24], self.blob[28:32]), (bytes.fromhex('8100000081000000'), bytes([5, 5, 2, 0])))
        self.assertIn('#define MARK "%s"' % fiber_bank.bank.MARK.rstrip(b'\xff\0').decode(), (HERE/'wan/flash.h').read_text())
        # With the signature that openwrt/sign.py puts at the end.
        self.assertIn(f'data-most="{fiber_bank.bank.SIZE+111}"', (HERE/'panel/update.ut').read_text())

    def test_the_router_takes_it(self):
        """The packaged file goes through uf-image into a flash as large as the router's."""
        run_c('image/test_image_tool.c', *Store.FLAGS, f'-DBLOCKS={fiber_bank.bank.SIZE//0x10000}', given=[fiber_bank.ROOT/fiber_bank.FILENAME])

    def test_changed_files_are_refused(self):
        def refuse(path, change):
            files = dict(self.files)
            change(files)
            with self.assertRaises((ValueError, KeyError), msg=path):
                fiber_bank.check_files(files)
        for path in (*fiber_bank.overlay(), *fiber_bank.LINKS, 'usr/bin/uf-settings', wan.KEY, wan.LOGIN,
                     'usr/sbin/pppd', 'etc/config/network', 'usr/libexec/uf-router'):
            mode, body, extra = self.files[path]
            refuse(path, lambda f: f.update({path: (mode, body + b'x', extra)}))
            refuse(path, lambda f: f.pop(path))
        refuse('laser', lambda f: f.update({'usr/bin/other': (stat.S_IFREG | 0o755, b'#!/bin/sh\necho laser-on', None)}))

    def test_changed_tree_is_refused(self):
        fiber_bank.check_tree(self.tree)
        pin = lambda *cells: struct.pack('>III', 0x100, *cells)
        window = lambda *cells: struct.pack('>II', *cells)
        for before, after in ((pin(2, 0), pin(2, 1)), (pin(4, 1), pin(4, 0)), (pin(30, 0), pin(30, 1)),
                              (window(0x1a10000, 0x20000), window(0x1a10000, 0x30000)), (b'uf-bank1\0', b'uf-bank2\0'),
                              (window(0x1030000, 0x9c0000), window(0x1030000, 0x9d0000)), (window(0x1030000, 0x9c0000), window(0x1020000, 0x9c0000)),
                              (window(0x1a30000, 0x560000), window(0x1a30000, 0x570000)), (window(0x1a30000, 0x560000), window(0x1a20000, 0x570000))):
            self.assertEqual(self.tree.count(before), 1)
            with self.assertRaises(ValueError):
                fiber_bank.check_tree(self.tree.replace(before, after))

    def test_order_at_power_on(self):
        """The service asks the page's code for the laser, after the saved data are in place."""
        links = [path for path, target in fiber_bank.LINKS.items() if target.endswith('/uf-laser')]
        self.assertEqual(links, ['etc/rc.d/S98uf-laser'])
        saved, = (path for path, target in fiber_bank.LINKS.items() if target.endswith('/uf-saved'))
        self.assertLess(saved, links[0])
        users = {path for path, (mode, body, _) in self.files.items() if stat.S_ISREG(mode) and b'power_on()' in body}
        self.assertEqual(users, {'usr/libexec/uf-laser', fiber_bank.LUCI+'controller/ufnet.uc'})

    def test_no_script_writes_an_order(self):
        for path, (mode, body, _) in self.files.items():
            if stat.S_ISREG(mode) and (body.startswith(b'#!') or path.startswith(('etc/', 'usr/libexec/'))):
                self.assertNotIn(b'laser-on', body, path)
                if path != 'usr/libexec/uf-laser':      # Only reads the state
                    self.assertNotIn(b'uf_fiber', body, path)


if __name__ == '__main__':
    unittest.main()
