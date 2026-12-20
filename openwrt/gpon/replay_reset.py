#!/usr/bin/env python3
"""Run one pinned, CPU-only MIPS self-test in the verified v2 RAM session."""
import gzip
import hashlib
import re
import sys

from board_check import inspect
from monitor import HERE, WORK, verify
from serial_test import console, decode
from verify import check

DIGEST = 'ca9a23abcb84ead17451048f355ed13239d38d87afb02491e28a323e846e345c'
SUCCESS = b'UF SIM ONLY: guards=35 order=35 poll-limit=65535 OK'


def read_test():
    local = WORK/'check-reset-mips'
    binary = (local if local.is_file() else HERE/'check-reset-mips').read_bytes()
    check(hashlib.sha256(binary).hexdigest() == DIGEST, 'Recompile o teste aprovado com build_reset.sh.')
    return binary


def stage(cmd, binary):
    check(hashlib.sha256(binary).hexdigest() == DIGEST, 'Unexpected test image')
    mounts = cmd("grep ' /tmp tmpfs ' /proc/mounts")
    check(any(row.split()[1:3] == [b'/tmp',b'tmpfs'] and b'noexec' not in row and
              b'rw' in row.split()[3].split(b',') for row in mounts.splitlines() if len(row.split()) >= 4),
          'tmpfs de teste indisponível')
    marker = re.findall(rb'(?m)^(/tmp/ufsim\.[a-zA-Z0-9]{6})$', cmd('mktemp -d /tmp/ufsim.XXXXXX'))
    check(len(marker) == 1, 'Área de teste indisponível')
    path = marker[0].decode()+'/test'
    packed = gzip.compress(binary, mtime=0)
    for i in range(0, len(packed), 36):
        line = ''.join('\\0%03o'%v for v in packed[i:i+36])
        cmd("printf '%b' '"+line+"' >> "+path+'.gz')
    for suffix, data in [('.gz', packed), ('', binary)]:
        name = path+suffix
        want = (hashlib.sha256(data).hexdigest()+'  '+name).encode()
        check(want in cmd('sha256sum '+name).splitlines(), 'Transferência não conferida')
        if suffix:
            cmd('gzip -dc '+name+' > '+path)
    return path


def snapshot(cmd):
    data = decode(cmd('uf-gpon ports'),cmd('uf-gpon status'))
    check(data.get('version') == '11110320','Controlador diferente')
    return data['rst_done'], data['soft_rst'], data['link_mask']


def run(cmd, binary):
    inspect(cmd)
    before = snapshot(cmd)
    path = stage(cmd, binary)
    result = cmd('chmod 700 '+path+' && '+path+' && echo SIM_EXIT_OK')
    check(SUCCESS in result.splitlines() and b'SIM_EXIT_OK' in result.splitlines(),
          'Falha no modelo em RAM')
    after = snapshot(cmd)
    print(SUCCESS.decode())
    print('Medições reais (RST_DONE, SOFT_RST, máscara LAN) antes e depois', before, after)
    check(before == after, 'A condição da placa mudou entre as leituras')
    print('Simulação concluída. Nenhuma solicitação de reset físico.')


if __name__ == '__main__':
    try:
        verify()
        blob = read_test()
        with console() as command:
            run(command, blob)
    except (ValueError, OSError) as error:
        sys.exit(str(error))
