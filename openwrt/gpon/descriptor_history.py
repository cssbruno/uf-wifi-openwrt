"""Decode guest-only OMCI ring observations into the offline descriptor format.

Each four-row group is RX, TX, repeated RX, repeated TX for one MIB step.
No DMA addresses, frames, attribute values or interface identities are logged.
"""
import csv
import io
import json
import re

import omci_history
from omci_descriptors import check_descriptors

AFTER = b'Guest verified 84 RX and 84 TX descriptors for the OMCI inventory.'
PREFIX = (b'omd=', b'ow ', b'od ', b'Guest verified 84 RX')
LAYOUT = dict(posicoes=8, passo=2048, deslocamento=2)
TX = dict(posicoes=16, fila_api=4, poll=1)


def present(output):
    return any(row.startswith(PREFIX) for row in output.splitlines())


def verify(data, crc, epoch=None, queues=None):
    """Cross-check the entire ring traversal with the fixed guest request plan."""
    summary, errors = check_descriptors(data, crc, queues=queues)
    layout = dict(**LAYOUT, leituras=[dict(**LAYOUT, base_confere=True)] * 2)
    if (errors or summary['origem'] != 'simulacao' or summary['amostras'] != 168 or
            data['omcc_gem'] != 427 or data['sid_omcc'] != 64 or not data['estendido'] or
            data['rx'] != layout or data['tx'] != TX or
            (epoch is not None and data['epoch'] != epoch)):
        raise ValueError('Descritores incompatíveis com o cenário virtual')
    samples = data['amostras']
    for step, (expected, request) in enumerate(omci_history.schedule()):
        fmt = request['formato']
        rx_bytes = 48 if fmt == 'basico' else 16 if request['operacao'] in ('get', 'mib_upload_next') else 14
        for attempt in range(2):
            pair = step * 2 + attempt
            for offset, (direction, size, slots) in enumerate((('rx', rx_bytes, 8), ('tx', expected[6], 16))):
                row = samples[2 * pair + offset]
                index = (samples[offset]['indice'] + pair) % slots
                if (row['sentido'] != direction or row['formato'] != fmt or
                        row['indice'] != index or row['bytes_omci'] != size):
                    raise ValueError('Ordem, tamanho ou posição de descritor divergente')
                # The guest returns a fixed set of RX flags. The generic
                # driver comparator masks fields which other NICs may vary.
                if direction == 'rx':
                    control = 0x30000000 | (0x40000000 if index == 7 else 0) | size
                    if row['devolvido'] != [f'{control:08x}', '9ca00000', '10050000']:
                        raise ValueError('Controle RX divergente do dispositivo virtual')
    return summary


def export(output, crc, queues):
    """Expand only a complete block following the checked OMCI session."""
    matrix = omci_history.export(output, crc)
    requests = list(csv.DictReader(io.StringIO(matrix.decode('ascii'))))
    epoch = int(requests[0]['epoch'])
    rows = output.splitlines()
    start = rows.index(omci_history.AFTER) + 1
    if rows.count(AFTER) != 1 or rows.index(AFTER) != start + 86 or [
            i for i, row in enumerate(rows) if row.startswith(PREFIX)] != list(range(start, start + 87)):
        raise ValueError('Bloco de descritores OMCI ausente, duplicado ou deslocado')
    header = f'omd=v1 epoch={epoch} gem=427 sid=64 rx=8/2048/2 checks=2 tx=16/4/1 pairs=84'
    if rows[start] != header.encode() or not re.fullmatch(rb'ow( [0-9a-f]{8}){10}', rows[start + 1]):
        raise ValueError('Sessão, geometria ou controles OMCI inválidos')
    fixed = rows[start + 1].decode('ascii').split()[1:]
    samples = []
    for i, line in enumerate(rows[start + 2:start + 86]):
        if not re.fullmatch(rb'od [0-7] ([0-9]|1[0-5])( [0-9a-f]{8}){4}', line):
            raise ValueError('Linha de descritores OMCI inválida')
        _, rx, tx, rp, rd, tp, td = line.decode('ascii').split()
        for direction, index, posted, returned in (
                ('rx', rx, [rp, *fixed[:2]], [rd, *fixed[2:4]]),
                ('tx', tx, [tp, *fixed[4:7]], [td, *fixed[7:]])):
            # The guest verifies mappings and checksums before publishing
            # the block. Neither the DMA target nor the payload is exported.
            samples.append(dict(sentido=direction, formato=requests[i // 2]['formato'],
                                indice=int(index), bytes_omci=int(returned[0], 16) & 0x3fff,
                                dma_confere=True, fcs_no_buffer=False, integridade_omci=True,
                                publicado=posted, devolvido=returned))
    data = dict(formato='v1', origem='simulacao', crc32=crc, epoch=epoch, omcc_gem=427,
                sid_omcc=64, estendido=True, rx=dict(**LAYOUT, leituras=[dict(**LAYOUT, base_confere=True)] * 2),
                tx=TX, amostras=samples)
    verify(data, crc, epoch, queues)
    return (json.dumps(data, indent=1) + '\n').encode('ascii')
