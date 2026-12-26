"""Offline coverage for the passive clock and transmitter evidence collector."""
import json
from pathlib import Path
import re
import struct
import tempfile
import unittest
from unittest.mock import Mock, patch
import sys

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from common import GPON

import controls
import check_europa
import replay_reset
from check_init import check_control_mapping, check_lane_controls, call


PIN = (b'mode=0x1f gpio2=1 gpio4=0\ndir2=0 data2=1 dir4=1 data4=0\n'
       b'Digital pin fields only. Electrical polarity and transmitter state unknown.\nUF_PAGE_RC=0\n')
CLOCK = (b'mode=0x1f stop=0 force155=1 value155=0 force_clk=0 value_clk=0\n'
         b'rstb=1 gpon_rstb=1 ana_rstb=1 inf_rstb=0 rx_rstb=0 tx_rstb=0 txdis_sel=1\n'
         b'force125=0 value125=1 force_gmii=1 value_gmii=0 ben_cfg_inv=1\n'
         b'UF_PAGE_RC=0\n')
TX = (b'mode=0x1f txdis_oe=1 txdis_inv=0 txdis_force=2 ben_oe=0 ben_inv=1\n'
      b'txsd_force=3 txsd_inv=1\n'
      b'ben_force_mode=0 ben_force_value=1 txdis_delay=2\n'
      b'ben_sync=1 ben_pdown=0 ben_pdown_inv=1 silent_ini=0\n'
      b'opt_los_force=0 opt_los_value=1 opt_los_inv=0 cdr_los_inv=1\nUF_PAGE_RC=0\n')


