"""Check sanitized idle readings, copper tests and a recorded return to bank 0.

These comparisons have no console, network or device dependencies.
"""
import re
from verify import LAN_SPEEDS

INSTALLED = '9c457380'
BITS = ('clock_stop', 'override125', 'burst_override')
CONTROLS = ('parada de clock selecionada', 'override de 125 MHz', 'override de rajada')
IDLE = {'perfil': 'matched', 'modo': '0x1f', 'rst_done': 0, 'soft_rst': 0}
PANEL = {'perfil': 'Duas cópias conferidas em RAM', 'via': 'Desligada', 'reset': 'Sem confirmação'}


def fields(obj, keys):
    if type(obj) is not dict or set(obj) != set(keys):
        raise ValueError('Campos inválidos no registro de bancada')


def valid(value, condition):
    if value is not None and not condition:
        raise ValueError('Valor inválido no registro de bancada')


def header(record, names):
    fields(record, ('origem', 'formato', *names))
    if record['origem'] not in ('simulacao', 'bancada') or record['formato'] != 'v1':
        raise ValueError('Origem ou formato inválido')


def hex_code(value, size):
    valid(value, type(value) is str and re.fullmatch(f'[0-9a-f]{{{size}}}', value))


def idle_readings(record, crc, kernel):
    header(record, ('crc32', 'kernel_antes', 'kernel_depois', 'mesma_inicializacao', 'amostras', 'luci'))
    issues = []
    hex_code(record['crc32'], 8)
    if record['crc32'] != crc:
        issues.append('Imagem de RAM diferente ou ausente')
    for name in ('kernel_antes', 'kernel_depois'):
        hex_code(record[name], 64)
        if record[name] != kernel:
            issues.append(f'{name} · Identificador do kernel sem confirmação')
    valid(record['mesma_inicializacao'], type(record['mesma_inicializacao']) is bool)
    if record['mesma_inicializacao'] is not True:
        issues.append('Inicialização comum às três amostras sem confirmação')
    samples = record['amostras']
    if type(samples) is not list or len(samples) != 3:
        raise ValueError('São necessárias três amostras')
    panel = record['luci']
    if panel is not None:
        fields(panel, (*PANEL, 'controles'))
        for value in panel.values():
            valid(value, type(value) is str and 0 < len(value) <= 128)
    else:
        issues.append('LuCI · Falta a leitura independente do painel')
    for i, sample in enumerate(samples, 1):
        fields(sample, (*IDLE, *BITS))
        valid(sample['perfil'], sample['perfil'] in
              ('matched', 'missing', 'invalid', 'mismatch', 'unsupported', 'unavailable'))
        valid(sample['modo'], type(sample['modo']) is str and re.fullmatch('0x[01][0-9a-f]', sample['modo']))
        for key in ('rst_done', 'soft_rst', *BITS):
            v = sample[key]
            valid(v, type(v) is int and v in (0, 1))
        for key, value in sample.items():
            if value is None or value != IDLE.get(key, samples[0][key]):
                issues.append(f'Amostra {i} · {key} ausente ou divergente')
    controls = ', '.join(label for key, label in zip(BITS, CONTROLS) if samples[0][key])
    if panel is not None:
        expected = dict(PANEL, controles=controls or 'Sem parada ou override selecionado')
        for key, value in expected.items():
            if panel[key] != value:
                issues.append(f'LuCI · {key} ausente ou divergente')
    # Never echo the panel text, fingerprints from the input or arbitrary metadata.
    return {'origem': record['origem'], 'amostras': samples, 'luci_informado': panel is not None}, issues


def check_return(record, crc):
    flags = ('inicio_automatico', 'sem_nova_carga', 'perfil_preservado')
    header(record, (*flags, 'antes', 'ram', 'depois'))
    issues = []
    for key in flags:
        valid(record[key], type(record[key]) is bool)
        if record[key] is not True:
            issues.append(f'Retorno · {key} sem confirmação')
    versions = {}
    for phase, expected in (('antes', INSTALLED), ('ram', crc), ('depois', INSTALLED)):
        state = record[phase]
        fields(state, ('crc32', 'perfil_integro', 'modo', 'vlans', 'luci', 'porta', 'respostas'))
        hex_code(state['crc32'], 8)
        versions[phase] = state['crc32']
        if state['crc32'] != expected:
            issues.append(f'{phase} · Versão ausente ou diferente da esperada')
        valid(state['modo'], state['modo'] in ('auto', 'bench'))
        valid(state['porta'], state['porta'] in ('lan1', 'lan2', 'lan3', 'lan4'))
        valid(state['respostas'], type(state['respostas']) is int and 0 <= state['respostas'] <= 3)
        for name in ('perfil_integro', 'luci'):
            valid(state[name], type(state[name]) is bool)
            if state[name] is not True:
                issues.append(f'{phase} · {name} sem confirmação')
        if state['respostas'] != 3:
            issues.append(f'{phase} · Respostas da LAN incompletas')
        vids = state['vlans']
        valid(vids, type(vids) is list and len(vids) <= 17 and
              all(type(v) is int and 1 <= v <= 4083 for v in vids) and len(set(vids)) == len(vids))
        if not vids or 600 not in vids:
            issues.append(f'{phase} · VLAN local 600 sem confirmação')
        for name in ('modo', 'porta'):
            if state[name] is None or state[name] != record['antes'][name]:
                issues.append(f'{phase} · {name} ausente ou diferente da referência')
    if set(record['antes']['vlans'] or ()) != set(record['depois']['vlans'] or ()):
        issues.append('Retorno · A lista de VLANs mudou')
    return {'origem': record['origem'], 'versoes': versions}, issues


