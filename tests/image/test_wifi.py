"""Run the Wi-Fi controller against a temporary network and synthetic credentials."""
import json
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tempfile
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from common import ROOT
import image
from shared import recovery_script
from mips_tools import extract_tools


# Never call the host's network tools. Use real files to exercise the controller's
# rollback, permissions and state across independent shell invocations.
RADIO_STATUS = r"""
check_radio() { :; }
sleep() { :; }
iw() {
    case "$*" in
        'reg set BR') ;;
        'reg get') echo 'country BR: DFS-FCC' ;;
        'dev phy0-ap0 info') printf 'type AP\nchannel 1 (2412 MHz)\n' ;;
        'dev phy0-sta0 info') echo "4addr: $FOUR_ADDR" ;;
        *) return 1 ;;
    esac
}
ubus() {
    case "$*" in
        'call hostapd.phy0-ap0 get_status') echo probe >> "$LAB/probes"; echo "$AP_RESULT" ;;
        'call wpa_supplicant bss_info {"iface":"phy0-sta0"}') echo "$STA_RESULT" ;;
        'call network reload') echo reload >> "$LAB/events" ;;
        *) return 1 ;;
    esac
}
"""

SERVICES = RADIO_STATUS + r"""
wifi() {
    echo "$*" >> "$LAB/events"
    case "$*" in
        'up radio0')
            mkdir "$bridge/phy0-ap0" "$LAB/sys/class/net/phy0-ap0"
            echo "${AP_MAC:-}" > "$LAB/sys/class/net/phy0-ap0/address"
            printf 'wpa=2\nwpa_pairwise=%s\n' "$CIPHER" > "$ap_conf"
            cp "$ap_conf" "$ap_conf.prev"
            if grep -q "wifi-iface 'uplink'" "$profile"; then
                mkdir "$bridge/phy0-sta0"
                touch "$sta_conf" "$sta_conf.prev" "$LAB/var/run/hostapd-phy0-ap0.psk"
            fi
            case "$FAULT" in
                link) echo 1 > "$LAB/sys/class/net/lan3/carrier" ;;
                edit_failure) echo '# external update' > "$profile"; return 1 ;;
                failure) return 1 ;;
                signal) kill -TERM "$$" ;;
            esac
            ;;
        'down radio0')
            rm -f "$LAB/sys/class/net/phy0-ap0/address"
            rmdir "$LAB/sys/class/net/phy0-ap0" 2>/dev/null || :
            rmdir "$bridge/phy0-ap0" "$bridge/phy0-sta0" 2>/dev/null || :
            if [ "$FAULT" = other ]; then echo '# foreign' > "$profile"; fi
            ;;
        *) return 1 ;;
    esac
}
"""

HOST = r"""
uci() {
    case "$*" in
        'changes wireless') ;;
        '-q get wireless.radio0.channel') grep "option channel" "$profile" | cut -d "'" -f 2 ;;
        '-q get wireless.uplink.ssid') grep "option ssid" "$profile" | tail -n1 | cut -d "'" -f 2 ;;
        '-q get wireless.uplink') grep -q "wifi-iface 'uplink'" "$profile" ;;
        *) return 1 ;;
    esac
}
jsonfilter() {
    "$PYTHON" -c 'import sys,json
data=json.load(sys.stdin)
for field in sys.argv[2::2]:
    print(data[field[2:]])' "$@"
}
"""

GUEST = r"""
uci() {
    "$QEMU" -L "$ROOT" "$ROOT/uci" -c "$LAB/etc/config" -C "$LAB/var/run" -t "$LAB/var/run" "$@"
}
jsonfilter() {
    "$QEMU" -L "$ROOT" "$ROOT/jsonfilter" "$@"
}
"""