class TestControls(unittest.TestCase):
    def test_only_expected_fields(self):
        for name, reply in [('pin-check',PIN), ('clock-check',CLOCK), ('tx-check',TX)]:
            result = controls.page(Mock(return_value=reply), name, 31)
            self.assertNotIn('mode',result)
            for invalid in (b'', reply*2,reply.replace(b'1f',b'08'),reply.replace(b'1f',b'20'),
                            reply.replace(b'=1 ',b'=9 '),reply.replace(b'RC=0',b'RC=1')):
                with self.subTest(name=name), self.assertRaises(ValueError):
                    controls.page(Mock(return_value=invalid),name,31)
        for bad in (PIN.replace(b'dir4',b'dir3'),PIN.replace(b'data4=0',b'data4=1 extra=1')):
            with self.assertRaises(ValueError):
                controls.page(Mock(return_value=bad),'pin-check',31)
        with self.assertRaises(ValueError):
            controls.page(Mock(return_value=TX.replace(b'force=2',b'force=4')),'tx-check',31)
        with self.assertRaises(ValueError):
            controls.page(Mock(return_value=TX.replace(b'force=3',b'force=4')),'tx-check',31)
        cmd = Mock()
        with self.assertRaises(KeyError):
            controls.page(cmd,'write',31)
        cmd.assert_not_called()

    def test_tx_timing_and_override_fields(self):
        for delay in range(8):
            raw = TX.replace(b'delay=2',f'delay={delay}'.encode())
            row = controls.page(Mock(return_value=raw),'tx-check',31)
            self.assertEqual(row['txdis_delay'],delay)
            self.assertEqual((row['ben_force_mode'],row['ben_force_value']),(0,1))
        for bad in (TX.replace(b'delay=2',b'delay=8'), TX.replace(b'mode=0 ',b'mode=2 '),
                    TX.replace(b'opt_los_force=0',b'opt_los_force=2'),
                    TX.replace(b'ben_sync=1',b'ben_sync=2'),
                    TX + b'ben_force_mode=1\n', b'ben_force_value=0\n'+TX,
                    b'\n'.join(TX.splitlines()[:2]+[b'UF_PAGE_RC=0'])):
            with self.assertRaises(ValueError):
                controls.page(Mock(return_value=bad),'tx-check',31)

    def test_describe_controls(self):
        tx = controls.page(Mock(return_value=TX),'tx-check',31)
        data = dict(stable=True, controller=dict(sds0_mode=31), samples=[dict(tx_control=tx)]*3)
        self.assertIn('lane 0 is off',controls.describe(data))
        self.assertIn('match factory startup arguments',controls.describe(data))
        tx.update(ben_force_mode=1, opt_los_force=1, txdis_delay=0)
        summary = controls.describe(data)
        self.assertIn('Burst override selected',summary)
        self.assertIn('Optical loss input is overridden',summary)
        self.assertIn('txdis_delay read 0, factory argument 2',summary)
        self.assertIn('No single baseline',controls.describe(dict(data,stable=False)))
        self.assertIn('No SerDes',controls.describe(dict(data,samples=[{}]*3)))

    @patch('controls.guarded.runtime')
    @patch('controls.serial.verify_service')
    def test_drift_across_transmitter_query(self, service, runtime):
        for key, original, changed in [('clock-check',CLOCK,CLOCK.replace(b'stop=0',b'stop=1')),
                                       ('pin-check',PIN,PIN.replace(b'dir2=0',b'dir2=1'))]:
            responses = iter((original,changed))
            field = 'stop' if key == 'clock-check' else 'dir2'
            with self.assertRaisesRegex(ValueError,field+' changed across the transmitter'):
                controls.capture(lambda q: next(responses) if key in q else self.reply(q),True)

    def reply(self, query):
        if query == 'sha256sum '+replay_reset.TEST:
            return (replay_reset.DIGEST+'  '+replay_reset.TEST+'\n').encode()
        if query.startswith('cat /sys/kernel/debug/clk/'):
            return b'25000000\n'
        if query.startswith('uf-gpon ') and 'UF_PAGE_RC' in query:
            return {'clock-check':CLOCK,'pin-check':PIN,'tx-check':TX}[query.split()[1].rstrip(';')]
        return {
            'uf-gpon ports': b'active=0x2f link=0x04 forced=0x00\n',
            'uf-gpon status': b'version=0x11110320 ready=0 valid=0\nrst_done=0 soft_rst=0\n',
            'uf-gpon init-check; echo UF_INIT_RC=$?': b'sds0_mode=0x1f rst_done=0 soft_rst=0\nUF_INIT_RC=2\n',
        }[query]

    @patch('controls.guarded.runtime')
    @patch('controls.serial.verify_service')
    @patch('controls.time.sleep')
    def test_stable_capture_never_asserts_safety(self, sleep, service, runtime):
        for digital in (False,True):
            cmd = Mock(side_effect=self.reply)
            data = controls.capture(cmd,digital)
            runtime.assert_called_with(cmd)
            service.assert_called_with(cmd)
            self.assertEqual(len(data['samples']),3)
            self.assertTrue(data['stable'])
            self.assertEqual(data['reference_clock'],'unverified')
            self.assertEqual(data['gpon_clock_lock'],'unverified')
            self.assertEqual(data['transmitter_inhibition'],'unverified')
            self.assertEqual('tx_control' in data['samples'][0],digital)
            self.assertEqual('clock_control' in data['samples'][0],digital)
            self.assertEqual(data['samples'][0]['pins']['data2'],1)
            if digital:
                clock = data['samples'][0]['clock_control']
                self.assertEqual([clock[k] for k in ('force125','value125','force_gmii','value_gmii',
                                                       'ben_cfg_inv')], [0,1,1,0,1])
                self.assertEqual(data['samples'][0]['tx_control']['txsd_force'],3)
            if not digital:
                self.assertFalse(any(re.search('tx-check|clock-check',c.args[0]) for c in cmd.call_args_list))

    @patch('controls.guarded.runtime')
    @patch('controls.serial.verify_service')
    def test_previous_boot_cannot_use_new_report_schema(self, service, runtime):
        query = 'sha256sum '+replay_reset.TEST
        row = self.reply(query)
        for output in (b'', b'0'*64+row[64:], row+row):
            cmd = Mock(return_value=output)
            with self.assertRaisesRegex(ValueError, 'RAM test'):
                controls.capture(cmd,True)
            cmd.assert_called_once_with(query)
        for page,reply in (('clock-check',CLOCK),('tx-check',TX)):
            old = b'\n'.join(reply.splitlines()[:-2]+[b'UF_PAGE_RC=0'])
            with self.assertRaises(ValueError):
                controls.page(Mock(return_value=old),page,31)

    def test_stop_before_read_when_unsafe(self):
        cmd = Mock()
        with patch('controls.guarded.runtime',side_effect=ValueError('guard')), self.assertRaises(ValueError):
            controls.capture(cmd,True)
        cmd.assert_not_called()
        with patch('controls.guarded.runtime'), patch('controls.serial.verify_service',side_effect=ValueError()), \
                self.assertRaises(ValueError):
            controls.capture(cmd,True)
        cmd.assert_not_called()
        for field, value in [(b'0x04',b'0x07'),(b'soft_rst=0',b'soft_rst=1'),(b'0x1f',b'0x0c')]:
            bad = Mock(side_effect=lambda q: self.reply(q).replace(field,value))
            with self.assertRaises(ValueError):
                controls.baseline(bad)
        for reply in (b'0\n',b'-1\n',b'100\n100\n',b'4294967296\n',b'no clock\n'):
            with self.assertRaises(ValueError):
                controls.rates(Mock(return_value=reply))

    @patch('controls.guarded.runtime')
    @patch('controls.serial.verify_service')
    @patch('controls.time.sleep')
    def test_unstable_capture_and_changed_reset(self, sleep, service, runtime):
        replies = iter([PIN,PIN.replace(b'data2=1',b'data2=0'),PIN])
        data = controls.capture(lambda q: next(replies) if 'pin-check' in q else self.reply(q),False)
        self.assertFalse(data['stable'])
        with patch('controls.baseline',side_effect=[dict(sds0_mode=31),dict(sds0_mode=8)]), \
                self.assertRaisesRegex(ValueError,'changed'):
            controls.capture(self.reply,True)

    def test_observe_simulation_requires_stable_hardware(self):
        # Even a stable second capture must match the entire first one.
        baseline = dict(stable=True, controller={'sds0_mode':31},
                        samples=[{'force125':1, 'tx_control':{'ben_force_mode':0}}]*3)
        drift = dict(baseline, stable=False)
        for before,after,expected in (
                (drift,baseline,'Skipped'), (baseline,drift,'changed'),
                (baseline,dict(baseline,controller={'sds0_mode':8}),'changed'),
                (baseline,dict(baseline,samples=[{'force125':0}]*3),'changed'),
                (baseline,baseline,None)):
            records = []
            cmd = Mock()
            with patch('controls.capture',side_effect=[before,after]) as sample, \
                    patch('controls.replay_reset.run') as run:
                if expected:
                    with self.assertRaisesRegex(ValueError,expected):
                        controls.observe_simulation(cmd, records.append)
                else:
                    controls.observe_simulation(cmd, records.append)
                self.assertEqual(records, [before,after] if before['stable'] else [before])
                self.assertEqual(run.call_count, int(before['stable']))
                self.assertEqual([entry.args for entry in sample.call_args_list],[(cmd,True)]*len(records))
                cmd.assert_not_called()

    def test_stable_burst_override_stops_before_simulation(self):
        for value in (0,1):
            sample = dict(tx_control=dict(ben_force_mode=1,ben_force_value=value))
            baseline = dict(stable=True, samples=[sample]*3)
            record = Mock()
            with patch('controls.capture',return_value=baseline), patch('controls.replay_reset.run') as run, \
                    self.assertRaisesRegex(ValueError,'Burst override'):
                controls.observe_simulation(Mock(),record)
            record.assert_called_once_with(baseline)
            run.assert_not_called()

    def test_private_report(self):
        with tempfile.TemporaryDirectory() as folder:
            path = Path(controls.save({'samples':[]}, 'a'*64, Path(folder)))
            self.assertEqual(path.stat().st_mode & 0o777,0o600)
            self.assertEqual(json.loads(path.read_text())['samples'],[])
            self.assertEqual(path.suffix, '.json')
            with self.assertRaises(TypeError):
                controls.save({'samples':[1, object()]}, 'b'*64, path.parent)
            with patch('controls.os.link', side_effect=OSError('full')), self.assertRaises(OSError):
                controls.save({'samples':[]}, 'b'*64, path.parent)
            self.assertEqual(list(path.parent.iterdir()), [path])
            path.parent.chmod(0o755)
            with self.assertRaises(ValueError):
                controls.save({}, 'a'*64, path.parent)

    def test_monitor_never_drives_pins(self):
        source = (GPON/'linux.patch').read_text()
        start = source.index('static int uf_tx_gpio_show')
        body = source[start:source.index('\n+}',start)]
        self.assertEqual(body.count('ctrl->bank_read('),4)
        self.assertNotRegex(body,r'bank_write|gpiochip_request|iowrite|set_value|REG_ISR|REG_IMR')
        self.assertIn('BIT(2) | BIT(4)',body)
        self.assertIn('gpiochip_line_is_valid(&ctrl->chip.gc, 2)',body)
        self.assertIn('gpiochip_line_is_valid(&ctrl->chip.gc, 4)',body)

    def test_tx_power_caller(self):
        # Synthetic register allocation for each compiler layout. Include
        # a signed negative low half so a broken HI16/LO16 pair is caught.
        for newer in (False, True):
            data = bytearray(0x8400)
            site, setter, end = (0x84,0xe8,0xc4) if newer else (0x88,0x100,0xcc)
            def put(offset, *values):
                struct.pack_into('>'+str(len(values))+'I', data, offset, *values)
            if newer:
                put(0x38,0x00a08821,0x00c09021)
                put(site+16,0x24020002,0xae200000,0xae400000)
            else:
                put(0x3c,0x00a08021,0x00c08821)
                put(site+16,0x3c140000,0xae000000,0xae200000)
            put(site-4,0x3c180001,0x27188000,0x0300f809,0,0x1040000f if newer else 0x10400010)
            put(end,0x1021,0x03e00008)
            put(setter+4,0x0280f809 if newer else 0x02a0f809)
            put(0x214,0x3c100000,0x00808821,0x26100000,0,0x0200f809)
            lo = {site:b'.text', setter:b'drv_setAsicRegBits',0x21c:b'setReg'}
            hi = {site-4:b'.text', 0x214:b'setReg'}
            def check(table):
                return lambda k,v: self.assertEqual(table.get(k),v)
            def run():
                return check_europa.check_power_path(data,0,0x200,check(lo),check(hi))
            self.assertEqual(run(),0x8000)
            for offset in (site-4,site+4,site+12,site+20,site+24,end,end+4,setter+4,0x224):
                data[offset] ^= 1
                with self.assertRaises(ValueError):
                    run()
                data[offset] ^= 1
            with self.assertRaisesRegex(ValueError, 'disable helper'):
                check_europa.check_disable_helper(data,0x8000,check(lo),check(hi))

    def test_check_lane_references(self):
        mock = bytearray(896)
        expected = [(0x150,0x12f,0x3e8), (0x170,0x130,0x3f0), (0x280,0x14a,0x41b),
                    (0x29c,0x14a,0x41b), (0x2b8,0x14a,0x41c), (0x2d4,0x14a,0x41c),
                    (0x2f0,0x145,0x40d), (0x33c,0x15a,0x44d)]
        for pos,reg,field in expected:
            struct.pack_into('>4I',mock,pos,0x24040000+reg,0x24050000+field,0x27a6002c,call(1024))
        values = {0x160:0xafa0002c,0x16c:0x24180002,0x180:0xafb8002c,0x34c:0xafa0002c}
        for pos in (0x214,0x164,0x184,0x350):
            values[pos] = 0x14400000 | ((-pos//4 - 1) & 0xffff)
        for pos,word in values.items():
            struct.pack_into('>I',mock,pos,word)
        check_lane_controls(mock,0,0x200,1024)
        for pos in [p+4 for p,_,_ in expected] + list(values):
            altered = mock.copy()
            altered[pos+3] ^= 1
            with self.assertRaises(ValueError):
                check_lane_controls(altered,0,0x200,1024)

    def test_check_factory_mapping(self):
        image = bytearray(1024)
        def put(at, *words):
            struct.pack_into('>'+str(len(words))+'I',image,at,*words)
        names = {'gpio_state_set':0,'gpio_mode_set':128,'gpio_databit_set':384}
        put(0x30,0x00803021)
        put(0x4c,0x24040013,0x2405ffff,call(768),0x24070067)
        for entry,offset in ((128,0x3308),(384,0x330c)):
            put(entry+0x68,0x00041142,0x10580016,0x24180002,0x14580017,0x3c12b800)
            put(entry+0xd4,0x08000000 | ((entry+0x80)>>2),0x26520000 | offset)
            put(entry+0x80,0x02402021,call(896))
            put(entry+0x90,0x3210001f,0x8fb80010,0x24020001,0x02021004)
        put(896+0x10,0x8c860000)
        put(896+0x28,0xaca60000)
        check_control_mapping(image,names,768)
        for at in (0x4c,0x58,128+0x74,384+0xd8,384+0x84,896+0x10,896+0x28):
            bad = image.copy()
            bad[at+3] ^= 1
            with self.assertRaises(ValueError):
                check_control_mapping(bad,names,768)


if __name__ == '__main__':
    unittest.main()
