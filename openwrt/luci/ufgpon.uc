// LuCI controller. No shell, user-selected path, arbitrary UCI or remote ubus.
const fs = require('fs');
const pon = '/sys/class/net/pon0/';
const secret = '/tmp/uf-luci/slid';
const settings = '/tmp/uf-luci/vlans';
const busy = 'A via GPON não está disponível para edição. Confira o estado do driver.';
function read(name) {
    return trim(fs.readfile(pon + name) ?? '');
}
function write(name, value) {
    return fs.writefile(pon + name, value) == length(value);
}
function optical_profile() {
    let sample = match(read('onu_optics'), /^europa_v1 state=([a-z]+) calibration=unverified$/);
    switch (sample ? sample[1] : '') {
    case 'matched': return 'Duas cópias conferidas em RAM';
    case 'missing': return 'Cópia ausente';
    case 'invalid': return 'Falha de integridade';
    case 'mismatch': return 'Cópias divergentes';
    case 'unsupported': return 'Formato incompatível';
    default: return 'Leitura indisponível';
    }
}
// A recorded trip can belong to an earlier attempt in the same boot.
// Display only the driver's closed set of codes, never the raw line.
function guard() {
    let unknown = { state: 'Sem leitura', last: 'Sem leitura' };
    let x = match(read('onu_guard'), /^guard=(idle|prepared|running|blocked) last=([a-z]+) phase=([0-7]) trips=(0|[1-9][0-9]{0,9})$/);
    if (!x || +x[4] > 4294967295 || (x[2] == 'none') != (x[4] == '0') ||
        (x[2] == 'none' && (x[3] != '0' || x[1] == 'blocked')) ||
        (x[2] == 'shutdown' && x[1] != 'blocked'))
        return unknown;
    let states = {
        idle: 'Sem supervisão ativa', prepared: 'Aguardando partida',
        running: 'Supervisão ativa', blocked: 'Reinício bloqueado · Desligamento sem confirmação'
    };
    let reasons = {
        timeout: 'Prazo de partida esgotado', supply: 'Alimentação do transceptor',
        activation: 'Prazo de ativação TO1 esgotado', irq: 'Interrupção GPON',
        watchdog: 'Prazo de supervisão esgotado',
        inhibit: 'Bloqueio de TX', profile: 'Transferência do perfil óptico',
        lane: 'Preparação da via', qualify: 'Condições da via', signal: 'Alarme óptico',
        frame: 'Contador de quadros', isolation: 'Isolamento do switch',
        dma: 'Recepção DMA', omcc: 'Canal OMCC', data: 'Serviço de dados',
        shutdown: 'Desligamento do transceptor'
    };
    if (x[2] == 'none')
        return { state: states[x[1]], last: 'Nenhuma registrada' };
    if (index(keys(reasons), x[2]) < 0)
        return unknown;
    let phase = x[3] == '0' ? 'fora da sessão' : 'O' + x[3];
    return { state: states[x[1]], last: reasons[x[2]] + ' · ' + phase + ' · Total ' + x[4] };
}
// Show a coherent digital snapshot only. Never infer optical power or
// registration from the MAC state, overrides or the software TX flag.
function preflight(raw) {
    let unknown = { lane: 'Sem leitura', reset: 'Sem leitura', controls: 'Sem leitura' };
    let s = match(raw, /^rtl9607c-onu-v1 serial=(configured|unset) mac=(configured|random) mode=(0x[01][0-9a-f]) rst_done=([01]) soft_rst=([01]) driver_tx=(disabled|enabled) registration=(unsupported|managed)$/);
    if (!s)
        return unknown;
    let rows = split(read('onu_preflight'), '\n');
    let lane = s[3] == '0x1f' ? 'off' : s[3] == '0x08' ? 'gpon' : 'other';
    let reset = s[5] == '1' ? 'asserted' : s[4] == '1' ? 'complete' : 'unconfirmed';
    if (length(rows) != 4 ||
        rows[0] != sprintf('serial=%s mac=%s lane=%s mode=%s reset=%s', s[1], s[2], lane, s[3], reset) ||
        rows[3] != sprintf('clock_lock=unverified physical_tx=unknown driver_tx=%s registration=%s', s[6], s[7]))
        return unknown;
    let digi = match(rows[1], /^clock_stop=([01]) override125=([01]) burst_override=([01])$/);
    let expected = lane != 'other' && reset != 'asserted';
    if ((expected && !digi) || (!expected && rows[1] != 'digital_controls=unavailable'))
        return unknown;
    let sampled = expected && lane == 'gpon' && reset == 'complete' && digi[1] == '0';
    if (sampled ? !match(rows[2], /^controller_state_code=([0-9]|1[0-5])$/) :
        rows[2] != 'controller_state_code=unavailable')
        return unknown;
    let overrides = [];
    if (digi) {
        if (digi[1] == '1') push(overrides, 'parada de clock selecionada');
        if (digi[2] == '1') push(overrides, 'override de 125 MHz');
        if (digi[3] == '1') push(overrides, 'override de rajada');
    }
    return {
        lane: lane == 'off' ? 'Desligada' : lane == 'gpon' ? 'Modo GPON selecionado' : 'Outro modo',
        reset: reset == 'asserted' ? 'Em reset' : reset == 'complete' ? 'Concluído' : 'Sem confirmação',
        controls: !digi ? 'Indisponíveis' : length(overrides) ? join(', ', overrides) : 'Sem parada ou override selecionado'
    };
}
function customer_vid(id) {
    return match(id, /^[1-9][0-9]{0,3}$/) && +id <= 4083;
}
function vlan_list(ids, limit) {
    let seen = [];
    if (length(ids) > limit) return false;
    for (let id in ids) {
        if (!customer_vid(id) || index(seen, id) >= 0) return false;
        push(seen, id);
    }
    return true;
}
function observed_vlans(sample) {
    if (sample == 'live=0 untagged=0 other=0')
        return 'Aguardando serviço GPON';
    let x = match(sample, /^live=1 untagged=(0|[1-9][0-9]{0,9}) other=(0|[1-9][0-9]{0,9})(( [1-9][0-9]{0,3}=[1-9][0-9]{0,9}){0,8})$/);
    if (!x || +x[1] > 4294967295 || +x[2] > 4294967295)
        return 'Sem leitura';
    if (!x[3]) return 'Sem VLAN identificada';
    let ids = [], tags = [];
    for (let item in split(trim(x[3]), ' ')) {
        let pair = split(item, '=');
        if (+pair[1] > 4294967295) return 'Sem leitura';
        push(ids, pair[0]);
        push(tags, pair[0] + ' (' + pair[1] + ')');
    }
    return vlan_list(ids, 8) ? join(', ', tags) : 'Sem leitura';
}
// Only display a stable, complete grant from the same active generation.
function binding(line, extended) {
    let x = match(line, /^binding=v1 epoch=([1-9][0-9]{0,19}) revision=([1-9][0-9]{0,9}) generation=([1-9][0-9]{0,9}) estado=5 onu_id=([0-9]{1,3}) omcc_gem=([0-9]{1,4}) alloc_id=([0-9]{1,4}) tcont=([0-9]{1,5}) gem=([0-9]{1,4}) fila_us=([0-9]{1,5}) fila_ds=([0-9]{1,5}) omci=(basico|estendido) criptografado=([01?]) sem_tag=([01]) vlans=([-0-9,]{1,84})$/);
    if (!x || (length(x[1]) == 20 && x[1] > '18446744073709551615') ||
        +x[2] > 4294967295 || +x[3] > 4294967295 || +x[4] > 253 ||
        +x[5] > 4095 || +x[6] > 4095 || +x[7] > 65535 || +x[8] > 4095 ||
        +x[9] > 65535 || +x[10] > 65535 || +x[5] == +x[8] ||
        (+x[6] < 256 && +x[6] != +x[4]) || (!extended && x[11] == 'estendido'))
        return null;
    for (let i = 4; i <= 10; i++)
        if (match(x[i], /^0[0-9]/)) return null;
    let vids = x[14] == '-' ? [] : split(x[14], ',');
    if (length(vids) > 17 || (!length(vids) && !+x[13])) return null;
    let last = 0;
    for (let v in vids) {
        if (!customer_vid(v) || +v <= last) return null;
        last = +v;
    }
    if (+x[13]) push(vids, 'sem tag');
    return {
        ids: 'ONU-ID ' + x[4] + ' · GEM de gerência ' + x[5] + ' · GEM de dados ' + x[8],
        path: 'T-CONT ' + x[7] + ' · Alloc-ID ' + x[6],
        queues: 'Envio ' + x[9] + ' · Recepção ' + x[10],
        format: x[11] == 'estendido' ? 'OMCI estendido' : 'OMCI básico',
        generation: +x[3], wan600: index(vids, '600') >= 0,
        encryption: x[12] == '?' ? 'Sem confirmação' : +x[12] ? 'Ativa' : 'Inativa',
        vlans: join(', ', vids)
    };
}
// The controller reports its own service state, never optical power or
// registration at the far end. Reject torn snapshots and unknown text.
function service(raw) {
    let unknown = { omcc: 'Sem leitura', queues: 'Sem leitura', data: 'Sem leitura' };
    let before = read('onu_binding');
    let line = read('onu_service');
    if (line == 'service=detached' && match(raw, / driver_tx=disabled registration=unsupported$/))
        return { omcc: 'Sem controlador associado', queues: 'Inativas', data: 'Sem serviço' };
    let x = match(line, /^service=(configured|waiting|fault) phase=([0-7]) omcc=([01]) ext=([01]) sync=(0|[1-9][0-9]{0,2}) rx=([0-8]) tx=([0-8]) tcont=([01]) gem=([01]) iw=([01]) lock=([01]) live=([01])$/);
    if (!x || +x[5] > 255 || !match(raw, / driver_tx=(enabled|disabled) registration=managed$/))
        return unknown;
    let ready = x[1] == 'configured', live = x[12] == '1';
    if (ready != (x[3] == '1') || (ready && x[2] != '5') ||
        (!ready && (+x[4] || +x[5] || +x[8] || +x[9] || +x[10] || +x[11])) ||
        (live != !!match(raw, / driver_tx=enabled /)) || (+x[10] && !+x[9]) ||
        (live && (!ready || !+x[8] || !+x[9] || +x[11])))
        return unknown;
    let stage = x[1] == 'fault' ? 'Falha na sessão' :
        x[2] == '0' ? 'Aguardando ativação' : 'O' + x[2] + ' · Aguardando OMCC';
    if (ready)
        stage = 'O5 · ' + (x[4] == '1' ? 'OMCI básico e estendido' : 'OMCI básico') + ' · MIB ' + x[5];
    let data = !ready ? 'Sem serviço' : +x[11] ? 'Bloqueio administrativo' :
        !+x[8] ? 'Aguardando T-CONT' : !+x[9] ? 'Aguardando GEM' :
        live ? 'Interface de dados ativa' : 'GEM configurado, interface inativa';
    let grant = live && before == read('onu_binding') ? binding(before, +x[4]) : null;
    return { omcc: stage, queues: 'RX ' + x[6] + '/8 · TX ' + x[7] + '/8', data, grant };
}
function counters(x) {
    if (!x)
        return null;
    for (let n in slice(x, 1))
        if (!match(n, /^(0|[1-9][0-9]{0,9})$/) || +n > 4294967295)
            return null;
    return x;
}
function gtc() {
    let x = counters(match(read('onu_gtc'), /^gtc=v1 o5=([0-9]+) to1=([0-9]+) polled=([0-9]+) irq_faults=([0-9]+)$/));
    if (!x) return { phases: 'Sem leitura', events: 'Sem leitura' };
    return {
        phases: 'Entradas em O5 ' + x[1] + ' · Prazos TO1 vencidos ' + x[2],
        events: 'Eventos tratados pelo monitor ' + x[3] + ' · Falhas de interrupção ' + x[4]
    };
}
function dma() {
    let x = counters(match(read('onu_dma'), /^dma=v1 rx=([0-9]+) tx=([0-9]+) stalled=([0-9]+) stale=([0-9]+) recovered=([0-9]+) expired=([0-9]+)$/));
    if (!x) return { totals: 'Sem leitura', events: 'Sem leitura' };
    return {
        totals: 'RX aceitos ' + x[1] + ' · TX concluídos ' + x[2],
        events: 'Fila cheia ' + x[3] + ' · Descartes por revisão ' + x[4] +
                ' · Retomadas ' + x[5] + ' · Prazos vencidos ' + x[6]
    };
}
function data_tx() {
    let x = counters(match(read('onu_data'), /^data=v1 posted=([0-9]+) completed=([0-9]+) discarded=([0-9]+) pending=([0-9]+) busy=([0-9]+) faults=([0-9]+)$/));
    // The ring has at most 2048 slots and must always leave one free.
    if (!x || +x[4] >= 2048 || min(4294967295, +x[2] + +x[3] + +x[4]) != +x[1])
        return { totals: 'Sem leitura', events: 'Sem leitura' };
    return {
        totals: 'Publicados ' + x[1] + ' · Concluídos ' + x[2] + ' · Pendentes ' + x[4],
        events: 'Descartados ' + x[3] + ' · Fila cheia ' + x[5] + ' · Falhas ' + x[6]
    };
}
function ingress() {
    let x = counters(match(read('onu_ingress'), /^ingress=v1 accepted=([0-9]+) stale=([0-9]+) inactive=([0-9]+) rejected=([0-9]+)$/));
    if (!x) return { totals: 'Sem leitura', drops: 'Sem leitura' };
    return {
        totals: 'Aceitos ' + x[1] + ' · Rejeitados ' + x[4],
        drops: 'Sessão anterior ' + x[2] + ' · Serviço inativo ' + x[3]
    };
}
function wan(grant) {
    let x = counters(match(read('onu_wan'), /^wan=v2 vid=600 ifindex=([0-9]+) generation=([0-9]+) allowed=([01]) up=([01]) carrier=([01]) ipv4=([0-9]+) stale=([01])$/));
    if (!x || +x[1] > 2147483647 || (!+x[1] && (+x[4] || +x[5] || +x[6])) ||
        (!+x[4] && +x[5]) || (!+x[2] && +x[3]) || (+x[7] && (+x[4] || !+x[6])) ||
        (grant && (grant.generation != +x[2] || grant.wan600 != !!+x[3])))
        return 'Sem leitura';
    if (!+x[1]) return 'Interface ausente';
    if (+x[7]) return 'Reabertura bloqueada · IPv4 da sessão anterior';
    if (!+x[3] || !+x[5])
        return +x[6] ? 'IPv4 mantido com a VLAN inativa' :
            !+x[3] ? 'Sem autorização de serviço' : !+x[4] ? 'Interface desativada' : 'Sem enlace';
    if (!grant) return 'Sem leitura';
    return +x[6] ? 'Endereços IPv4 na interface · ' + x[6] : 'Sem endereço IPv4';
}
function status() {
    let raw = read('onu_status');
    let mode = read('onu_profile');
    let channel = read('onu_channel');
    let sample = read('onu_vlans');
    let current = service(raw);
    let policy = split(trim(fs.readfile(settings) ?? 'auto'), ' ');
    let devices = split(trim(fs.readfile('/tmp/uf-luci/active') ?? ''), ' ');
    let extra = slice(policy, 1);
    let valid = (policy[0] == 'manual' || policy[0] == 'auto') &&
                vlan_list(extra, 8) && index(extra, '600') < 0;
    return {
        manual: policy[0] == 'manual', extra: valid ? join(', ', extra) : '',
        devices: valid && devices[0] == '600' && vlan_list(devices, 17) ?
            join(', ', devices) : 'Aguardando confirmação',
        ready: !!match(raw, /^rtl9607c-onu-v1 serial=(configured|unset) mac=(configured|random) mode=0x1f rst_done=0 soft_rst=0 driver_tx=disabled registration=unsupported$/),
        sn: !!match(raw, / serial=configured /), mac: !!match(raw, / mac=configured /),
        optics: optical_profile(),
        guard: guard(),
        gtc: gtc(),
        dma: dma(),
        data_tx: data_tx(),
        ingress: ingress(),
        startup: preflight(raw),
        service: current, wan: wan(current.grant),
        mode, profile: !!match(read('onu_storage'), /^profile_v1 state=loaded generation=[1-9]/),
        rx: channel == 'channel=unavailable' ? 'Canal indisponível' :
            match(channel, /^channel=sampled /) ? 'Amostra disponível' : 'Sem leitura',
        tx: match(raw, / driver_tx=disabled /) ? 'Desativado' : 'Sem confirmação',
        vlan: !!match(fs.readfile('/proc/net/vlan/config') ?? '', /(^|\n)pon0\.600\s*\|\s*600\s*\|\s*pon0(\n|$)/),
        observed: observed_vlans(sample),
        slid: fs.stat(secret)?.size == 10
    };
}