class WifiModes(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.qemu = os.environ.get('UF_QEMU_MIPS')
        cls.shell = ['bash']
        if cls.qemu == '':
            raise ValueError('UF_QEMU_MIPS must name a MIPS emulator')
        if cls.qemu:
            guest = tempfile.TemporaryDirectory()
            cls.addClassCleanup(guest.cleanup)
            cls.root = Path(guest.name)
            extract_tools(cls.root)
            runner = [cls.qemu, '-L', guest.name]
            version = subprocess.check_output([*runner, cls.root / 'wpa_supplicant', '-v'])
            if b'wpa_supplicant v' not in version:
                raise ValueError('Unexpected Wi-Fi client')
            cls.shell = [*runner, cls.root / 'busybox', 'ash']

    def setUp(self):
        lab = tempfile.TemporaryDirectory()
        self.addCleanup(lab.cleanup)
        self.lab = Path(lab.name)
        self.net = self.lab / 'sys/class/net'
        self.profile = self.lab / 'etc/config/wireless'
        self.template = (image.WIFI / 'wireless').read_bytes()
        for directory in ('var/run', 'proc', 'etc/config', 'usr/share/uf-wifi', 'usr/sbin',
                          'sys/class/net/br-lan/brif'):
            (self.lab / directory).mkdir(parents=True)
        for n in range(1, 5):
            port = self.net / f'lan{n}'
            port.mkdir()
            (self.net/'br-lan/brif'/port.name).mkdir()
            (port / 'carrier').write_text('0\n')
        (self.lab / 'proc/mounts').write_text('tmpfs / tmpfs rw 0 0\n')
        (self.lab / 'usr/sbin/wpa_supplicant').touch(mode=0o700)
        (self.lab / 'usr/share/uf-wifi/wireless').write_bytes(self.template)
        self.profile.write_bytes(self.template)
        self.profile.chmod(0o600)
        self.params = ['Test network-2.4', '6', 'sample key!9', 'different_test_key']
        self.ap = dict(ssid='UFiber-AP', status='ENABLED', freq=2437)
        self.sta = dict(ssid=self.params[0], freq='2437', key_mgmt='WPA2-PSK',
                        wpa_state='COMPLETED', pairwise_cipher='CCMP')
        (self.lab/'root').mkdir()
        self.store = self.lab/'root/.uf-id'
        (self.net/'br-lan/bridge').mkdir()
        self.address = self.net/'br-lan/address'
        self.original = ':'.join(['00','11','22','33','44','55'])
        self.mac = ':'.join(['02','1a','2b','3c','4d','5e'])
        self.address.write_text(self.original+'\n')
        self.port = self.net/'lan4'
        self.member = self.net/'br-lan/brif/lan4'
        self.port_mac = self.original[:-1]+'6'
        (self.port/'address').write_text(self.port_mac+'\n')
        self.default_network = (image.HERE/'network').read_bytes()
        self.network = self.lab/'etc/config/network'
        self.network.write_bytes(self.default_network)
        (self.lab/'usr/share/uf-wifi/network').write_bytes(self.default_network)
        identity = (image.HERE/'uf-id').read_text()
        if self.qemu:
            script = (self.root/'uf-ap').read_text()
            recovery = (self.root/'uf-recover').read_text()
        else:
            script = (image.WIFI/'uf-ap').read_text()
            recovery = recovery_script()
        def relocate(text):
            return re.sub(r'/(?:sys|etc|proc|var|usr|root)/', lambda m: lab.name + m[0], text)
        script, recovery, identity = map(relocate, (script, recovery, identity))
        stub = r"""
mv() {
    if [ "$FAULT" = restore-move ]; then
        case "$2" in */old) return 1 ;; esac
    fi
    command mv "$@"
}
ip() {
    [ "$1 $2 $3 $4 $5" = 'link set dev br-lan address' ] || return 1
    echo change >> "$LAB/events"
    [ "$FAULT" = ignored ] || echo "$6" > "$LAB/sys/class/net/br-lan/address"
    [ "$FAULT" != failure ]
}
sleep() { :; }
uci() {
    case "$*" in
        'changes network'|'changes wireless')
            if [ "$FAULT" = "$2-pending" ]; then echo pending; fi ;;
        *) return 1 ;;
    esac
}
ubus() {
    [ "$*" = 'call network reload' ] || return 1
    echo reload >> "$LAB/events"
    if grep -q "config interface 'wan'" "$network"; then
        rmdir "$net/br-lan/brif/lan4" 2>/dev/null || :
        grep 'option macaddr' "$network" | cut -d "'" -f 2 > "$net/lan4/address"
    else
        mkdir -p "$net/br-lan/brif/lan4"
        echo "$PORT_MAC" > "$net/lan4/address"
    fi
    if [ ! -e "$LAB/fault" ]; then
        touch "$LAB/fault"
        case "$FAULT" in
            failure|restore-move) return 1 ;;
            ignored) echo "$PORT_MAC" > "$net/lan4/address" ;;
            enslaved) mkdir -p "$net/br-lan/brif/lan4" ;;
            signal) kill -TERM "$$" ;;
        esac
    fi
}
"""
        tool = self.lab/'uf-id'
        tool.write_text(identity.replace('set -eu',stub+'set -eu'))
        tool.chmod(0o700)
        # Shorten only the polling limit. No real clock, network or radio is used.
        script = script.replace('wait_seconds=40', 'wait_seconds=2').replace('wait_seconds=15', 'wait_seconds=2')
        self.script = script.replace('mode=${1:-check}', SERVICES + (GUEST if self.qemu else HOST) +
                                     '\nmode=${1:-check}')
        self.assertIn(SERVICES, self.script)
        recovery = recovery.replace('wait_seconds=40', 'wait_seconds=2').replace('wait_seconds=15', 'wait_seconds=2')
        self.recovery = recovery.replace('mode=check\n', SERVICES + (GUEST if self.qemu else HOST) + '\nmode=check\n')
        self.assertIn(SERVICES, self.recovery)

    def test_profile_saved_in_the_panel(self):
        """LuCI drops the marker line and accepts other channels and ciphers."""
        import wan
        script = wan.access_point().decode()
        for prefix in ('/sys/', '/etc/', '/proc/', '/var/', '/usr/', '/root/'):
            script = script.replace(prefix, str(self.lab) + prefix)
        off = """uci() {
    [ "$*" != '-q get wireless.radio0.disabled' ] || echo "$RADIO_OFF"
    [ "$*" != '-q get wireless.@wifi-iface[0].disabled' ] || echo "$AP_OFF"
}
"""
        tools = SERVICES + (GUEST if self.qemu else HOST) + off
        self.script = script.replace('mode=${1:-check}', tools + '\nmode=${1:-check}')
        self.profile.write_text("config wifi-device 'radio0'\n")
        off = dict(RADIO_OFF='0', AP_OFF='')
        self.assertIn('not ready', self.run_ap('status', success=False, **off))
        (self.net/'br-lan/brif/phy0-ap0').mkdir()
        for channel in (6, 13):
            self.ap = dict(ssid='Another name', status='ENABLED', freq=2407 + 5 * channel, channel=channel)
            self.assertIn(f'active on channel {channel}.', self.run_ap('status', **off))
        self.ap['status'] = 'ACS'
        self.assertIn('not ready', self.run_ap('status', success=False, **off))
        for off in (dict(RADIO_OFF='1', AP_OFF=''), dict(RADIO_OFF='', AP_OFF='1')):
            self.assertIn('turned off in the panel', self.run_ap('status', **off))

    def run_ap(self, action, success=True, inputs=None, **options):
        env = dict(PATH=str(self.lab)+':'+os.defpath, PYTHON=sys.executable, LAB=str(self.lab), CIPHER='CCMP', FAULT='',
                   AP_RESULT=json.dumps(self.ap), STA_RESULT=json.dumps(self.sta), FOUR_ADDR='on')
        if self.qemu:
            env.update(QEMU=self.qemu, ROOT=str(self.root))
        env.update(options)
        if inputs is None:
            inputs = self.params if action == 'repeat' else self.params[3:] if action == 'on' else []
        command = [self.recovery, 'uf-recover'] if action == 'recover' else [self.script, 'uf-ap', *action.split()]
        result = subprocess.run([*self.shell, '-c', *command],
                                text=True, env=env, input=''.join(line+'\n' for line in inputs),
                                capture_output=True, timeout=12)
        out = result.stdout + result.stderr
        for value in (self.params[0], *self.params[2:]):
            self.assertNotIn(value, out)
        self.assertEqual(result.returncode == 0, success, out)
        self.assertFalse(list(self.profile.parent.glob('.uf-ap.*')))
        self.assertFalse((self.lab / 'var/run/uf-ap.lock').exists())
        return out

    def assert_stopped(self):
        self.assertEqual(self.profile.read_bytes(), self.template)
        self.assertEqual(self.profile.stat().st_mode & 0o777, 0o600)
        self.assertFalse(list((self.lab / 'var/run').iterdir()))
        self.assertIn('Wi-Fi disabled', self.run_ap('status'))


    def identity(self, action, field='', value='', success=True, fault=''):
        cmd = [*self.shell, self.lab/'uf-id', action]
        if field:
            cmd.append(field)
        result = subprocess.run(cmd, input=value+'\n', text=True, capture_output=True,
                                env=dict(PATH=os.defpath, LAB=str(self.lab), FAULT=fault,
                                         PORT_MAC=self.port_mac), timeout=5)
        out = result.stdout + result.stderr
        if value and len(value) > 5:
            self.assertNotIn(value, out)
        self.assertEqual(result.returncode == 0, success, out)
        self.assertFalse((self.lab/'var/run/uf-ap.lock').exists())
        self.assertFalse(list(self.store.glob('.change.*')))
        if fault != 'restore-move':
            self.assertFalse(list(self.store.glob('.network.*')))
        return out.strip()

    def test_inventory(self):
        self.identity('set','serial','ASSET-123.4')
        self.identity('set','label','Workshop shelf 4')
        status = self.identity('status')
        self.assertNotIn('ASSET',status)
        self.assertNotIn('Workshop',status)
        self.assertEqual(self.identity('get','serial'),'ASSET-123.4')
        self.assertEqual(self.store.stat().st_mode & 0o777,0o700)
        self.assertEqual((self.store/'serial').stat().st_mode & 0o777,0o600)
        self.identity('clear','serial')
        self.identity('get','serial',success=False)
        self.assertEqual(self.identity('get','label'),'Workshop shelf 4')
        self.assertEqual(self.address.read_text().strip(), self.original)
        self.assertFalse((self.lab/'events').exists())

    def test_inventory_validation(self):
        for field, value in (('label','bad/label'),('label',' Lab123'),('serial','x'*41),
                             ('serial','$(id)'),('ssid',"bad'quote"),('ssid','x'*33),
                             ('../serial','x'),('pon','x'),('password','x')):
            self.identity('set',field,value,False)
        for prefix in ('00','01','03','04','ff'):
            self.identity('set','lan-mac',prefix+self.mac[2:],False)
        for value in ('invalid',self.mac[:-1],self.mac+'00'):
            self.identity('set','ap-mac',value,False)
        self.assertFalse(list(self.store.iterdir()))
        self.assertFalse((self.lab/'events').exists())

    def test_identity_storage_guards(self):
        mounts = self.lab/'proc/mounts'
        mounts.write_text('root / ext4 rw 0 0\n')
        self.identity('set','label','Not in RAM',False)
        self.assertFalse(self.store.exists())
        mounts.write_text('tmpfs / tmpfs rw 0 0\n')
        self.identity('set','label','Test inventory')
        (self.store/'serial').symlink_to(self.store/'label')
        self.identity('set','serial','Rejected',False)
        self.assertEqual(self.identity('get','label'),'Test inventory')
        (self.store/'ssid').write_text("invalid'profile\n")
        self.run_ap('on',False)
        self.assertFalse((self.lab/'events').exists())
        self.assertEqual(self.profile.read_bytes(),self.template)
        self.identity('clear','ssid')

    def test_bridge_override_and_revert(self):
        self.identity('set','lan-mac',self.mac.upper())
        self.assertEqual(self.address.read_text().strip(),self.mac)
        self.assertIn('lan-mac  active',self.identity('status'))
        self.identity('set','ap-mac',self.mac,False)
        self.identity('set','lan-mac',self.mac[:-1]+'7')
        self.identity('clear','lan-mac')
        self.assertEqual(self.address.read_text().strip(),self.original)
        self.assertFalse((self.store/'lan-mac').exists())

    def test_bridge_failures(self):
        carrier = self.net/'lan1/carrier'
        for value in ('1',''):
            carrier.write_text(value)
            self.identity('set','lan-mac',self.mac,False)
        self.assertFalse((self.lab/'events').exists())
        carrier.write_text('0')
        for fault in ('failure','ignored'):
            self.identity('set','lan-mac',self.mac,False,fault)
            self.assertEqual(self.address.read_text().strip(),self.original)
            self.assertFalse((self.store/'lan-mac').exists())
        self.identity('set','lan-mac',self.mac)
        self.address.write_text(self.original)
        self.identity('clear','lan-mac',success=False)
        self.assertEqual(self.identity('get','lan-mac'),self.mac)

    def test_wan_stage_apply_edit_clear(self):
        self.identity('apply','wan-mac',success=False)
        self.identity('apply','lan-mac',success=False)
        self.identity('set','wan-mac',self.mac.upper())
        self.assertEqual(self.identity('get','wan-mac'),self.mac)
        self.assertIn('wan-mac  staged',self.identity('status'))
        self.assertEqual(self.network.read_bytes(),self.default_network)
        self.assertFalse((self.lab/'events').exists())
        self.identity('clear','wan-mac')
        self.assertFalse((self.lab/'events').exists())
        self.identity('set','wan-mac',self.mac)
        self.identity('apply','wan-mac')
        self.assertFalse(self.member.exists())
        status = self.identity('status')
        self.assertIn('wan-mac  active on Ethernet lan4',status)
        self.assertNotIn(self.mac,status)
        self.assertEqual((self.port/'address').read_text().strip(),self.mac)
        self.assertEqual(self.network.stat().st_mode & 0o777,0o600)
        self.assertNotIn("list ports 'lan4'",self.network.read_text())
        self.assertIn("option device 'lan4'\n option proto 'none'",self.network.read_text())
        self.assertEqual(self.address.read_text().strip(),self.original)
        new = self.mac[:-1]+'7'
        self.identity('set','wan-mac',new)
        self.assertIn('new value staged',self.identity('status'))
        self.assertEqual((self.port/'address').read_text().strip(),self.mac)
        self.identity('apply','wan-mac')
        self.assertEqual((self.port/'address').read_text().strip(),new)
        self.identity('clear','wan-mac')
        self.assertTrue(self.member.is_dir())
        self.assertEqual((self.port/'address').read_text().strip(),self.port_mac)
        self.assertEqual(self.network.read_bytes(),self.default_network)
        self.assertIn('wan-mac  default',self.identity('status'))

    def test_wan_address_guards(self):
        for value in ('bad',self.mac+"'",self.mac[:-1],'03'+self.mac[2:],'00'+self.mac[2:]):
            self.identity('set','wan-mac',value,False)
        self.identity('set','ap-mac',self.mac)
        self.identity('set','wan-mac',self.mac,False)
        self.identity('clear','ap-mac')
        self.identity('set','wan-mac',self.mac)
        for field in ('ap-mac','lan-mac'):
            self.identity('set',field,self.mac,False)
        (self.net/'lan1/address').write_text(self.mac)
        self.identity('apply','wan-mac',success=False)
        self.assertFalse((self.lab/'events').exists())

    def test_wan_network_guards(self):
        self.identity('set','wan-mac',self.mac)
        for carrier in ('1','','unknown'):
            (self.port/'carrier').write_text(carrier)
            self.identity('apply','wan-mac',success=False)
        (self.port/'carrier').write_text('0')
        for fault in ('wireless-pending','network-pending'):
            self.identity('apply','wan-mac',success=False,fault=fault)
        self.profile.write_text('# busy')
        self.identity('apply','wan-mac',success=False)
        self.profile.write_bytes(self.template)
        self.member.rmdir()
        self.identity('apply','wan-mac',success=False)
        self.member.mkdir()
        self.network.write_text('# external edits\n')
        self.identity('apply','wan-mac',success=False)
        self.assertEqual(self.network.read_text(),'# external edits\n')
        self.assertFalse((self.lab/'events').exists())

    def test_wan_keeps_backup_on_failed_restore(self):
        self.identity('set', 'wan-mac', self.mac)
        failure = self.identity('apply', 'wan-mac', success=False, fault='restore-move')
        saved, = self.store.glob('.network.*/old')
        self.assertIn(str(saved), failure)
        self.assertEqual(saved.read_bytes(), self.default_network)

    def test_wan_failed_apply_and_restore(self):
        self.identity('set','wan-mac',self.mac)
        for fault in ('failure','ignored','signal','enslaved'):
            self.identity('apply','wan-mac',success=False,fault=fault)
            (self.lab/'fault').unlink()
            self.assertEqual(self.network.read_bytes(),self.default_network)
            self.assertTrue(self.member.is_dir())
            self.assertEqual((self.port/'address').read_text().strip(),self.port_mac)
            self.assertIn('wan-mac  staged',self.identity('status'))
        self.identity('apply','wan-mac')
        active = self.network.read_bytes()
        (self.lab/'fault').unlink()
        self.identity('clear','wan-mac',success=False,fault='failure')
        self.assertEqual(self.network.read_bytes(),active)
        self.assertFalse(self.member.exists())
        self.assertIn('wan-mac  active',self.identity('status'))
        (self.port/'address').write_text(self.port_mac)
        self.assertIn('check lan4',self.identity('status'))
        self.identity('clear','wan-mac',success=False)
        self.assertEqual(self.network.read_bytes(),active)

    def test_wan_is_not_a_lan_uplink(self):
        self.identity('set','wan-mac',self.mac)
        self.identity('apply','wan-mac')
        (self.port/'carrier').write_text('1')
        self.ap.update(freq=2412)
        self.assertIn('No LAN link',self.run_ap('on'))
        (self.net/'lan3/carrier').write_text('1')
        self.assertNotIn('No LAN link',self.run_ap('status'))
        self.run_ap('off')
        self.identity('clear','wan-mac',success=False)

    @unittest.skipUnless(shutil.which('hexdump'), 'requires hexdump')
    def test_random_address(self):
        for field in ('ap-mac','wan-mac'):
            self.identity('random',field)
            self.assertRegex(self.identity('get',field),r'^02(:[0-9a-f]{2}){5}$')
            self.identity('clear',field)

    def test_custom_access_point(self):
        name = 'Test lab AP'
        self.identity('set','ssid',name)
        self.identity('set','ap-mac',self.mac)
        self.ap.update(ssid=name,freq=2412)
        self.assertIn('Custom identity', self.run_ap('on --default',False))
        self.assertIn('timed out',self.run_ap('on',False))
        self.assert_stopped()
        self.assertIn('Custom access point',self.run_ap('on',AP_MAC=self.mac))
        data = self.profile.read_text()
        self.assertNotIn('UFiber-AP',data)
        self.assertIn("option ssid '"+name+"'",data)
        self.assertIn("option macaddr '"+self.mac+"'",data)
        self.identity('clear','ap-mac',success=False)
        self.identity('set','lan-mac',self.mac,False)
        self.run_ap('off')
        self.identity('clear','ap-mac')
        self.identity('clear','ssid')
        self.ap['ssid']='UFiber-AP'
        self.assertIn('UFiber-AP is active',self.run_ap('on --default',inputs=self.params[3:]))
        self.run_ap('off')

    def test_custom_wds_name(self):
        self.identity('set','ssid',self.params[0])
        self.assertIn('Invalid upstream',self.run_ap('repeat',False))
        self.assert_stopped()
        self.identity('set','ssid','Lab relay')
        self.ap['ssid']='Lab relay'
        self.assertIn('Four-address station',self.run_ap('repeat'))
        self.run_ap('off')


    def test_board_summary(self):
        (self.lab / 'proc/device-tree').mkdir()
        (self.lab / 'proc/device-tree/model').write_text('UF-WIFI')
        (self.lab / 'proc/meminfo').write_text('MemTotal: 200000 kB\nMemAvailable: 100000 kB\n')
        port = self.net / 'lan3'
        (port / 'carrier').write_text('1')
        (port / 'speed').write_text('1000')
        (port / 'duplex').write_text('full')
        (port / 'statistics').mkdir()
        for field, val in dict(rx_packets=13,tx_packets=6,rx_errors=0,tx_errors=1).items():
            (port / 'statistics' / field).write_text(str(val))
        (self.net / 'lan2/carrier').unlink()
        self.identity('set','label','Local inventory')
        radio = self.lab / 'uf-ap'
        radio.write_text('#!/bin/sh\necho "Wi-Fi $1"\n')
        radio.chmod(0o700)
        script = (image.HERE / 'uf-check').read_text()
        for prefix in ('/sys/', '/proc/'):
            script = script.replace(prefix, str(self.lab) + prefix)
        result = subprocess.run([*self.shell, '-c', script], capture_output=True, check=True,
                                text=True, env={'PATH': str(self.lab)+':'+os.defpath})
        self.assertIn('label  inventory only', result.stdout)
        self.assertNotIn('Local inventory', result.stdout)
        self.assertIn('lan1  no carrier', result.stdout)
        self.assertIn('lan2  carrier unavailable', result.stdout)
        self.assertIn('lan3  1000 Mb/s full duplex  rx packets=13 errors=0  tx packets=6 errors=1', result.stdout)
        self.assertIn('Wi-Fi check\nWi-Fi status', result.stdout)

    def test_wds_and_shutdown(self):
        self.assertIn('Four-address station associated', self.run_ap('repeat'))
        data = self.profile.read_text()
        self.assertEqual(self.profile.stat().st_mode & 0o777, 0o600)
        for item in ("channel '6'", "disabled '0'", "mode 'sta'", "wds '1'",
                     "ssid 'Test network-2.4'", "key 'sample key!9'", "key 'different_test_key'"):
            self.assertIn('option ' + item, data)
        for item in ("encryption 'psk2+ccmp'", "network 'lan'"):
            self.assertEqual(data.count('option ' + item), 2)
        self.assertIn('Client forwarding untested', self.run_ap('status'))
        self.run_ap('on', False)
        self.sta['wpa_state'] = 'DISCONNECTED'
        self.assertIn('not ready', self.run_ap('status', False))
        self.assertEqual(self.profile.read_text(), data)
        self.run_ap('off')
        self.assert_stopped()

    def test_wired_profile(self):
        self.ap['freq'] = 2412
        (self.net / 'lan1/carrier').write_text('1\n')
        out = self.run_ap('on')
        self.assertIn('UFiber-AP is active on br-lan with WPA2-CCMP.', out)
        self.assertIn('type AP', out)
        self.assertNotIn('uplink', self.profile.read_text())
        self.run_ap('off')
        self.assert_stopped()

    def test_recover_disabled_and_healthy(self):
        self.assertIn('disabled', self.run_ap('recover'))
        self.assertFalse((self.lab/'events').exists())
        self.run_ap('repeat')
        (self.lab/'probes').write_text('')
        self.assertIn('Four-address station', self.run_ap('recover'))
        self.assertEqual((self.lab/'probes').read_text(), 'probe\n')
        self.assertEqual((self.lab/'events').read_text(), 'up radio0\n')
        self.run_ap('off')
        self.assert_stopped()

    def test_signal_during_lock_acquisition(self):
        # A signal after mkdir succeeds but before the temporary file is ready.
        inject = 'mkdir() { command mkdir "$@" && kill -TERM "$$"; }\n'
        self.script = self.script.replace('mkdir "$lock"', inject+'mkdir "$lock"')
        self.recovery = self.recovery.replace('mkdir "$lock"', inject+'mkdir "$lock"')
        for mode in ('on', 'recover'):
            self.run_ap(mode, False)
            self.assert_stopped()

    def test_cable_arrives_during_healthy_report(self):
        self.run_ap('repeat')
        self.recovery = self.recovery.replace('echo probe >> "$LAB/probes";',
                                             'echo 1 > "$LAB/sys/class/net/lan3/carrier"; echo probe >> "$LAB/probes";')
        self.assertIn('conflicts', self.run_ap('recover', False))
        self.assert_stopped()

    def test_recover_ap_and_station(self):
        for mode in ('on', 'repeat'):
            self.ap['freq'] = 2412 if mode == 'on' else 2437
            self.run_ap(mode)
            before = self.profile.read_bytes()
            port = 'phy0-ap0' if mode == 'on' else 'phy0-sta0'
            (self.net/'br-lan/brif'/port).rmdir()
            self.assertIn('active', self.run_ap('recover'))
            self.assertEqual((self.lab/'events').read_text().splitlines()[-2:], ['down radio0', 'up radio0'])
            self.assertEqual(self.profile.read_bytes(), before)
            self.run_ap('off')
            self.assert_stopped()

    def test_recover_invalid_profile(self):
        self.run_ap('repeat')
        active = self.profile.read_bytes()
        for invalid in (active+b"    option key 'invalid'\n", active.replace(b'ccmp', b'tkip'),
                        active.rsplit(b"    option key ", 1)[0]+b"    option key\n",
                        active.replace(b"option wds '1'", b"option wds '0'"), active.replace(b'lan', b'wan')):
            self.profile.write_bytes(invalid)
            self.run_ap('recover', False)
            self.assertEqual(self.profile.read_bytes(), invalid)
        self.assertEqual((self.lab/'events').read_text(), 'up radio0\n')

    def test_recover_failure_restores_radio(self):
        for options in (dict(FAULT='failure'), dict(FAULT='signal'), dict(FAULT='link'),
                        dict(CIPHER='TKIP'), dict(FOUR_ADDR='off'), dict(STA_RESULT='{}')):
            (self.net/'lan3/carrier').write_text('0')
            self.run_ap('repeat')
            (self.net/'br-lan/brif/phy0-ap0').rmdir()
            self.assertIn('Restoring', self.run_ap('recover', False, **options))
            self.assert_stopped()

    def test_recover_wds_cable_and_concurrent_edit(self):
        self.run_ap('repeat')
        (self.net/'lan3/carrier').write_text('1')
        self.assertIn('conflicts', self.run_ap('recover', False))
        self.assert_stopped()
        self.ap['freq'] = 2412
        self.run_ap('on')
        (self.net/'br-lan/brif/phy0-ap0').rmdir()
        self.assertIn('changed', self.run_ap('recover', False, FAULT='other'))
        self.assertEqual(self.profile.read_text(), '# foreign\n')

    def test_recover_edit_on_failed_restart(self):
        self.run_ap('repeat')
        (self.net/'br-lan/brif/phy0-sta0').rmdir()
        self.assertIn('changed', self.run_ap('recover', False, FAULT='edit_failure'))
        self.assertEqual(self.profile.read_text(), '# external update\n')
        self.assertEqual((self.lab/'events').read_text().splitlines()[-1], 'down radio0')

    def test_inputs_rejected_before_start(self):
        for i, value in ((0, 'UFiber-AP'), (0, ''), (0, 'x'*33), (0, "in'valid"), (1, '0'), (1, '12'),
                         (1, '1;echo'), (2, 'x'*7), (2, 'x'*64), (2, "key'injection"),
                         (2, self.params[3]), (3, 'short'), (3, 'invalid space')):
            with self.subTest(index=i, length=len(value)):
                values = self.params.copy()
                values[i] = value
                self.run_ap('repeat', False, values)
        self.run_ap('repeat', False, self.params[:2])
        self.assertFalse((self.lab / 'events').exists())
        self.assert_stopped()

    def test_cable_guard(self):
        port = self.net / 'lan4/carrier'
        for value in ('1', '', 'unknown'):
            port.write_text(value)
            self.assertIn('LAN links', self.run_ap('repeat', False))
        self.assertFalse((self.lab / 'events').exists())
        port.write_text('0')
        self.assertIn('LAN link changed', self.run_ap('repeat', False, FAULT='link'))
        self.assert_stopped()

    def test_no_unverified_wds(self):
        for overrides in (dict(freq='2412'), dict(wpa_state='SCANNING'), dict(pairwise_cipher='TKIP'),
                          dict(key_mgmt='NONE'), dict(ssid='Unrelated')):
            result = self.run_ap('repeat', False, STA_RESULT=json.dumps(self.sta | overrides))
            self.assertIn('timed out', result)
            self.assert_stopped()
        for args in (dict(FOUR_ADDR='off'), dict(CIPHER='TKIP'), dict(AP_RESULT='{}')):
            self.assertIn('timed out', self.run_ap('repeat', False, **args))
            self.assert_stopped()

    def test_wired_failure_and_retry(self):
        self.ap['freq'] = 2412
        self.assertIn('AP startup timed out', self.run_ap('on', False, CIPHER='TKIP'))
        self.assert_stopped()
        self.assertIn('No LAN link', self.run_ap('on'))
        self.run_ap('off')
        self.assert_stopped()

    def test_interrupted_activation(self):
        for fault in ('failure', 'signal'):
            self.assertIn('Restoring', self.run_ap('repeat', False, FAULT=fault))
            self.assert_stopped()
        self.assertEqual((self.lab / 'events').read_text().splitlines(), ['up radio0', 'down radio0', 'reload']*2)

    def test_refuse_persistent_or_foreign_profile(self):
        mounts = self.lab / 'proc/mounts'
        mounts.write_text('root / ext4 rw 0 0\n')
        self.run_ap('on', False)
        mounts.write_text('tmpfs / tmpfs rw 0 0\n')
        self.profile.write_bytes(b"config wifi-device 'custom'\n")
        self.run_ap('off', False)
        self.run_ap('repeat', False)
        self.assertEqual(self.profile.read_bytes(), b"config wifi-device 'custom'\n")
        self.assertFalse((self.lab / 'events').exists())


if __name__ == '__main__':
    unittest.main()
