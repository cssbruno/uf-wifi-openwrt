"""Stock UF-WIFI identity tests using fake /proc, sysfs and Realtek tools."""
import os
from pathlib import Path
import subprocess
import tempfile
import unittest
import sys

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from common import GPON

HERE = GPON
SERIAL = 'TEST00112233'
MAC = '02:00:00:01:02:03'
NEXT_SN = 'LABS00A1B2C3'
NEXT_MAC = '02:00:00:ab:cd:ef'

DRIVER = r"""
fake_diag() {
    case "$*" in
        'gpon get onu-state') cat "$LAB/onu" ;;
        'pon get transceiver rx-power') cat "$LAB/rx" ;;
        'gpon get serialnumber')
            printf 'serial number: %s\n\rRTK.0> command:' "$(cat "$LAB/serial")" ;;
        'gpon set serialnumber '*)
            [ "$#" = 4 ] || return 1
            echo serial >> "$LAB/events"
            [ "$FAULT" != refuse ] || return 1
            [ "$FAULT" = ignored ] || echo "$4" > "$LAB/serial" ;;
        *) return 1 ;;
    esac
}
fake_ip() {
    [ "$#" = 6 ] && [ "$1 $2 $3 $4 $5" = 'link set dev pon0 address' ] || return 1
    echo mac >> "$LAB/events"
    echo "$6" > "$net/pon0/address"
    if [ "$FAULT" = mac ] && [ "$6" != "$BASE_MAC" ]; then return 1; fi
    if [ "$FAULT" = interrupt ] && [ "$6" != "$BASE_MAC" ]; then kill -TERM "$$"; fi
}
"""


