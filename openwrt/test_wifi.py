"""Run the Wi-Fi controller against a temporary network and synthetic credentials."""
import json
import os
from pathlib import Path
import stat
import subprocess
import sys
import tempfile
import unittest

import image
from verify import get_initramfs, read_cpio


# Never call the host's network tools. Use real files to exercise the controller's
# rollback, permissions and state across independent shell invocations.
SERVICES = r"""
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
        'call hostapd.phy0-ap0 get_status') echo "$AP_RESULT" ;;
        'call wpa_supplicant bss_info {"iface":"phy0-sta0"}') echo "$STA_RESULT" ;;
        'call network reload') echo reload >> "$LAB/events" ;;
        *) return 1 ;;
    esac
}
wifi() {
    echo "$*" >> "$LAB/events"
    case "$*" in
        'up radio0')
            mkdir "$bridge/phy0-ap0"
            printf 'wpa=2\nwpa_pairwise=%s\n' "$CIPHER" > "$ap_conf"
            cp "$ap_conf" "$ap_conf.prev"
            if grep -q "wifi-iface 'uplink'" "$profile"; then
                mkdir "$bridge/phy0-sta0"
                touch "$sta_conf" "$sta_conf.prev" "$LAB/var/run/hostapd-phy0-ap0.psk"
            fi
            case "$FAULT" in
                link) echo 1 > "$LAB/sys/class/net/lan3/carrier" ;;
                failure) return 1 ;;
                signal) kill -TERM "$$" ;;
            esac
            ;;
        'down radio0')
            rmdir "$bridge/phy0-ap0" "$bridge/phy0-sta0" 2>/dev/null || :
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


def extract_tools(root):
    """Extract only the verified user-mode tools and their libraries for QEMU."""
    _, kernel = image.verified_image()
    files = read_cpio(get_initramfs(kernel))
    (root / 'lib').mkdir()
    for name, (mode, body, _) in files.items():
        path = Path(name)
        if name in ('bin/busybox', 'usr/bin/jsonfilter', 'sbin/uci', 'usr/sbin/wpad'):
            dest = root / path.name
        elif str(path.parent) in ('lib', 'usr/lib') and '.so' in path.name:
            dest = root / 'lib' / path.name
        else:
            continue
        if stat.S_ISLNK(mode):
            target = body.rstrip(b'\0').decode()
            if Path(target).name != target or target in ('.', '..'):
                raise ValueError('Unexpected library path')
            dest.symlink_to(target)
        else:
            dest.write_bytes(body)
            dest.chmod(0o700)
    (root / 'wpa_supplicant').symlink_to('wpad')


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
        script = (image.WIFI / 'uf-ap').read_text()
        for prefix in ('/sys/', '/etc/', '/proc/', '/var/', '/usr/'):
            script = script.replace(prefix, lab.name + prefix)
        # Shorten only the polling limit. No real clock, network or radio is used.
        script = script.replace('wait_seconds=40', 'wait_seconds=2').replace('wait_seconds=15', 'wait_seconds=2')
        self.script = script.replace('mode=${1:-check}', SERVICES + (GUEST if self.qemu else HOST) +
                                     '\nmode=${1:-check}')
        self.assertIn(SERVICES, self.script)

    def run_ap(self, action, success=True, inputs=None, **options):
        env = dict(PATH=os.defpath, PYTHON=sys.executable, LAB=str(self.lab), CIPHER='CCMP', FAULT='',
                   AP_RESULT=json.dumps(self.ap), STA_RESULT=json.dumps(self.sta), FOUR_ADDR='on')
        if self.qemu:
            env.update(QEMU=self.qemu, ROOT=str(self.root))
        env.update(options)
        if inputs is None:
            inputs = self.params if action == 'repeat' else self.params[3:] if action == 'on' else []
        result = subprocess.run([*self.shell, '-c', self.script, 'uf-ap', action],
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
