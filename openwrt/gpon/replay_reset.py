#!/usr/bin/env python3
"""Run one pinned, CPU-only MIPS self-test in the verified RAM session."""
import gzip
import hashlib
import re
import sys

from guarded import runtime
from monitor import HERE, WORK, verify
from serial_test import console, decode
from verify import check

DIGEST = '080d464332e12db5792a9f296dbd948e8776fd8ecdffcd84239d7e3016d5b27a'
SUCCESS = b'UF SIM ONLY: guards=35 order=35 lane-limit=1000 poll-limit=65535 OK'


def read_test():
    local = WORK/'check-reset-mips'
    binary = (local if local.is_file() else HERE/'check-reset-mips').read_bytes()
    check(hashlib.sha256(binary).hexdigest() == DIGEST, 'Rebuild the pinned test with build_reset.sh.')
    return binary


def stage(cmd, binary):
    check(hashlib.sha256(binary).hexdigest() == DIGEST, 'Unexpected test image')
    mounts = cmd("grep ' /tmp tmpfs ' /proc/mounts")
    check(any(row.split()[1:3] == [b'/tmp',b'tmpfs'] and b'noexec' not in row and
              b'rw' in row.split()[3].split(b',') for row in mounts.splitlines() if len(row.split()) >= 4),
          'Test tmpfs unavailable')
    marker = re.findall(rb'(?m)^(/tmp/ufsim\.[a-zA-Z0-9]{6})$', cmd('mktemp -d /tmp/ufsim.XXXXXX'))
    check(len(marker) == 1, 'Test directory unavailable')
    path = marker[0].decode()+'/test'
    packed = gzip.compress(binary, mtime=0)
    for i in range(0, len(packed), 36):
        line = ''.join('\\0%03o'%v for v in packed[i:i+36])
        cmd("printf '%b' '"+line+"' >> "+path+'.gz')
    for suffix, data in [('.gz', packed), ('', binary)]:
        name = path+suffix
        want = (hashlib.sha256(data).hexdigest()+'  '+name).encode()
        check(want in cmd('sha256sum '+name).splitlines(), 'Transfer verification failed')
        if suffix:
            cmd('gzip -dc '+name+' > '+path)
    return path


def snapshot(cmd):
    data = decode(cmd('uf-gpon ports'),cmd('uf-gpon status'))
    check(data.get('version') == '11110320','Unexpected controller')
    return data['rst_done'], data['soft_rst'], data['link_mask']


def run(cmd, binary):
    runtime(cmd)
    before = snapshot(cmd)
    path = stage(cmd, binary)
    result = cmd('chmod 700 '+path+' && '+path+' && echo SIM_EXIT_OK')
    check(SUCCESS in result.splitlines() and b'SIM_EXIT_OK' in result.splitlines(),
          'RAM simulation failed')
    after = snapshot(cmd)
    print(SUCCESS.decode())
    print('Hardware readings before and after the test (RST_DONE, SOFT_RST, LAN mask)', before, after)
    check(before == after, 'Board state changed between readings')
    print('Simulation complete. No hardware reset requested.')


if __name__ == '__main__':
    try:
        verify()
        blob = read_test()
        with console() as command:
            run(command, blob)
    except (ValueError, OSError) as error:
        sys.exit(str(error))
