#!/usr/bin/env python3
"""Run one pinned, CPU-only MIPS self-test in the verified RAM session."""
import sys

from guarded import runtime
from monitor import HERE, verify
from serial_test import console, decode
from verify import check

DIGEST = (HERE/'reset.sha256').read_text().split()[0]
TEST = '/usr/bin/uf-reset-test'
SUCCESS = b'UF SIM ONLY: clock-updates=1 mac-updates=2 guards=39 order=35 lane-limit=1000 poll-limit=65535 OK'
INITIALIZED = b'UF INIT SIM ONLY: mode=8 lane=2 clock=verified-in-ram reset=done downstream=verified'


def snapshot(cmd):
    data = decode(cmd('uf-gpon ports'),cmd('uf-gpon status'))
    check(data.get('version') == '11110320','Unexpected controller')
    return (data['rst_done'], data['soft_rst'], data['active_mask'],
            data['link_mask'], data['forced_mask'])


def verify_test(cmd):
    expected = (DIGEST+'  '+TEST).encode()
    lines = cmd('sha256sum '+TEST).splitlines()
    check([l for l in lines if l.endswith(('  '+TEST).encode())] == [expected],
          'Unexpected built-in RAM test')


def run(cmd):
    runtime(cmd)
    verify_test(cmd)
    before = snapshot(cmd)
    result = cmd('uf-gpon test-reset && echo SIM_EXIT_OK')
    after = snapshot(cmd)
    check(before == after, 'Board state changed between readings')
    check(INITIALIZED in result.splitlines() and SUCCESS in result.splitlines()
          and b'SIM_EXIT_OK' in result.splitlines(),
          'RAM simulation failed')
    print(INITIALIZED.decode())
    print(SUCCESS.decode())
    print('Reset bits and switch masks matched before and after the RAM test.')
    print('Simulation complete. No hardware reset requested.')


if __name__ == '__main__':
    try:
        verify()
        with console() as command:
            run(command)
    except (ValueError, OSError) as error:
        sys.exit(str(error))
