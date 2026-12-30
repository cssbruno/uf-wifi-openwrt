// RAM candidate only. Bound the procd request to one instance and a
// validated command array. No shell, configuration write or respawn.
const fs = require('fs');
const name = 'uf-ipoe';
const path = '/usr/bin/uf-ipoe';
const pon = '/sys/class/net/pon0/';
// Only the RAM router carries pppd and a kernel with PPPoE.
const login = '/tmp/uf-pppoe/login';

function has_pppoe() {
    return !!fs.stat('/usr/sbin/pppd') && !!fs.stat('/usr/libexec/uf-ppp');
}

function valid_choice(mode, key) {
    return type(key) == 'string' && (key === 'untagged' || (mode === 'await' && key === 'auto') ||
        (match(key, /^[1-9][0-9]{0,3}$/) && +key <= 4083));
}

function instance() {
    let res = ubus.call('service', 'list', { name, verbose: true });
    if (type(res) != 'object') return null;
    let item = res[name]?.instances?.wan;
    if (!item) return { running: false, present: false };
    let args = item.command;
    if (type(args) != 'array' || length(args) != 3 || args[0] !== path ||
        (args[1] !== 'run' && args[1] !== 'watch' && args[1] !== 'await') ||
        !valid_choice(args[1], args[2]))
        return null;
    let access = item.env?.UF_IPOE_ACCESS ?? 'dhcp';
    if (access !== 'dhcp' && access !== 'pppoe') return null;
    return { running: !!item.running, present: true, pid: item.pid, mode: args[1], selected: args[2], access };
}

function read(key) {
    return trim(fs.readfile(pon + key) ?? '');
}

// A supervisor that was killed, or that could not clean up, leaves its lock
// with its number. The next start clears both and what is left behind.
function abandoned() {
    let pid = match(fs.readfile('/tmp/uf-ipoe/pid') ?? '', /^([1-9][0-9]{0,9})\n$/);
    return !!pid && index(fs.readfile('/proc/' + pid[1] + '/cmdline') ?? '', 'uf-ipoe') < 0;
}

function options() {
    let before = read('onu_binding');
    if (!match(before, / encrypted=[01] /) && !match(before, / encrypted=[?] .* olt_config=[01]$/)) return null;
    let gpon = require('luci.controller.ufgpon').status();
    let grant = gpon.service.grant;
    if (!grant || grant.encryption_pending ||
        !match(read('onu_guard'), /^guard=running last=[a-z0-9_]+ phase=[0-7] trips=[0-9]+$/))
        return null;
    let fields = split(read('onu_handoffs'), ' ');
    if (read('onu_binding') !== before || fields[0] !== 'handoffs=v1' ||
        fields[1] !== 'generation=' + grant.generation)
        return null;
    let ids = split(grant.vlans, ', ');
    if (ids[-1] == 'untagged') {
        pop(ids);
        unshift(ids, '0');
    }
    if (length(fields) != length(ids) + 2) return null;
    let services = [], left = abandoned();
    for (let i = 0; i < length(ids); i++) {
        let x = match(fields[i+2], /^(0|[1-9][0-9]{0,3}):(0|[1-9][0-9]{0,9}):([01]):([01]):(0|[1-9][0-9]{0,9}):([01])$/);
        if (!x || ids[i] !== x[1] || +x[2] > 2147483647 || +x[5] > 4294967295 ||
            (!+x[2] && (+x[3] || +x[4] || +x[5] || +x[6])) || (+x[4] && !+x[3]))
            return null;
        let native = x[1] == '0';
        let ready = (native ? +x[3] && +x[4] : +x[2] || x[1] != '600') &&
            (left || (!+x[5] && !+x[6] && (native || !+x[3])));
        push(services, {
            key: native ? 'untagged' : x[1],
            title: native ? 'Untagged · pon0' : 'VLAN ' + x[1],
            ready,
            index: x[2], carrier: !!+x[4], addresses: +x[5], stale: !!+x[6],
            status: +x[6] ? 'IPv4 from the previous session' :
                +x[5] ? (+x[4] ? 'Has IPv4' : 'IPv4 without link') :
                ready ? 'Available' : 'Unavailable'
        });
    }
    return { generation: '' + grant.generation, services };
}

function progress(service, grant, line) {
    // procd may have recorded the exit before the state file was removed.
    if (!service?.running) return null;
    if (service.mode === 'await' && line === 'ipoe=pending request=' + service.selected + '\n')
        return 'Waiting for the first GPON authorization. Connection stopped.';
    let x = match(line, /^ipoe=v1 generation=([1-9][0-9]{0,9}) vid=(0|[1-9][0-9]{0,3}) index=([1-9][0-9]{0,9}) mode=(watch|run) phase=(discover|retry|auth|active|waiting)\n$/);
    if (!x || +x[1] > 4294967295 || +x[2] > 4083 || +x[3] > 2147483647)
        return null;
    let key = x[2] == '0' ? 'untagged' : x[2];
    if ((key !== service.selected && service.selected !== 'auto') ||
        x[4] !== (service.mode === 'await' ? 'watch' : service.mode))
        return null;
    if (x[5] == 'waiting')
        return x[4] == 'watch' ? 'Waiting for a new GPON authorization' : null;
    if (!grant || grant.generation !== x[1]) return null;
    if (service.selected === 'auto' && length(grant.services) != 1) return null;
    for (let item in grant.services) {
        if (item.key !== key || item.index !== x[3] || !item.carrier || item.stale) continue;
        if (service.access === 'pppoe') {
            // The address belongs to the PPP interface, never to the PON.
            if (item.addresses) return null;
            if (x[5] == 'active') return 'PPPoE connected. Server and DNS routes checked';
            if (x[4] == 'watch' && x[5] == 'auth')
                return 'Username or password refused. Trying again in one minute.';
            if (x[4] == 'watch' && x[5] == 'retry') return 'PPPoE session ended. Trying again automatically.';
            return x[5] == 'discover' ? 'Connecting by PPPoE' : null;
        }
        if (x[5] == 'auth') return null;
        if (x[5] == 'active')
            return item.addresses == 1 ? 'IPv4 installed, gateway and DNS routes checked' : null;
        if (item.addresses) return null;
        if (x[5] == 'retry')
            return x[4] == 'watch' ? 'No DHCP reply. Trying again automatically.' : null;
        return 'Requesting IPv4 by DHCP';
    }
    return null;
}

