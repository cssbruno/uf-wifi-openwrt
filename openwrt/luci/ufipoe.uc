// RAM candidate only. Bound the procd request to one instance and a
// validated command array. No shell, configuration write or respawn.
const fs = require('fs');
const name = 'uf-ipoe';
const path = '/usr/bin/uf-ipoe';
const pon = '/sys/class/net/pon0/';

function instance() {
    let res = ubus.call('service', 'list', { name, verbose: true });
    if (type(res) != 'object') return null;
    let item = res[name]?.instances?.wan;
    if (!item) return { running: false, present: false };
    let args = item.command;
    if (type(args) != 'array' || length(args) != 3 || args[0] !== path ||
        (args[1] !== 'run' && args[1] !== 'watch') ||
        (args[2] !== 'untagged' && !(match(args[2], /^[1-9][0-9]{0,3}$/) && +args[2] <= 4083)))
        return null;
    return { running: !!item.running, present: true, mode: args[1], selected: args[2] };
}

function read(key) {
    return trim(fs.readfile(pon + key) ?? '');
}

function options() {
    let before = read('onu_binding');
    let gpon = require('luci.controller.ufgpon').status();
    let grant = gpon.service.grant;
    if (!grant || !match(before, / criptografado=[01] /) ||
        !match(read('onu_guard'), /^guard=running last=[a-z0-9_]+ phase=[0-7] trips=[0-9]+$/))
        return null;
    let fields = split(read('onu_handoffs'), ' ');
    if (read('onu_binding') !== before || fields[0] !== 'handoffs=v1' ||
        fields[1] !== 'generation=' + grant.generation)
        return null;
    let ids = split(grant.vlans, ', ');
    if (ids[-1] == 'sem tag') {
        pop(ids);
        unshift(ids, '0');
    }
    if (length(fields) != length(ids) + 2) return null;
    let services = [];
    for (let i = 0; i < length(ids); i++) {
        let x = match(fields[i+2], /^(0|[1-9][0-9]{0,3}):(0|[1-9][0-9]{0,9}):([01]):([01]):(0|[1-9][0-9]{0,9}):([01])$/);
        if (!x || ids[i] !== x[1] || +x[2] > 2147483647 || +x[5] > 4294967295 ||
            (!+x[2] && (+x[3] || +x[4] || +x[5] || +x[6])) || (+x[4] && !+x[3]))
            return null;
        let native = x[1] == '0';
        let ready = !+x[5] && !+x[6] && (native ? +x[3] && +x[4] : !+x[3] && (+x[2] || x[1] != '600'));
        push(services, {
            key: native ? 'untagged' : x[1],
            title: native ? 'Sem tag · pon0' : 'VLAN ' + x[1],
            ready,
            status: +x[6] ? 'IPv4 da sessão anterior' :
                +x[5] ? (+x[4] ? 'Com IPv4' : 'IPv4 sem enlace') :
                ready ? 'Disponível' : 'Indisponível'
        });
    }
    return { generation: '' + grant.generation, services };
}

function status() {
    return { service: instance(), grant: options(), busy: !!fs.stat('/tmp/uf-ipoe') };
}

function update() {
    let action = http.formvalue('action');
    let state = status();
    if (!state.service) return [false, 'Gerenciador de serviços indisponível.'];
    if (action === 'stop') {
        if (!state.service.running) return [false, 'Nenhuma sessão iniciada pelo painel.'];
        ubus.call('service', 'delete', { name, instance: 'wan' });
        return ubus.error(true) ? [false, 'Falha ao solicitar a parada.'] :
            [true, 'Parada solicitada. Atualize para conferir a retirada do IPv4.'];
    }
    let choice = http.formvalue('service');
    let mode = http.formvalue('mode');
    if (action !== 'start' || (mode !== 'run' && mode !== 'watch') || type(choice) != 'string')
        return [false, 'Opção de conexão inválida.'];
    if (state.busy || state.service.running) return [false, 'O cliente DHCP já está em uso.'];
    if (!state.grant || http.formvalue('generation') !== state.grant.generation)
        return [false, 'O serviço GPON mudou ou está indisponível. Atualize a página.'];
    for (let item in state.grant.services) {
        if (!item.ready || item.key !== choice) continue;
        if (state.service.present) {
            ubus.call('service', 'delete', { name, instance: 'wan' });
            if (ubus.error(true)) return [false, 'Falha ao liberar a sessão encerrada.'];
        }
        ubus.call('service', 'set', {
            name, instances: { wan: {
                command: [path, mode, item.key], term_timeout: 15,
                env: { UF_IPOE_GENERATION: state.grant.generation }
            } }
        });
        return ubus.error(true) ? [false, 'Falha ao iniciar o cliente DHCP.'] :
            [true, 'Início solicitado. Atualize para conferir o IPv4.'];
    }
    return [false, 'Escolha um serviço autorizado e disponível.'];
}

return {
    status,
    apply: function() {
        include('ipoe', { feedback: update() });
    }
};
