"""Exercise the actual reconciliation loop with synthetic sysfs and a private ip shim."""
from pathlib import Path
import subprocess
import tempfile
import unittest


class Vlans(unittest.TestCase):
    def setUp(self):
        lab = tempfile.TemporaryDirectory()
        self.addCleanup(lab.cleanup)
        self.root = Path(lab.name)
        (self.root/'net/pon0').mkdir(parents=True)
        (self.root/'net/pon0/ifindex').write_text('17\n')
        (self.root/'table').touch()
        self.ip = self.root/'ip'
        self.ip.write_text("""#!/bin/sh
set -eu
case "$*" in
  "link add link pon0 name pon0."*)
    name=$6
    vid=${10}
    test "$*" = "link add link pon0 name pon0.$vid type vlan id $vid loose_binding on"
    mkdir "net/$name"
    echo 17 > "net/$name/iflink"
    echo 0x1002 > "net/$name/flags"
    echo "$name | $vid | pon0" >> table ;;
  "link del dev pon0."*)
    test "$4" != pon0.600
    rm "net/$4/iflink" "net/$4/flags"
    rmdir "net/$4"
    sed -i "/^$4 /d" table ;;
  *) exit 1 ;;
esac
""")
        self.ip.chmod(0o700)
        self.script = (Path(__file__).parent/'luci/vlans').read_text()
        self.script = self.script.replace('/sys/class/net','net').replace('/tmp/uf-luci','run')
        self.script = self.script.replace('/proc/net/vlan/config','table').replace('ip link ', './ip link ')
        self.add(600)

    def add(self, vid):
        subprocess.run([self.ip,'link','add','link','pon0','name',f'pon0.{vid}','type','vlan','id',str(vid),
                        'loose_binding','on'],
                       cwd=self.root,check=True)

    def reconcile(self, sample, policy=None):
        if policy is not None:
            (self.root/'run/vlans').write_text(policy+'\n')
        (self.root/'net/pon0/onu_vlans').write_text(sample+'\n')
        subprocess.run(['/bin/sh','-c',self.script,'uf-vlans','once'],cwd=self.root,
                       env=dict(PATH='/usr/bin:/bin'),timeout=3,check=True)
        active = self.root/'run/active'
        return active.read_text().strip() if active.exists() else None

    def test_auto_manual_and_loss(self):
        idle = 'live=0 untagged=0 other=0'
        live = 'live=1 untagged=1 other=1 101=12 303=1 4094=3'
        self.assertEqual(self.reconcile(idle), '600')
        self.assertEqual(self.reconcile(live, 'auto 101 202'), '600 101 202 303 4094')
        self.assertEqual(self.reconcile(live), '600 101 202 303 4094')
        self.assertEqual(self.reconcile(idle), '600 101 202')
        self.assertEqual(self.reconcile(live, 'manual 202'), '600 202')
        self.assertEqual(self.reconcile(idle, 'auto'), '600')
        self.assertEqual(sorted(p.name for p in (self.root/'net').iterdir()), ['pon0','pon0.600'])

    def test_unmanaged_and_busy_devices(self):
        self.add(400)
        live = 'live=1 untagged=0 other=0 400=3 401=1'
        self.assertEqual(self.reconcile(live), '600 400 401')
        (self.root/'net/pon0.401/master').touch()
        self.assertIsNone(self.reconcile(live, 'manual'))
        self.assertTrue((self.root/'net/pon0.400').exists())
        self.assertTrue((self.root/'net/pon0.401').exists())
        (self.root/'net/pon0.401/master').unlink()
        self.assertEqual(self.reconcile(live), '600')
        self.assertTrue((self.root/'net/pon0.400').exists())

    def test_bad_data_cannot_add_or_delete(self):
        self.assertEqual(self.reconcile('live=1 untagged=0 other=0 300=5'), '600 300')
        for token in ('4095=3', '0=1', '1=0', '1=yes', '../1=1', '003=1'):
            self.assertIsNone(self.reconcile('live=1 untagged=0 other=0 '+token))
        self.assertTrue((self.root/'net/pon0.300').exists())


if __name__ == '__main__':
    unittest.main()
