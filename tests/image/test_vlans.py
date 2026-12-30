"""Exercise the actual reconciliation loop with synthetic sysfs and a private ip shim."""
from pathlib import Path
import os
import subprocess
import sys
import tempfile
import unittest


sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from common import OPENWRT
class Vlans(unittest.TestCase):
    shell = ['/bin/sh']
    generated = False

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
        self.script = (OPENWRT/'luci/vlans').read_text()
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
        done = subprocess.run([*self.shell,'-c',self.script,'uf-vlans','once'],cwd=self.root,
                              env=dict(PATH='/usr/bin:/bin'),timeout=3)
        active = self.root/'run/active'
        # The recorded diagnostic worker always returned zero. Generated
        # workers propagate reconciliation failure in one-shot mode.
        self.assertEqual(done.returncode, int(self.generated and not active.exists()))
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

    def test_full_grant_with_saved_vlans(self):
        tags = 'live=1 untagged=0 other=0 ' + ' '.join(f'{i}=1' for i in range(101, 118))
        # Manual entries and the boot VLAN keep their places. The last
        # automatic entry may not fit, but it must still be validated.
        self.assertEqual(self.reconcile(tags), '600 ' + ' '.join(map(str, range(101, 117))))
        saved = '201 202 203 204 205 206 207 208'
        self.assertEqual(self.reconcile(tags, 'auto '+saved), '600 '+saved+' 101 102 103 104 105 106 107 108')
        self.assertIsNone(self.reconcile(tags.replace('117=1', '4094=1')))
        self.assertIsNone(self.reconcile(tags.replace('117=1', '108=1')))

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

    def test_refused_reads_keep_the_list(self):
        # The driver answers EBUSY while another process holds RTNL. A
        # missing file fails the same read. The sleep shim ends the refusal.
        from shared import vlan_worker
        base, worker = (OPENWRT/'luci/vlans').read_text(), vlan_worker()
        self.assertEqual(self.reconcile('live=0 untagged=0 other=0'), '600')
        for source, refusals, kept in ((base, 1, False), (worker, 0, True), (worker, 3, True), (worker, 4, False)):
            with self.subTest(generated=source is worker, refusals=refusals):
                self.generated = source is worker
                self.script = source.replace('/sys/class/net', 'net').replace('/tmp/uf-luci', 'run')
                self.script = self.script.replace('/proc/net/vlan/config', 'table').replace('ip link ', './ip link ')
                self.assertEqual(self.reconcile('live=0 untagged=0 other=0', 'auto 101'), '600 101')
                sample = self.root/'net/pon0/onu_vlans'
                sample.rename(self.root/'sample')
                (self.root/'waits').write_text('')
                shim = ('sleep() { echo >> waits; [ "$(grep -c "" waits)" -lt %d ] || '
                        'cp sample net/pon0/onu_vlans; }\n' % refusals)
                if not refusals:
                    (self.root/'sample').rename(sample)
                result = subprocess.run([*self.shell, '-c', shim+self.script, 'uf-vlans', 'once'], cwd=self.root,
                                        env=dict(PATH='/usr/bin:/bin'), timeout=5, stderr=subprocess.DEVNULL)
                self.assertEqual(result.returncode, 0 if kept or source is base else 1)
                self.assertEqual((self.root/'run/active').exists(), kept)
                waits = (self.root/'waits').read_text().count('\n')
                self.assertEqual(waits, 0 if source is base else min(refusals, 3))
                self.assertTrue((self.root/'net/pon0.101').exists())

    def test_once_reports_failure_in_the_generated_workers(self):
        import fiber_bank, shared
        for worker in (shared.vlan_worker(), fiber_bank.overlay()['usr/libexec/uf-vlans'][1].decode()):
            script = worker.replace('/sys/class/net', 'net').replace('/tmp/uf-luci', 'run')
            script = script.replace('/proc/net/vlan/config', 'table').replace('ip link ', './ip link ')
            (self.root/'run').mkdir(exist_ok=True)
            for policy, expected in (('manual', 0), ('manual 4095', 1), ('manual', 0)):
                (self.root/'run/vlans').write_text(policy + '\n')
                result = subprocess.run([*self.shell, '-c', script, 'uf-vlans', 'once'], cwd=self.root,
                                        env=dict(PATH='/usr/bin:/bin'), timeout=5)
                self.assertEqual(result.returncode, expected)
                self.assertEqual((self.root/'run/active').exists(), expected == 0)

    def test_the_link_in_use_stays_on_the_list(self):
        # The internet client brings its VLAN up. Any other link that is up still withdraws the list.
        from shared import vlan_worker
        self.generated = True
        for old, new in (('/sys/class/net', 'net'), ('/tmp/uf-luci', 'run'), ('/tmp/uf-ipoe/', 'client-'),
                         ('/proc/net/vlan/config', 'table'), ('ip link ', './ip link ')):
            self.script = (self.script if old != '/sys/class/net' else vlan_worker()).replace(old, new)
        idle, state = 'live=0 untagged=0 other=0', self.root/'client-state'
        self.assertEqual(self.reconcile(idle), '600')
        for vid, policy in ((600, 'manual'), (303, 'manual 303')):
            listed = policy.replace('manual', '600')
            self.assertEqual(self.reconcile(idle, policy), listed)
            (self.root/f'net/pon0.{vid}/flags').write_text('0x1003\n')
            self.assertIsNone(self.reconcile(idle))
            state.write_text(f'ipoe=v1 generation=3 vid={vid} index={vid+5000} mode=watch phase=active\n')
            self.assertEqual(self.reconcile(idle), listed)
            state.write_text(f'ipoe=v1 generation=3 vid={vid} index=9 mode=watch phase=active\n')
            self.assertIsNone(self.reconcile(idle))
            (self.root/f'net/pon0.{vid}/flags').write_text('0x1002\n')
            state.unlink()

    def test_priorities(self):
        """The fiber image gives each VLAN device its priority once, and again when it changes."""
        import fiber_bank
        self.script = fiber_bank.overlay()['usr/libexec/uf-vlans'][1].decode()
        for old, new in (('/sys/class/net', 'net'), ('/tmp/uf-luci', 'run'), ('/usr/libexec/uf-priority', './give'),
                         ('/proc/net/vlan/config', 'table'), ('ip link ', './ip link ')):
            self.assertIn(old, self.script)
            self.script = self.script.replace(old, new)
        (self.root/'give').write_text('#!/bin/sh\necho "$@" >> given\n')
        (self.root/'give').chmod(0o700)
        steps = ('auto', 'auto 101 1010 600\n101:5 1010:0 600:2', None, 'auto 101 1010 600\n101:3 1010:0 600:2',
                 'auto 101 1010\n101:3 1010:6', 'manual 1010\n1010:6', 'manual 101 1010\n101:0 1010:6')
        (self.root/'run').mkdir()
        (self.root/'net/pon0/onu_vlans').write_text('live=0 untagged=0 other=0\n')
        for number, step in enumerate(steps):
            if step:
                (self.root/f'step{number}').write_text(step+'\n')
        # One run of the service, so that it remembers. A step takes the place of each wait.
        clock = """n=0
sleep() { echo "$(cat run/active 2>&1)" >> seen; n=$((n+1)); [ $n -lt %d ] || exit 0; next; }
next() { [ ! -e step$n ] || cp step$n run/vlans; echo "$n:" >> given; }
next
""" % len(steps)
        subprocess.run([*self.shell, '-c', clock+self.script, 'uf-vlans'], cwd=self.root,
                       env=dict(PATH='/usr/bin:/bin'), timeout=10, check=True)
        self.assertEqual([line.strip() for line in (self.root/'seen').read_text().splitlines()],
                         ['600', *['600 101 1010']*4, '600 1010', '600 101 1010'])
        given = {}
        for line in (self.root/'given').read_text().splitlines():
            if line.endswith(':'):
                step = given.setdefault(int(line[:-1]), [])
            else:
                step.append(line)
        self.assertEqual(given, {0: [], 1: ['pon0.600 2', 'pon0.101 5'], 2: [], 3: ['pon0.101 3'],
                                 4: ['pon0.600 0', 'pon0.1010 6'], 5: [], 6: []})

    def test_bad_data_cannot_add_or_delete(self):
        self.assertEqual(self.reconcile('live=1 untagged=0 other=0 300=5'), '600 300')
        for token in ('4084=1', '4094=3', '4095=3', '0=1', '1=0', '1=yes', '../1=1', '003=1',
                      '1=4294967296', '13=1 13=2', ' '.join(f'{i}=1' for i in range(1, 19))):
            self.assertIsNone(self.reconcile('live=1 untagged=0 other=0 '+token))
            self.assertFalse((self.root/'net/pon0.13').exists())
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