function status() {
    let path = '/tmp/uf-ipoe/state';
    let line = fs.readfile(path);
    let service = instance(), grant = options(), busy = !!fs.stat('/tmp/uf-ipoe') && !abandoned();
    let phase = busy && line && line === fs.readfile(path) ? progress(service, grant, line) : null;
    let idle = !grant && read('onu_binding') === 'binding=unavailable' &&
        read('onu_handoffs') === 'handoffs=unavailable' &&
        !!match(read('onu_guard'), /^guard=(idle|prepared|running) last=[a-z0-9_]+ phase=[0-7] trips=[0-9]+$/) &&
        read('onu_binding') === 'binding=unavailable';
    return { service, grant, busy, phase, idle, pppoe: has_pppoe() };
}

// pppd reads the login from a private file in RAM. It never enters the
// procd request, the page or a log. Stopping the session erases it.
function save_login() {
    let user = http.formvalue('user'), secret = http.formvalue('secret');
    for (let v in [user, secret])
        if (type(v) != 'string' || length(v) > 63 || !match(v, /^[!-~]+$/)) return false;
    fs.mkdir('/tmp/uf-pppoe', 0700);
    let dir = fs.lstat('/tmp/uf-pppoe');
    if (dir?.type !== 'directory' || dir.uid || dir.perm.group_read || dir.perm.other_read ||
        dir.perm.group_write || dir.perm.other_write) return false;
    fs.unlink(login);
    let out = fs.open(login, 'wx', 0600);
    if (!out) return false;
    let done = out.write(user + '\n' + secret + '\n');
    return out.close() && done == length(user) + length(secret) + 2;
}

function start(service, mode, key, generation) {
    let access = http.formvalue('access') ?? 'dhcp';
    if (access !== 'dhcp' && (access !== 'pppoe' || !has_pppoe()))
        return [false, 'Invalid connection type.'];
    fs.unlink(login);
    if (service.present) {
        ubus.call('service', 'delete', { name, instance: 'wan' });
        if (ubus.error(true)) return [false, 'Could not release the ended session.'];
    }
    if (access === 'pppoe' && !save_login())
        return [false, 'Check the PPPoE username and password. Use up to 63 letters, numbers or symbols, without spaces or accents.'];
    let env = { UF_IPOE_GENERATION: generation };
    if (access === 'pppoe') env.UF_IPOE_ACCESS = access;
    ubus.call('service', 'set', {
        name, instances: { wan: {
            command: [path, mode, key], term_timeout: 15,
            env
        } }
    });
    if (ubus.error(true)) {
        fs.unlink(login);
        return [false, 'Could not start the internet client.'];
    }
    return [true, mode === 'await' ? 'Wait requested. Refresh to check the status.' :
        'Start requested. Refresh to check the IPv4 address.'];
}

function update() {
    let action = http.formvalue('action');
    let state = action === 'stop' ? { service: instance() } : status();
    if (!state.service) return [false, 'Service manager unavailable.'];
    if (action === 'stop') {
        if (!state.service.running) return [false, 'No session started from the panel.'];
        ubus.call('service', 'delete', { name, instance: 'wan' });
        if (ubus.error(true)) return [false, 'Could not request the stop.'];
        fs.unlink(login);
        return [true, 'Stop requested. Refresh to check that the IPv4 address is gone.'];
    }
    let choice = http.formvalue('service');
    let mode = http.formvalue('mode');
    if (state.busy || state.service.running) return [false, 'The internet client is already in use.'];
    if (action === 'await') {
        if (!state.idle || http.formvalue('generation') !== '0')
            return [false, 'The GPON state changed or is unavailable. Refresh the page.'];
        let vid = http.formvalue('vid');
        if (choice === 'vlan') {
            if (type(vid) != 'string' || !match(vid, /^[1-9][0-9]{0,3}$/) || +vid > 4083)
                return [false, 'Enter the provider VLAN, from 1 to 4083.'];
            choice = vid;
        } else if ((choice !== 'untagged' && choice !== 'auto') || vid) {
            return [false, 'Check the service, and use the VLAN number only with the VLAN option.'];
        }
        return start(state.service, 'await', choice, '0');
    }
    if (action !== 'start' || (mode !== 'run' && mode !== 'watch') || type(choice) != 'string')
        return [false, 'Invalid connection option.'];
    if (!state.grant || http.formvalue('generation') !== state.grant.generation)
        return [false, 'The GPON service changed or is unavailable. Refresh the page.'];
    for (let item in state.grant.services) {
        if (!item.ready || item.key !== choice) continue;
        return start(state.service, mode, item.key, state.grant.generation);
    }
    return [false, 'Choose an authorized, available service.'];
}

return {
    status,
    apply: function() {
        include('ipoe', { feedback: update() });
    }
};
