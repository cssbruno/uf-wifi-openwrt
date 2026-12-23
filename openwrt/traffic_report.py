"""Decode only the measured IP scenario in the isolated Linux guest.

The export contains a small fixed grammar of observations, never the full
console. An unfamiliar line within this grammar invalidates the export.
"""
import hashlib
import re

from bench_records import fields

# Each entry identifies the grant (also the DHCP sequence number on VID
# 600), the measured interface, and the optional withdrawal after traffic.
PATHS = ((1, 'pon0', None), (1, 'pon0.600', None), (1, 'pon0.303', None),
         (2, 'pon0.600', None), (2, 'pon0', None), (3, 'pon0.600', 'signal'),
         (4, 'pon0.600', None), (5, 'pon0.600', 'supply'), (6, 'pon0.600', 'isolation'),
         (7, 'pon0.600', 'watchdog'), (8, 'pon0.600', None))
NS = r'([1-9][0-9]{0,18})'
ECHO = re.compile(r'Guest path (pon0(?:\.600|\.303)?) udp=32/32 bytes=1024 p50_ns=' + NS +
                  ' p95_ns=' + NS + ' tcp=32768 up_ns=' + NS + ' down_ns=' + NS)
PAYLOAD = {'udp': (32, 8 * (64 + 512 + 1280 + 1472)), 'tcp': (16, 16 * 8192)}


def export(output, crc, series):
    # The caller validates every selected line before saving the document.
    lines = [line.decode('ascii') for line in output.splitlines()
             if line.startswith((b'Path ', b'Guest path ', b'Guest binding ', b'wan=', b'Guest WAN ',
                                 b'Guest DHCP ', b'Guest VLAN 600 lost ', b'Lease bound ',
                                 b'Lease renewed ', b'Lease recovered ')) or
             (line.startswith(b'Guest pon0') and b' verified MTU,' in line)]
    return dict(formato='v1', origem='qemu', crc32=crc,
                serie_sha256=hashlib.sha256(series).hexdigest(), leituras=lines)


def timings(line, dev):
    match = ECHO.fullmatch(line)
    if not match or match[1] != dev:
        raise ValueError('Caminho, carga ou retorno de UDP incorreto')
    return tuple(map(int, match.groups()[1:]))


