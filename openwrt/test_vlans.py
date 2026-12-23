"""Exercise the actual reconciliation loop with synthetic sysfs and a private ip shim."""
from pathlib import Path
import os
import subprocess
import sys
import tempfile
import unittest


class Vlans(unittest.TestCase):
    shell = ['/bin/sh']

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
    echo $((vid+5000)) > "net/$name/ifindex"
    echo 0x1002 > "net/$name/flags"
    echo "$name | $vid | pon0" >> table ;;
  "link del dev pon0."*)
    test "$4" != pon0.600
    rm "net/$4/iflink" "net/$4/flags" "net/$4/ifindex"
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
        subprocess.run([*self.shell,'-c',self.script,'uf-vlans','once'],cwd=self.root,
                       env=dict(PATH='/usr/bin:/bin'),timeout=3,check=True)
        active = self.root/'run/active'
        return active.read_text().strip() if active.exists() else None

    def test_auto_manual_and_loss(self):
        idle = 'live=0 untagged=0 other=0'
        live = 'live=1 untagged=1 other=1 101=12 303=1 4083=4294967295'
        self.assertEqual(self.reconcile(idle), '600')
        self.assertEqual(self.reconcile(live, 'auto 101 202'), '600 101 202 303 4083')
        self.assertEqual(self.reconcile(live), '600 101 202 303 4083')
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
        for token in ('4084=1', '4094=3', '4095=3', '0=1', '1=0', '1=yes', '../1=1', '003=1',
                      '1=4294967296', '13=1 13=2', '1=1 2=2 3=3 4=4 5=5 6=6 7=1 8=1 9=1'):
            self.assertIsNone(self.reconcile('live=1 untagged=0 other=0 '+token))
        for line in ('live=0 untagged=0 other=0 300=1', 'live=0 untagged=1 other=0',
                     'live=1 untagged=0 other=4294967296', 'live=1 wrong=0 other=0'):
            self.assertIsNone(self.reconcile(line))
        for vid in range(4084, 4095):
            self.assertIsNone(self.reconcile('live=0 untagged=0 other=0', f'manual {vid}'))
            self.assertFalse((self.root/f'net/pon0.{vid}').exists())
        self.assertTrue((self.root/'net/pon0.300').exists())

    def test_replaced_vlan_is_no_longer_owned(self):
        idle = 'live=0 untagged=0 other=0'
        self.assertEqual(self.reconcile(idle), '600')
        self.assertEqual(self.reconcile(idle, 'manual 300 301'), '600 300 301')
        (self.root/'net/pon0.300/ifindex').write_text('888\n')
        self.assertEqual(self.reconcile(idle, 'auto'), '600')
        self.assertTrue((self.root/'net/pon0.300').exists())
        self.assertFalse((self.root/'net/pon0.301').exists())
        self.assertEqual((self.root/'run/managed').read_text().strip(), '')

    def test_malformed_ownership_list_does_not_retire_first_vlan(self):
        idle = 'live=0 untagged=0 other=0'
        self.assertEqual(self.reconcile(idle), '600')
        self.assertEqual(self.reconcile(idle, 'manual 300'), '600 300')
        for bad in ('300:5300 301', '300:5300 600:5600', '300:5300 4084:9084', '300:5300 9:0'):
            (self.root/'run/managed').write_text(bad+'\n')
            self.assertIsNone(self.reconcile(idle, 'auto'))
            self.assertTrue((self.root/'net/pon0.300').exists())


if __name__ == '__main__':
    if '--mips' in sys.argv:
        from mips_tools import extract_tools
        sys.argv.remove('--mips')
        with tempfile.TemporaryDirectory() as root:
            extract_tools(Path(root))
            Vlans.shell = [os.environ['UF_QEMU_MIPS'], '-L', root, Path(root)/'busybox', 'ash']
            unittest.main()
    else:
        unittest.main()