def check_lan(record, crc, reports=None):
    """One cable at a time. Compare payload measurements, never raw link counters."""
    header(record, ('crc32', 'limites', 'carga_bytes', 'portas'))
    hex_code(record['crc32'], 8)
    issues = []
    if record['crc32'] != crc:
        issues.append('Matriz LAN de outra imagem ou sem CRC')

    def number(value, low=0, high=(1 << 64) - 1):
        if type(value) is not int or not low <= value <= high:
            raise ValueError('Número inválido na matriz LAN')
        return value

    size = number(record['carga_bytes'], 1)
    limits = record['limites']
    fields(limits, ('min_mbps', 'perda_max_ppm', 'retorno_max_ms'))
    for key, low, high in (('min_mbps', 1, max(LAN_SPEEDS)), ('perda_max_ppm', 0, 1000000),
                           ('retorno_max_ms', 1, (1 << 63) - 1)):
        if limits[key] is None:
            issues.append('Meta LAN sem confirmação · ' + key)
        else:
            number(limits[key], low, high)
    if type(record['portas']) is not list or len(record['portas']) != 4:
        raise ValueError('Informe os quatro conectores')
    ports, sockets = set(), set()
    rows = []
    for source in record['portas']:
        fields(source, ('conector', 'porta', 'phy', 'queda_confirmada', 'retorno_ms',
                        'quadros_fora_da_porta', 'antes', 'depois'))
        socket = number(source['conector'], 1, 4)
        port = source['porta']
        if type(port) is not str or not re.fullmatch('lan[1-4]', port):
            raise ValueError('Porta LAN inválida')
        prefix = f'Conector {socket} · {port} · '
        if port in ports or socket in sockets:
            issues.append(prefix + 'Conector ou porta repetida')
        ports.add(port)
        sockets.add(socket)
        phy = number(source['phy'], 0, 31)
        # verify.check_tree checks the four labels and PHY handles in the pinned DTB.
        if phy != int(port[-1]) - 1:
            issues.append(prefix + 'PHY diferente do indicado pela árvore da placa')
        valid(source['queda_confirmada'], type(source['queda_confirmada']) is bool)
        if source['queda_confirmada'] is not True:
            issues.append(prefix + 'Queda do enlace sem confirmação')
        if number(source['quadros_fora_da_porta']):
            issues.append(prefix + 'Quadro de teste entregue na porta errada')
        elapsed = number(source['retorno_ms'], 1)
        if limits['retorno_max_ms'] is not None and elapsed > limits['retorno_max_ms']:
            issues.append(prefix + 'Retomada acima do limite')
        row = dict(conector=socket, porta=port, phy=phy, retorno_ms=elapsed)
        baseline = None
        for when in ('antes', 'depois'):
            sample = source[when]
            fields(sample, ('velocidade_mbps', 'duplex', 'gmac', 'erros', 'descartes',
                            'pc_para_onu', 'onu_para_pc'))
            label = prefix + when + ' · '
            speed = number(sample['velocidade_mbps'], 1)
            duplex = sample['duplex']
            if duplex not in ('full', 'half') or sample['gmac'] not in ('matched', 'unavailable', 'mismatch', None):
                raise ValueError('Estado da LAN inválido')
            if speed not in LAN_SPEEDS:
                issues.append(label + 'Velocidade não prevista para a placa')
            if baseline is None:
                baseline = (speed, duplex)
                if reports is not None:
                    report = reports.get(port)
                    if not report or baseline != (report['speed_mbps'], report['duplex']):
                        issues.append(label + 'Negociação ausente ou diferente do relatório do monitor')
            elif baseline != (speed, duplex):
                issues.append(label + 'Negociação mudou após a queda')
            if sample['gmac'] != 'matched':
                issues.append(label + 'Anéis do GMAC sem confirmação')
            if number(sample['erros']) + number(sample['descartes']):
                issues.append(label + 'Erro ou descarte nas pontas')
            measured = row[when] = dict(velocidade_mbps=speed, duplex=duplex)
            for direction in ('pc_para_onu', 'onu_para_pc'):
                trace = sample[direction]
                fields(trace, ('enviados', 'recebidos', 'duracao_us'))
                tx = number(trace['enviados'], 1)
                rx = number(trace['recebidos'], 0, tx)
                us = number(trace['duracao_us'], 1)
                path = label + direction + ' · '
                # Bits per microsecond equal Mbit/s. Compare unrounded products.
                if tx * size * 8 > speed * us:
                    issues.append(path + 'Carga acima da capacidade negociada')
                if not rx or (limits['min_mbps'] is not None and rx * size * 8 < limits['min_mbps'] * us):
                    issues.append(path + 'Vazão insuficiente')
                if limits['perda_max_ppm'] is not None and (tx - rx) * 1000000 > tx * limits['perda_max_ppm']:
                    issues.append(path + 'Perda acima da meta')
                measured[direction] = dict(mbps=round(rx * size * 8 / us, 6), perdidos=tx-rx,
                                           perda_ppm=round((tx-rx) * 1000000 / tx, 6))
        rows.append(row)
    return dict(origem=record['origem'], portas=sorted(rows, key=lambda r: r['conector'])), issues