def decode(doc):
    fields(doc, ('formato', 'origem', 'crc32', 'serie_sha256', 'leituras'))
    lines = doc['leituras']
    if (doc['formato'] != 'v1' or doc['origem'] != 'qemu' or
            any(type(doc[k]) is not str or not re.fullmatch(f'[a-f0-9]{{{n}}}', doc[k])
                for k, n in (('crc32', 8), ('serie_sha256', 64))) or
            type(lines) is not list or any(type(s) is not str or not re.fullmatch('[ -~]{1,1024}', s)
                                           for s in lines)):
        raise ValueError('Formato de tráfego do QEMU inválido')
    rows = iter(lines)

    def take(prefix):
        line = next(rows, '')
        if not line.startswith(prefix):
            raise ValueError('Histórico de tráfego incompleto ou fora de ordem')
        return line[len(prefix):]

    def numbers(prefix, pattern):
        match = re.fullmatch(pattern, take(prefix))
        if not match:
            raise ValueError('Medição de tráfego inválida')
        return tuple(map(int, match.groups()))

    def confirm(line):
        if take(line):
            raise ValueError('Dados extras na confirmação do caminho')

    def snapshot(phase):
        return {key: take(f'Path {phase} ') for key in ('onu', 'data', 'ingress')}

    grant = None
    captures = []
    for seq, dev, fault in PATHS:
        if grant != seq:
            binding = take('Guest binding ')
            grant = seq
        dhcp = seq if dev == 'pon0.600' else 0
        sample = dict(dev=dev, dhcp=dhcp, grant=seq, binding=binding, fault=fault)
        if dhcp:
            sample['initial'] = 'wan=' + take('wan=')
            sample['active'] = take('Guest WAN ')
        sample['before'] = snapshot('before')
        sample['index'], sample['ready'] = numbers(
            f'Path ready {dev} dhcp={dhcp} ', r'ifindex=([1-9][0-9]{0,9}) mtu=1500 rejected=1501 ns=' + NS)
        sample['times'] = timings(take(''), dev)
        for protocol, (blocks, size) in PAYLOAD.items():
            sample[protocol], = numbers(f'Path duplex {protocol} blocks={blocks} bytes_each={size} ns=', NS)

        def dns():
            return numbers(f'Path DNS {dev} stamp_ns=',
                           NS + r' source=ok ifindex=([1-9][0-9]{0,9}) management=unreachable')

        sample['dns'] = [dns()]
        sample['after'] = snapshot('after')
        if fault:
            name = 'los' if fault == 'signal' else fault
            sample['start'], sample['closed'] = numbers(f'Path outage {name} start_ns=', NS + ' closed_ns=' + NS)
            label = {'signal': 'LOS', 'supply': 'supply loss', 'isolation': 'isolation loss',
                     'watchdog': 'supervision timeout'}[fault]
            confirm('Guest VLAN 600 lost its route and stopped forwarding on ' + label + '.')
        if dhcp:
            sample['last'] = take('Guest WAN ')
            sample['generation'], = numbers(f'Guest DHCP 600 round={seq} generation=',
                                             r'([1-9][0-9]{0,9}) lease=120 dns=ok cleanup=ok retired=' +
                                             str(int(bool(fault))))
            if seq == 1:
                sample['leases'] = []
                for phase in ('bound', 'renewed', 'recovered'):
                    sample['dns'].append(dns())
                    sample['leases'].append(take(f'Lease {phase} '))
        confirm(f'Guest {dev} verified MTU, routed DNS, route removal and management isolation.')
        captures.append(sample)
    if next(rows, None) is not None:
        raise ValueError('Leituras adicionais de tráfego')
    return captures


def rate(size, duration):
    """Application bytes and monotonic ns to decimal Mbit/s."""
    return round(size * 8000 / duration, 3)


def summarize(samples, causes):
    rows, outages = [], []
    for i, s in enumerate(samples):
        p50, p95, up, down = s['times']
        row = dict(rodada=i+1, interface=s['dev'], ifindex=s['index'], sessao=s['session'],
                   dhcp=s['dhcp'] or None, consultas_dns=len(s['dns']), mtu_ipv4=1500,
                   udp={'enviados': 32, 'ecos': 32, 'perdidos': 0, 'bytes': 1024, 'p50_ns': p50, 'p95_ns': p95},
                   tcp={'bytes_por_sentido': 32768, 'subida_ns': up, 'descida_ns': down,
                        'subida_mbps': rate(32768, up), 'descida_mbps': rate(32768, down)},
                   descritores_tx=s['tx'], quadros_rx=s['rx'], ipv4_df_recusado=1501)
        for proto, (blocks, size) in PAYLOAD.items():
            row[proto + '_duplex'] = dict(blocos_por_sentido=blocks, bytes_por_sentido=size,
                                         duracao_ns=s[proto], mbps_por_sentido=rate(size, s[proto]))
        rows.append(row)
        if s['fault']:
            following = samples[i+1]
            outages.append(dict(motivo=causes[s['fault']], de=i+1, para=i+2,
                                fechamento_ns=s['closed'] - s['start'],
                                retomada_ns=following['ready'] - s['start']))
    n = len(rows)
    return dict(origem='qemu', rodadas=rows, falhas=outages, ecos_udp=32*n,
                consultas_dns=sum(r['consultas_dns'] for r in rows),
                tcp_subida_mbps=rate(n*32768, sum(s['times'][2] for s in samples)),
                tcp_descida_mbps=rate(n*32768, sum(s['times'][3] for s in samples)),
                **{p + '_duplex_mbps_por_sentido': rate(n * size, sum(s[p] for s in samples))
                   for p, (_, size) in PAYLOAD.items()})
