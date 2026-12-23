"""Check an existing UF-WIFI optical measurement record offline.

The product ranges are from https://dl.ui.com/qsg/UF-WIFI/UF-WIFI_EN.html .
The signal indicator flags RX >= -8 dBm as too strong. No output here can
authorize an optical test, configure a laser, or attest to calibration.
"""
from decimal import Decimal
import re


def quantity(value, *, nonnegative=False):
    """Decimal strings avoid rounding a measurement onto a range boundary."""
    if value is None:
        return None
    if type(value) is not str or not re.fullmatch(r'-?(?:0|[1-9][0-9]{0,2})(?:\.[0-9]{1,3})?', value):
        raise ValueError('Medição inválida')
    number = Decimal(value)
    if nonnegative and number < 0:
        raise ValueError('Magnitude negativa')
    return number


def check_measurements(record, crc):
    keys = {'medicoes', 'crc32', 'origem', 'atenuacao_db', 'medidor_rajadas', 'los', 'rx', 'tx'}
    if (type(record) is not dict or set(record) != keys or record['medicoes'] != 'v1'
            or record['origem'] not in ('simulacao', 'bancada')
            or type(record['crc32']) is not str or not re.fullmatch('[0-9a-f]{8}', record['crc32'])
            or (record['medidor_rajadas'] is not None and type(record['medidor_rajadas']) is not bool)
            or type(record['los']) is not list or len(record['los']) != 3
            or any(x is not None and type(x) is not bool for x in record['los'])):
        raise ValueError('Registro óptico inválido')
    issues = []
    if record['crc32'] != crc:
        issues.append('Medições de outra versão de RAM')
    if quantity(record['atenuacao_db'], nonnegative=True) is None:
        issues.append('Atenuação da bancada sem registro')
    if record['medidor_rajadas'] is not True:
        issues.append('TX · Capacidade de medir rajadas sem confirmação')
    if record['los'] != [False, True, False]:
        issues.append('LOS incompatível com presença, perda e retorno do sinal')
    summary = {'origem': record['origem']}
    for name in ('rx', 'tx'):
        values = record[name]
        fields = {'referencia_dbm', 'incerteza_db', 'onu_dbm', 'tolerancia_db'}
        if type(values) is not dict or set(values) != fields:
            raise ValueError('Campos da medição inválidos')
        reference = quantity(values['referencia_dbm'])
        reported = quantity(values['onu_dbm'])
        uncertainty = quantity(values['incerteza_db'], nonnegative=True)
        tolerance = quantity(values['tolerancia_db'], nonnegative=True)
        prefix = name.upper() + ' · '
        # Always check the external reading, even if the ONU has no telemetry.
        if reference is None or uncertainty is None:
            issues.append(prefix + 'Falta referência independente ou incerteza')
        else:
            low, high = reference - uncertainty, reference + uncertainty
            if name == 'rx' and (low < -28 or high >= -8):
                issues.append(prefix + 'Intervalo alcança o alerta de sinal forte ou fica abaixo da faixa')
            if name == 'tx' and (low < Decimal('1.5') or high > 5):
                issues.append(prefix + 'Intervalo fora da faixa nominal de transmissão')
        if reported is None or tolerance is None:
            issues.append(prefix + 'Falta leitura da ONU ou tolerância documentada')
        elif reference is not None and uncertainty is not None:
            # Conservative comparison for an absolute error limit supplied
            # by the technician. Do not infer a limit from the product range.
            worst = abs(reported - reference) + uncertainty
            summary[name + '_erro_max_db'] = str(worst)
            if worst > tolerance:
                issues.append(prefix + 'Desvio com incerteza excede a tolerância declarada')
    return summary, issues


# Named checkpoints of independent, inhibited observations only. This is a
# record comparator. No polarity, timing limit or hardware action is inferred.
PROTECTION = {
    'partida': (('perfil_conferido',), None),
    'reset': (('perfil_conferido', 'reset', 'perfil_reconferido'), None),
    'erro_i2c': (('erro_i2c',), 'profile'),
    'perda_alimentacao': (('perda_alimentacao',), 'supply'),
}

PROTECTION_DMA = {
    'dma_antes_reset': (('perfil_conferido', 'falha_dma'), 'dma'),
    'dma_apos_reset': (('perfil_conferido', 'reset', 'perfil_reconferido', 'falha_dma'), 'dma'),
    'dma_antes_o2': (('perfil_conferido', 'reset', 'perfil_reconferido',
                      'isolamento_conferido', 'falha_dma'), 'dma'),
}