class OnuIdentity(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.lab = Path(temp.name)
        self.state = self.lab/'var/run/uf-onu-id'
        self.state.parent.mkdir(parents=True)
        self.serial = self.lab/'serial'
        self.address = self.lab/'sys/class/net/pon0/address'
        self.events = self.lab/'events'
        for path, content in {
            'etc/version': 'v4.0.4.1137-c37.190905.1243\n',
            'proc/version': 'Linux version 3.18.24 (test)\n',
            'proc/mounts': 'tmpfs /var tmpfs rw,nosuid 0 0\n/dev/root / squashfs ro,relatime 0 0\n',
            'proc/modules': 'europa_drv 1\nomcidrv 1\n',
            'sys/class/net/pon0/operstate': 'down\n',
            'sys/class/net/pon0/address': MAC+'\n',
            'sys/class/net/eth0/address': '00:11:22:33:44:55\n',
            'serial': SERIAL+'\n',
            'onu': 'ONU state: Initial State(O1) \n\rRTK.0> command:\n',
            'rx': 'Rx Power: -inf  dBm\n\rRTK.0> command:\n',
        }.items():
            f = self.lab/path
            f.parent.mkdir(exist_ok=True, parents=True)
            f.write_text(content)
        source = (HERE/'onu-id').read_text()
        for prefix in ('/sys/', '/etc/', '/proc/', '/var/'):
            source = source.replace(prefix, str(self.lab)+prefix)
        source = source.replace('/bin/diag', 'fake_diag').replace('/bin/ip', 'fake_ip')
        self.program = self.lab/'onu-id'
        self.program.write_text(DRIVER+source)

    def invoke(self, args, values=(), ok=True, fault=''):
        result = subprocess.run(['bash', self.program, *args.split()], text=True, timeout=5,
                                env=dict(PATH=os.defpath, LAB=str(self.lab), FAULT=fault, BASE_MAC=MAC),
                                input=''.join(s+'\n' for s in values), capture_output=True)
        out = result.stdout + result.stderr
        for value in (SERIAL, MAC, NEXT_SN, NEXT_MAC, *values):
            if len(value) > 5:
                self.assertNotIn(value.lower(), out.lower())
        self.assertEqual(result.returncode == 0, ok, out)
        self.assertFalse(self.state.with_suffix('.lock').exists())
        return out

    def check_values(self, sn=SERIAL, mac=MAC):
        self.assertEqual(self.serial.read_text().strip(), sn)
        self.assertEqual(self.address.read_text().strip(), mac)

    def test_edit_and_restore(self):
        self.assertEqual(self.invoke('status').count('no override'), 2)
        self.invoke('set', ['LABS00a1b2c3', NEXT_MAC.upper()])
        self.check_values(NEXT_SN, NEXT_MAC)
        self.assertEqual(self.state.stat().st_mode & 0o777, 0o600)
        self.assertEqual(self.invoke('status').count('verified'), 2)
        self.invoke('set serial', ['LabSFFFFFFFF'])
        self.check_values('LabSFFFFFFFF', NEXT_MAC)
        self.invoke('set mac', ['00:11:22:33:44:56'])
        self.check_values('LabSFFFFFFFF', '00:11:22:33:44:56')
        self.invoke('restore')
        self.check_values()
        self.assertFalse(self.state.exists())
        self.invoke('restore', ok=False)

    def test_independent_edits(self):
        self.serial.write_text('unavailable\n')
        self.assertIn('serial  unavailable', self.invoke('status'))
        self.invoke('set mac', [NEXT_MAC])
        self.invoke('restore')
        self.assertEqual(self.events.read_text().splitlines(), ['mac', 'mac'])
        self.serial.write_text(SERIAL)
        self.invoke('set serial', [NEXT_SN])
        self.invoke('restore')
        self.check_values()

    def test_reject_bad_inputs_before_writing(self):
        for values in [[], [NEXT_SN], ['', NEXT_MAC], [NEXT_SN+'0', NEXT_MAC],
                       ['BAD!ABCDEF00', NEXT_MAC], ['TEST0123456G', NEXT_MAC],
                       [NEXT_SN, '01:00:00:00:00:01'], [NEXT_SN, '00:00:00:00:00:00'],
                       [NEXT_SN, '00:11:22:33:44:55'], [NEXT_SN, 'ff:ff:ff:ff:ff:ff'],
                       [NEXT_SN, 'invalid; exit 0']]:
            self.invoke('set both', values, ok=False)
        self.invoke('set other', ok=False)
        self.invoke('set both extra', ok=False)
        self.assertFalse(self.events.exists())
        self.assertFalse(self.state.exists())

    def test_require_isolation_and_correct_firmware(self):
        for name, content in [('onu','ONU state: Operation State(O5)\n'), ('onu',''),
                              ('rx','Rx Power: -20.2 dBm\n'), ('rx','missing\n'),
                              ('rx','Rx Power: -inf dBm\n'*2), ('sys/class/net/pon0/operstate','up'),
                              ('proc/mounts','root / ext4 rw\n'), ('etc/version','other'),
                              ('proc/modules','europa_drv 1\n')]:
            path = self.lab/name
            previous = path.read_bytes()
            path.write_text(content)
            self.invoke('set', [NEXT_SN, NEXT_MAC], ok=False)
            path.write_bytes(previous)
        self.assertFalse(self.events.exists())

    def test_reject_drift_and_corrupt_backup(self):
        self.invoke('set', [NEXT_SN, NEXT_MAC])
        self.address.write_text(MAC+'\n')
        self.assertIn('changed externally', self.invoke('status'))
        self.invoke('restore', ok=False)
        self.check_values(NEXT_SN, MAC)
        self.state.write_text('broken\n')
        self.invoke('set serial', [SERIAL], ok=False)
        self.state.unlink()
        self.state.symlink_to(self.serial)
        self.invoke('set serial', [SERIAL], ok=False)
        self.check_values(NEXT_SN, MAC)

    def test_failure_restores_previous_values(self):
        for fault in ('refuse', 'ignored', 'mac', 'interrupt'):
            self.invoke('set', [NEXT_SN, NEXT_MAC], ok=False, fault=fault)
            self.check_values()
            self.assertFalse(self.state.exists())
        self.invoke('set serial', [NEXT_SN])
        record = self.state.read_bytes()
        self.invoke('set', [SERIAL, NEXT_MAC], ok=False, fault='mac')
        self.check_values(NEXT_SN)
        self.assertEqual(self.state.read_bytes(), record)
        self.invoke('restore')
        self.check_values()


if __name__ == '__main__':
    unittest.main()
