"""Offline checks only. No real console or factory credentials involved."""
import io
import json
import os
import pty
import shutil
import subprocess
import tarfile
import tempfile
import termios
import unittest
from pathlib import Path

from run import HERE, verify_host, read_status
from transfer import Console, frame

class Hybrid(unittest.TestCase):
    def test_package(self):
        data=verify_host()
        forbidden={'dropbear','sshd','login','telnetd','mtd','sysupgrade','flashcp','netifd','udhcpd','passwd.img'}
        with tarfile.open(fileobj=io.BytesIO(data),mode='r:gz') as tar:
            self.assertFalse({Path(p).name for p in tar.getnames()} & forbidden)
            for p in ['isolate','root/sbin/uci','root/bin/ubus','root/sbin/ubusd','root/usr/bin/ucode']:
                elf=tar.extractfile(p).read()
                self.assertEqual(elf[:6],b'\x7fELF\x01\x02')
                self.assertEqual(elf[18:20],b'\0\x08')

    def test_read_status(self):
        data=dict(board='UF-WIFI',mode='stock-gpon-openwrt-ram',uptime_s=12,onu_state='O1',pon0='down',
                  optical_driver=True,omci_driver=True,omci_app=True,irrelevant='do not export')
        self.assertNotIn('irrelevant',read_status(json.dumps(data).encode()))
        for k,v in [('onu_state','bad'),('board','other'),('uptime_s','bad'),('omci_app',42)]:
            with self.subTest(k=k),self.assertRaises(SystemExit):
                read_status(json.dumps({**data,k:v}).encode())

    @unittest.skipUnless(shutil.which('gcc') and os.access('/dev/shm',os.W_OK),'needs gcc and tmpfs')
    def test_tty(self):
        with tempfile.TemporaryDirectory() as build, tempfile.TemporaryDirectory(dir='/dev/shm') as temp:
            binary=Path(build)/'rx'
            subprocess.run(['gcc','-Os','-Wall','-Wextra','-Werror',HERE/'receive.c','-o',binary],check=True)
            for valid in (True,False):
                master,slave=pty.openpty()
                old=termios.tcgetattr(slave)
                target=Path(temp)/'layer.tgz'
                proc=subprocess.Popen([binary],stdin=slave,stdout=slave,cwd=temp)
                try:
                    c=Console(master,io.BytesIO())
                    self.assertIn(b'HY-READY',c.receive(2,b'HY-READY\r\n'))
                    if valid:
                        data=bytes(range(256))*6+b'Q'
                        for i in range(0,len(data),576):
                            packet=frame(data[i:i+576],i)
                            if i==0:
                                os.write(master,packet[:-5]+b'\r')
                                self.assertIn(b'HY-NAK',c.receive(2,b'HY-NAK\r\n'))
                            os.write(master,packet)
                            self.assertIn(b'HY-ACK',c.receive(2,b'HY-ACK\r\n'))
                        os.write(master,b': .\r')
                        self.assertEqual(proc.wait(2),0)
                        self.assertEqual(target.read_bytes(),data)
                    else:
                        os.write(master,b': !!!!\r')
                        self.assertIn(b'HY-NAK',c.receive(2,b'HY-NAK\r\n'))
                        os.write(master,b': .\r')
                        self.assertNotEqual(proc.wait(2),0)
                    self.assertEqual(old,termios.tcgetattr(slave))
                finally:
                    if proc.poll() is None:
                        proc.kill()
                        proc.wait()
                    os.close(slave)
                    os.close(master)
                    target.unlink(missing_ok=True)

if __name__=='__main__':unittest.main()