def check_protection(record, crc, parse_guard):
    """Compare previously collected traces and the controller's first-trip history."""
    keys = {'protecao', 'origem', 'crc32', 'limites_us', 'incerteza_us', 'ensaios'}
    timed = type(record) is dict and record.get('protecao') == 'v3'
    if timed:
        keys.add('controlador')
        if 'gpio' in record:
            keys.add('gpio')
    if (type(record) is not dict or set(record) != keys or record['protecao'] not in ('v1', 'v2', 'v3')
            or record['origem'] not in ('simulacao', 'bancada')
            or type(record['crc32']) is not str or not re.fullmatch('[0-9a-f]{8}', record['crc32'])
            or type(record['ensaios']) is not dict):
        raise ValueError('Registro de proteção inválido')
    scenarios = PROTECTION if record['protecao'] == 'v1' else PROTECTION | PROTECTION_DMA
    if set(record['ensaios']) != set(scenarios):
        raise ValueError('Registro de proteção inválido')
    limits = record['limites_us']
    if type(limits) is not dict or set(limits) != {'estabilizacao_min', 'partida_max', 'desligamento_max'}:
        raise ValueError('Limites de tempo inválidos')

    def duration(value, floor=0):
        if value is not None and (type(value) is not int or not floor <= value < 1 << 63):
            raise ValueError('Tempo inválido')
        return value

    issues = []
    if record['crc32'] != crc:
        issues.append('Proteção de outra versão de RAM')
    uncertainty = duration(record['incerteza_us'])
    if uncertainty is None:
        issues.append('Incerteza dos instantes ausente')
    for label, value in limits.items():
        if duration(value, 0 if not timed and label == 'estabilizacao_min' else 1) is None:
            issues.append('Limite sem registro · ' + label)

    if timed:
        # Keep board limits separate from the actual binding. Never round an
        # electrical maximum up to the next millisecond for the driver.
        settings = record['controlador']
        names = {'estabilizacao_min': 'settle_us', 'partida_max': 'startup_timeout_ms',
                 'desligamento_max': 'shutdown_timeout_us'}
        if type(settings) is not dict or set(settings) != set(names.values()):
            raise ValueError('Temporização do controlador incompleta')
        configured = {}
        for label, field in names.items():
            value = duration(settings[field], 1)
            if value is None:
                issues.append('Temporização sem registro · ' + field)
                continue
            if value > 0xffffffff:
                raise ValueError('Temporização fora de 32 bits')
            bound = limits[label]
            us = configured[label] = value * (1000 if field == 'startup_timeout_ms' else 1)
            if bound is not None and (us < bound if label.endswith('_min') else us > bound):
                issues.append('Configuração fora do limite documentado · ' + field)
        if ('estabilizacao_min' in configured and 'partida_max' in configured
                and configured['estabilizacao_min'] >= configured['partida_max']):
            issues.append('Estabilização sem espaço no prazo de partida')

    gpio = {}
    if 'gpio' in keys:
        raw = record['gpio']
        fields = ('rise_us', 'fall_us', 'poll_us')
        if type(raw) is not dict or set(raw) != set(fields):
            raise ValueError('Temporização GPIO incompleta')
        for field in fields:
            value = duration(raw[field], 1)
            if value is None:
                issues.append('Temporização GPIO sem registro · ' + field)
            elif value > 0xffffffff:
                raise ValueError('Temporização GPIO fora de 32 bits')
            else:
                gpio[field] = value
        for field in ('rise_us', 'fall_us'):
            if field in gpio and gpio.get('poll_us', 0) > gpio[field]:
                issues.append('Intervalo poll_us maior que ' + field)

    results = {}
    for name, (middle, reason) in scenarios.items():
        trial = record['ensaios'][name]
        prefix = name + ' · '
        confirmations = ('mesma_inicializacao', 'retorno_independente', 'inibicao_continua')
        fields = {'guard_antes', 'guard_depois', 'eventos', *confirmations}
        stop = ('inicio_parada', 'desligar', 'corte_observado', 'desligado') if timed else ('desligar', 'desligado')
        order = ('repouso', 'pedir_energia', 'energia_presente', 'inicio_perfil', *middle, *stop)
        if (type(trial) is not dict or set(trial) != fields or type(trial['eventos']) is not list
                or len(trial['eventos']) != len(order)):
            raise ValueError('Ensaio de proteção incompleto')
        for key in confirmations:
            if trial[key] is not None and type(trial[key]) is not bool:
                raise ValueError('Confirmação inválida')
            if trial[key] is not True:
                issues.append(prefix + 'Sem confirmação de ' + key)
        before = parse_guard(trial['guard_antes'])
        after = parse_guard(trial['guard_depois'])
        if before[0] != 'idle':
            issues.append(prefix + 'Proteção fora de repouso no início')
        if after[0] == 'blocked':
            issues.append(prefix + 'Desligamento inconclusivo. Não repetir a partida.')
        elif after[0] != 'idle':
            issues.append(prefix + 'Controlador ainda ativo ao encerrar')
        expected = before[1:] if reason is None else (reason, 0, min(before[3] + 1, 0xffffffff))
        if after[1:] != expected:
            issues.append(prefix + 'Primeira falha, fase ou contador incompatível')
        if 0xffffffff in (before[3], after[3]):
            issues.append(prefix + 'Contador saturado, sem confirmação do número de falhas')

        times = {}
        absent = None
        for step, event in zip(order, trial['eventos']):
            if (type(event) is not dict or set(event) != {'evento', 'us', 'alimentado', 'tx_inibido'}
                    or event['evento'] != step or any(event[k] is not None and type(event[k]) is not bool
                                                      for k in ('alimentado', 'tx_inibido'))):
                raise ValueError('Sequência de proteção inválida')
            times[step] = duration(event['us'])
            if step == 'desligar' and event['alimentado'] is not None:
                absent = not event['alimentado']
            if event['tx_inibido'] is not True:
                issues.append(prefix + step + ' · Inibição de TX sem confirmação')
            on = step not in ('repouso', 'pedir_energia', 'perda_alimentacao', 'corte_observado', 'desligado')
            if name == 'perda_alimentacao' and step in stop:
                on = False
            if event['alimentado'] is not on:
                issues.append(prefix + step + ' · Retorno da alimentação divergente ou ausente')
        result = results[name] = {'eventos': len(order), 'estado_final': after[0]}
        if None in times.values():
            issues.append(prefix + 'Instante sem registro')
            continue
        if uncertainty is None:
            continue
        # Each endpoint can move by the stated uncertainty in either direction.
        margin = 2 * uncertainty
        if any(times[b] - times[a] <= margin for a, b in zip(order, order[1:])):
            issues.append(prefix + 'Ordem temporal invertida ou indefinida com a incerteza')
            continue
        intervals = {
            'partida_max': times[middle[-1]] - times['pedir_energia'] + margin,
            'desligamento_max': times['desligado'] - times[middle[-1] if reason else stop[0]] + margin,
            'estabilizacao_min': times['inicio_perfil'] - times['energia_presente'] - margin,
        }
        result['intervalos_us'] = intervals
        for key, observed in intervals.items():
            bound = limits[key]
            if bound is not None and (observed < bound if key.endswith('_min') else observed > bound):
                issues.append(prefix + 'Fora do limite com incerteza · ' + key)
        if timed:
            # On failure the external trace also includes detection latency.
            # The controller times its own path from entry into the stop.
            cutoff = times['desligado'] - times['inicio_parada'] + margin
            result['parada_controlador_max_us'] = cutoff
            # These intervals cover the observable command and its first
            # feedback. They cannot measure polling jitter or prove a falling
            # edge in the trial that lost power before the command.
            rise = times['energia_presente'] - times['pedir_energia'] + margin
            fall = times['corte_observado'] - times['desligar'] + margin
            result['retorno_energia_us'] = dict(presente_max=rise, ausente_max=fall,
                                               ausente_antes_do_corte=absent)
            for field, observed in (('rise_us', rise), ('fall_us', fall)):
                if field in gpio and observed >= gpio[field]:
                    issues.append(prefix + 'Retorno atingiu o prazo GPIO · ' + field)
            if intervals['estabilizacao_min'] < configured.get('estabilizacao_min', 0):
                issues.append(prefix + 'Perfil iniciado antes de settle_us')
            if 'partida_max' in configured and intervals['partida_max'] >= configured['partida_max']:
                issues.append(prefix + 'Partida atingiu startup_timeout_ms')
            if 'desligamento_max' in configured and cutoff > configured['desligamento_max']:
                issues.append(prefix + 'Parada excedeu shutdown_timeout_us')
    summary = {'origem': record['origem'], 'formato': record['protecao'], 'ensaios': results}
    if timed:
        summary['gpio_informado'] = 'gpio' in keys
    return summary, issues