function store_slid(value) {
    if (type(value) != 'string' || !match(value, /^([!-~]{10}|[0-9a-fA-F]{20})$/))
        return false;
    let bytes = length(value) == 20 ? hexdec(value) : value;
    let tmp = secret + '.new';
    if (length(bytes) == 10 && fs.writefile(tmp, bytes) == 10 &&
        fs.chmod(tmp, 0600) && fs.readfile(tmp) === bytes && fs.rename(tmp, secret))
        return true;
    fs.unlink(tmp);
    return false;
}

function configure_vlans(mode, extra) {
    if ((mode !== 'auto' && mode !== 'manual') || type(extra) != 'string' || length(extra) > 100)
        return [false, 'Opção de VLAN inválida.'];
    let ids = [];
    for (let id in split(replace(trim(extra), /[, ]+/g, ' '), ' ')) {
        if (!length(id) || id == '600')
            continue;
        if (!customer_vid(id))
            return [false, 'Use números de 1 a 4083. O switch reserva os IDs de 4084 a 4094.'];
        if (index(ids, id) < 0)
            push(ids, id);
    }
    if (length(ids) > 8)
        return [false, 'Adicione até oito VLANs extras.'];
    let data = join(' ', [mode, ...ids]) + '\n';
    if (fs.writefile(settings + '.new', data) != length(data) ||
        !fs.rename(settings + '.new', settings))
        return [false, 'Falha ao guardar a lista em RAM.'];
    return [true, 'Lista recebida. Clique em Atualizar em cinco segundos para conferir as interfaces.'];
}

