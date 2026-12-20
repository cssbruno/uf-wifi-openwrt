#!/usr/bin/env python3
"""Create and remove two unconfigured, down virtual interfaces on the isolated v3."""
import re
import sys

import guarded
from verify import check

STA, AP = 'uftsta0', 'uftap0'


def probe(cmd):
    guarded.runtime(cmd)
    def ok(s):
        return b'PAIR_OK' in cmd(s+' && echo PAIR_OK').splitlines()
    def no_interfaces():
        response=cmd('for f in /sys/class/net/*/phy80211; do if test -e "$f"; then echo ACTIVE; fi; done; echo COMPLETE')
        return b'COMPLETE' in response.splitlines() and b'ACTIVE' not in response.splitlines()
    check(no_interfaces(),'Wi-Fi interfaces already exist')
    for name in (STA,AP):
        check(ok('test ! -e /sys/class/net/'+name),'Interface name in use')
    created=[]
    def down(name):
        value=cmd('cat /sys/class/net/'+name+'/flags')
        flags=re.findall(rb'(?m)^0x([0-9a-fA-F]+)$',value)
        return len(flags)==1 and not (int(flags[0],16)&1)
    try:
        for name,mode in ((STA,'managed'),(AP,'__ap')):
            options=' 4addr on' if name==STA else ''
            prefix='iw phy phy0 interface add '+name+' type '+mode
            four=ok(prefix+options)
            check(four or (name==STA and ok('test ! -e /sys/class/net/'+name) and ok(prefix)),
                  'iw or the driver rejected interface '+name)
            created.append(name)
            check(down(name),'Interface unexpectedly up')
            if name==STA:
                print('Four-address mode accepted',four)
        for name,mode in ((STA,b'managed'),(AP,b'AP')):
            info=cmd("iw dev "+name+" info | grep -E '^[[:space:]]*type '")
            check(b'type '+mode in [line.strip() for line in info.splitlines()] and down(name),
                  'Could not verify the mode of '+name)
        print('Both interfaces coexisted on phy0 with IFF_UP clear.')
    finally:
        failed=[]
        for name in reversed(created):
            if not ok('iw dev '+name+' del'):
                failed.append(name)
        check(not failed and no_interfaces(),'Check the temporary test interfaces')
        check(b'1' in cmd('uci -q get wireless.radio0.disabled').splitlines(),'Radio configuration changed')
        print('Removed test interfaces. Radio disabled.')


if __name__=='__main__':
    try:
        guarded.verify()
        with guarded.serial.console() as run:
            probe(run)
    except (OSError,ValueError) as error:
        sys.exit(str(error))
