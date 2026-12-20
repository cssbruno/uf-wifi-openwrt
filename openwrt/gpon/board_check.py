#!/usr/bin/env python3
"""Check the running monitor's DT and kernel pin ownership, never GPIO levels."""
import hashlib
import re
import sys

from monitor import TREE, read_tree, verify
from serial_test import console
from verify import check

PINS = (0, 1, 2, 3, 4, 8, 9, 40)
INITRD = ('linux,initrd-start', 'linux,initrd-end')


def compare_nodes(expected, live):
    check(set(expected) == set(live), 'Conjunto de nós diferente')
    selected = dict(live['/chosen'])
    extras = set(selected) - set(expected['/chosen'])
    if extras:
        check(extras == set(INITRD) and all(len(selected[k]) == 4 for k in INITRD),
              'Campos inesperados em /chosen')
        start, end = (int.from_bytes(selected.pop(k), 'big') for k in INITRD)
        check(start <= end, 'Intervalo de initrd invertido')
    check(dict(live, **{'/chosen': selected}) == expected, 'Propriedades da placa divergentes')
    return len(extras)


def check_fdt(cmd, tree=TREE):
    # Volatile, bounded copy of the live FDT only. No raw data in output.
    answer = cmd("""hexdump -v -n 16384 -e '16/1 "%02x" "\\n"' /sys/firmware/fdt""", 10)
    rows = [r.strip() for r in answer.splitlines() if re.fullmatch(rb'(?:[0-9a-f]{2}){1,16}', r.strip())]
    blob = bytes.fromhex(b''.join(rows).decode())
    check(40 <= len(blob) <= 16384, 'Tamanho do FDT inesperado')
    digest = hashlib.sha256(blob).hexdigest().encode()
    check(digest+b'  /sys/firmware/fdt' in cmd('sha256sum /sys/firmware/fdt').splitlines(),
          'FDT truncado ou inconsistente')
    reference = tree.read_bytes()
    # This monitor has a single empty reservation terminator.
    check(blob[8:12] == reference[8:12] == (56).to_bytes(4,'big') and
          blob[16:32] == reference[16:32] and blob[40:56] == reference[40:56] == bytes(16),
          'Cabeçalho ou reservas do FDT divergentes')
    live = read_tree(blob)
    return len(live), compare_nodes(read_tree(reference), live)


def check_owners(data):
    owners = {}
    for line in data.splitlines():
        if not line.startswith(b'pin '):
            continue
        m = re.fullmatch(rb'pin (\d+) \(PIN\1\): (.+)', line)
        check(m, 'Resposta de pinctrl inesperada')
        pin = int(m[1])
        check(pin in PINS and pin not in owners, 'Pino inesperado ou duplicado')
        owners[pin] = m[2]
    check(set(owners) == set(PINS), 'Lista incompleta de reservas')
    check(re.fullmatch(rb'GPIO 1800331c\.gpio-controller:\d+', owners[40]),
          'Referência de GPIO do rádio não encontrada')
    for pin in PINS[:-1]:
        check(owners[pin] == b'UNCLAIMED', f'O pino {pin} já tem uma reserva')


def inspect(cmd, tree=TREE):
    count, extra = check_fdt(cmd, tree)
    print(f'{count} nós conferidos. Campos adicionais de initrd em /chosen: {extra}.')
    pinlist = '|'.join(map(str, PINS))
    check_owners(cmd(f"grep -E '^pin ({pinlist}) ' /sys/kernel/debug/pinctrl/*/pinmux-pins"))
    for port in ('b4','b8'):
        result = cmd('cat /proc/device-tree/ethernet-switch@1b000000/i2c@'+port+'/status; echo')
        check(result.splitlines().count(b'disabled\x00') == 1, 'I²C inesperado')
    result = cmd('test ! -e /sys/class/net/pon0 && echo PON_ABSENT')
    check(b'PON_ABSENT' in result.splitlines(), 'Confira a presença de pon0')
    print('I²C desativado na árvore, pon0 ausente. Nenhum consumidor ativo nos pinos 0, 1, 2, 3, 4, 8 e 9 no pinctrl.')
    print('A lista de consumidores não indica tensão, potência nem bloqueio físico do laser.')


if __name__ == '__main__':
    try:
        verify()
        with console() as command:
            inspect(command)
    except (OSError, ValueError) as error:
        sys.exit(str(error))
