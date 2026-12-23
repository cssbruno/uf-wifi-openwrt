"""Compare sanitized GMAC descriptor words with the UF-WIFI RAM driver.

All words are CPU-native. The address, SDU and optical identity are excluded.
No signal from this module is used to configure a controller.
"""
from bench_records import fields, header, hex_code


def integer(value, high, low=0):
    if type(value) is not int or not low <= value <= high:
        raise ValueError('Valor numérico inválido no registro do GMAC')


def flag(value, expected, label, issues):
    if value is not None and type(value) is not bool:
        raise ValueError('Estado de descritor inválido')
    if value is not expected:
        issues.append(label)


def words(raw, count):
    if type(raw) is not list or len(raw) != count:
        raise ValueError('Quantidade incorreta de palavras de controle')
    for word in raw:
        hex_code(word, 8)
    if None in raw:
        return None
    return [int(word, 16) for word in raw]


def rx_errors(done, length, sid, end):
    """Mirror uf_gmac_rx_done, EOR in uf_omcc_poll and uf_gmac_mgmt_rx_size."""
    control, tag, route = done
    errors = []
    if control & 0x80000000:
        errors.append('OWN continua com o GMAC')
    if control & 0x40000000 != end:
        errors.append('Fim do anel RX divergente')
    if control & 0x39200000 != 0x30000000:
        errors.append('Fragmentação ou erro de recepção')
    if control & 0x3fff != length:
        errors.append('Comprimento recebido diferente da mensagem OMCI')
    if (tag & 0xffe10000) != (0x80000000 | (229 << 21)):
        errors.append('Motivo de entrega ou etiqueta RX incompatível')
    if (route >> 16) & 15 != 5:
        errors.append('Origem diferente da porta PON 5')
    if (route >> 22) & 127 != sid:
        errors.append('SID de recepção diferente do OMCC')
    return errors


def tx_expected(length, sid, end):
    # uf_gmac_tx_plan_size and uf_gmac_pon_tx_returned for management.
    return [0x38800000 | length | end, 0x80200000, 0x00b00000 | sid, 0]


def check_descriptors(record, crc, binding=None, queues=None):
    header(record, ('crc32', 'epoch', 'omcc_gem', 'sid_omcc', 'estendido', 'rx', 'tx', 'amostras'))
    hex_code(record['crc32'], 8)
    integer(record['epoch'], (1 << 64) - 1, 1)
    integer(record['omcc_gem'], 4095)
    sid = record['sid_omcc']
    integer(sid, 127)
    if type(record['estendido']) is not bool or type(record['amostras']) is not list:
        raise ValueError('Formato de gerenciamento inválido')
    issues = []
    if record['crc32'] != crc:
        issues.append('GMAC · Imagem de RAM diferente ou ausente')
    if binding:
        session, service = binding
        if session['epoch'] != record['epoch'] or service['omcc_gem'] != record['omcc_gem']:
            issues.append('GMAC · Sessão ou GEM de gerenciamento divergente do vínculo')
        if service['omci'] == 'estendido' and not record['estendido']:
            issues.append('GMAC · O vínculo exige o formato estendido')
    if queues and (queues['sid_omcc'] != sid or queues['origem'] != record['origem']):
        issues.append('GMAC · SID de gerenciamento ou origem divergente das filas')

    rx, tx = record['rx'], record['tx']
    shape = ('posicoes', 'passo', 'deslocamento')
    fields(rx, (*shape, 'leituras'))
    fields(tx, ('posicoes', 'fila_api', 'poll'))
    for name in shape:
        integer(rx[name], 0xffffffff)
    for name in tx:
        integer(tx[name], 0xffffffff)
    for ring, minimum, label in ((rx, 8, 'RX'), (tx, 16, 'TX')):
        count = ring['posicoes']
        if not minimum <= count <= 2048 or count & (count - 1):
            issues.append(f'GMAC · Quantidade de posições incompatível em {label}')
    capacity = rx['passo'] - rx['deslocamento']
    if rx['passo'] > 4095 or rx['passo'] % 4 or capacity < (1980 if record['estendido'] else 48):
        issues.append('GMAC · Passo ou espaço útil do anel RX incompatível')
    if tx['fila_api'] != 4 or tx['poll'] != 1:
        issues.append('GMAC · Fila de gerenciamento ou comando TX divergente')
    if type(rx['leituras']) is not list:
        raise ValueError('Leituras do anel RX inválidas')
    if len(rx['leituras']) != 2:
        issues.append('GMAC · São necessárias duas leituras consecutivas da mesma configuração RX')
    for i, row in enumerate(rx['leituras'], 1):
        fields(row, (*shape, 'base_confere'))
        flag(row['base_confere'], True, f'RX · Leitura {i} · Base sem confirmação', issues)
        for name in shape:
            if row[name] is not None:
                integer(row[name], 0xffffffff)
            if row[name] != rx[name]:
                issues.append(f'RX · Leitura {i} · {name} ausente ou divergente')

    counts = {d: {'basico': 0, 'estendido': 0} for d in ('rx', 'tx')}
    for i, row in enumerate(record['amostras'], 1):
        fields(row, ('sentido', 'formato', 'indice', 'bytes_omci', 'dma_confere',
                     'fcs_no_buffer', 'integridade_omci', 'publicado', 'devolvido'))
        direction, fmt = row['sentido'], row['formato']
        if direction not in ('rx', 'tx') or fmt not in ('basico', 'estendido'):
            raise ValueError('Sentido ou formato inválido')
        counts[direction][fmt] += 1
        label = f'GMAC · Amostra {i} · {direction.upper()} · '
        index, size = row['indice'], row['bytes_omci']
        integer(index, 0xffffffff)
        integer(size, 65535)
        total = record[direction]['posicoes']
        if index >= total:
            issues.append(label + 'Posição fora do anel')
        end = 0x40000000 if index == total - 1 else 0
        if (fmt == 'basico' and size != 48 or
                fmt == 'estendido' and (not record['estendido'] or not 14 <= size <= 1980)):
            issues.append(label + 'Comprimento ou formato OMCI incompatível')
        flag(row['dma_confere'], True, label + 'Mapeamento DMA sem confirmação', issues)
        flag(row['fcs_no_buffer'], False, label + 'Ausência de FCS Ethernet sem confirmação', issues)
        flag(row['integridade_omci'], True, label + 'Integridade OMCI sem confirmação', issues)
        width = 3 if direction == 'rx' else 4
        posted, returned = (words(row[k], width) for k in ('publicado', 'devolvido'))
        if direction == 'rx':
            expected = [0x80000000 | end | rx['passo'], 0, 0]
            if size > capacity:
                issues.append(label + 'Mensagem maior que o espaço útil de RX')
            if returned is not None:
                issues.extend(label + error for error in rx_errors(returned, size, sid, end))
        else:
            expected = tx_expected(size, sid, end)
            if returned is not None and returned != expected:
                issues.append(label + 'Controle, comprimento ou rota TX alterados na devolução')
            expected[0] |= 0x80000000
        if returned is None:
            issues.append(label + 'Devolução incompleta')
        if posted != expected:
            issues.append(label + 'Publicação incompleta ou diferente da prevista')
    for direction, totals in counts.items():
        for fmt, count in totals.items():
            if not count and (fmt == 'basico' or record['estendido']):
                issues.append(f'GMAC · Falta amostra do formato {fmt} em {direction.upper()}')
    return dict(origem=record['origem'], amostras=len(record['amostras']), por_sentido=counts,
                leituras_rx=len(rx['leituras']), vinculo_incluido=binding is not None,
                filas_incluidas=queues is not None), issues