function apply(http) {
    let action = http.formvalue('action');
    if (action === 'vlans')
        return configure_vlans(http.formvalue('policy'), http.formvalue('extra'));
    if (action === 'forget')
        return fs.unlink(secret) || !fs.stat(secret) ? [true, 'SLID removido.'] : [false, 'Falha ao apagar o SLID.'];
    if (!status().ready)
        return [false, busy];
    if (action === 'slid') {
        if (!store_slid(http.formvalue('slid')))
            return [false, 'Confira o formato do SLID. O valor anterior foi mantido.'];
        return [true, 'SLID guardado em RAM até reiniciar. Nenhum dado foi enviado à OLT.'];
    }
    if (action === 'mode') {
        let mode = http.formvalue('mode');
        if ((mode !== 'auto' && mode !== 'bench') || !write('onu_profile', mode) || read('onu_profile') !== mode)
            return [false, 'O driver não confirmou o modo selecionado.'];
        return [true, 'Modo da OLT atualizado em RAM.'];
    }
    if (action !== 'identity')
        return [false, 'Ação desconhecida.'];
    let sn = http.formvalue('sn'), mac = http.formvalue('mac');
    if (type(sn) != 'string' || type(mac) != 'string' || (!sn && !mac))
        return [false, 'Informe pelo menos um dos dois campos.'];
    if (sn) {
        if (match(sn, /^[0-9A-Fa-f]{16}$/))
            sn = hexdec(substr(sn, 0, 8)) + substr(sn, 8);
        if (!match(sn, /^[a-zA-Z0-9]{4}[0-9A-Fa-f]{8}$/))
            return [false, 'Confira o serial GPON.'];
        sn = substr(sn, 0, 4) + uc(substr(sn, 4));
    }
    if (mac) {
        mac = lc(replace(mac, '-', ':'));
        if (match(mac, /^[0-9a-f]{12}$/))
            mac = join(':', map(match(mac, /../g), pair => pair[0]));
        if (!match(mac, /^[a-f0-9][02468ace](:[a-f0-9]{2}){5}$/) || mac == '00:00:00:00:00:00')
            return [false, 'Use seis pares hexadecimais de um MAC unicast.'];
        for (let path in ['/root/.uf-id/lan-mac','/root/.uf-id/wan-mac','/root/.uf-id/ap-mac','/sys/class/ieee80211/phy0/macaddress'])
            for (let address in split(fs.readfile(path) ?? '', '\n'))
                if (mac == lc(address))
                    return [false, 'O MAC já está reservado por outra interface.'];
    }
    let request = sn && mac ? 'both ' + sn + ' ' + mac : sn ? 'serial ' + sn : 'mac ' + mac;
    if (!write('onu_identity', request))
        return [false, 'O driver recusou a alteração. Verifique se o MAC está em uso.'];
    let actual = split(read('onu_identity'), ' ');
    if (length(actual) != 2 || (sn && actual[0] != sn) || (mac && actual[1] != mac) || read('address') != actual[1])
        return [false, 'Sem confirmação do driver. Confira o estado antes de repetir.'];
    return [true, 'Dados confirmados pelo driver em RAM.'];
}

return {
    status,
    apply: function() {
        include('gpon', { feedback: apply(http) });
    },
    logout: function() {
        ubus.call('session', 'destroy', { ubus_rpc_session: ctx.authsession });
        http.header('Set-Cookie', 'sysauth_https=; Max-Age=0; Secure; HttpOnly; SameSite=Strict; Path=' + dispatcher.build_url());
        http.redirect(dispatcher.build_url());
    }
};
