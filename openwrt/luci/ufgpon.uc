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
function status() {
    let raw = read('onu_status');
    let mode = read('onu_profile');
    let channel = read('onu_channel');
    let sample = read('onu_vlans');
    let tags = [];
    let policy = split(trim(fs.readfile(settings) ?? 'auto'), ' ');
    let devices = trim(fs.readfile('/tmp/uf-luci/active') ?? '');

    if (match(sample, /^live=1 /)) {
        for (let item in split(sample, ' ')) {
            let m = match(item, /^([1-9][0-9]{0,3})=([1-9][0-9]*)$/);
            if (m && +m[1] < 4095)
                push(tags, m[1] + ' (' + m[2] + ')');
        }
    }
    return {
        manual: policy[0] == 'manual', extra: join(', ', slice(policy, 1)),
        devices: devices ? replace(devices, ' ', ', ') : 'Aguardando confirmação',
        ready: !!match(raw, /^rtl9607c-onu-v1 serial=(configured|unset) mac=(configured|random) mode=0x1f rst_done=0 soft_rst=0 driver_tx=disabled registration=unsupported$/),
        sn: !!match(raw, / serial=configured /), mac: !!match(raw, / mac=configured /),
        mode, profile: !!match(read('onu_storage'), /^profile_v1 state=loaded generation=[1-9]/),
        rx: channel == 'channel=unavailable' ? 'Canal indisponível' :
            match(channel, /^channel=sampled /) ? 'Amostra disponível' : 'Sem leitura',
        tx: match(raw, / driver_tx=disabled /) ? 'Desativado' : 'Sem confirmação',
        vlan: !!match(fs.readfile('/proc/net/vlan/config') ?? '', /(^|\n)pon0\.600\s*\|\s*600\s*\|\s*pon0(\n|$)/),
        observed: length(tags) ? join(', ', tags) :
            match(sample, /^live=0 /) ? 'Aguardando serviço GPON' :
            match(sample, /^live=1 /) ? 'Sem VLAN identificada' : 'Sem leitura',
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
        if (!match(id, /^[1-9][0-9]{0,3}$/) || +id > 4094)
            return [false, 'Use números de 1 a 4094.'];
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
