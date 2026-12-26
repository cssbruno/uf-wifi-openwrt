// PPPoE on LAN4. Start and stop one procd instance with a validated
// command array. The login goes to flash and to a private file for pppd.
const fs = require('fs');
const saved = require('luci.ufsaved');
const name = 'uf-wan';
const path = '/usr/libexec/uf-wan';
const typed = '/tmp/uf-pppoe/login';

const phases = {
    cable: 'No cable in LAN4. Connect LAN4 to the modem in bridge mode.',
    lan: 'Preparing the local network',
    discover: 'Connecting to the provider',
    retry: 'No reply or session ended. Trying again automatically.',
    auth: 'Username or password refused. Trying again in one minute.',
    offer: 'The provider sent an invalid address or DNS. Trying again in one minute.',
    active: 'Connected. LAN1 to LAN3 and Wi-Fi have internet.'
};

function valid_vlan(v) {
    return type(v) == 'string' && !!match(v, /^[1-9][0-9]{0,3}$/) && +v <= 4083;
}

function instance() {
    let res = ubus.call('service', 'list', { name, verbose: true });
    if (type(res) != 'object') return null;
    let item = res[name]?.instances?.wan;
    if (!item) return { running: false };
    let args = item.command;
    if (type(args) != 'array' || length(args) != 2 || args[0] !== path ||
        (args[1] !== 'untagged' && !valid_vlan(args[1])))
        return null;
    // A stopped instance still owns the connection during the respawn delay.
    return { running: true, restarting: item.running === false, vlan: args[1] };
}

function status() {
    let service = instance(), phase = null;
    if (service?.running) {
        let line = match(fs.readfile('/tmp/uf-wan/state') ?? '', /^wan=v1 vid=(0|[1-9][0-9]{0,3}) phase=([a-z]+)\n$/);
        if (!service.restarting && line && line[1] === (service.vlan === 'untagged' ? '0' : service.vlan))
            phase = phases[line[2]];
        phase ??= 'Starting';
    }
    return { service, phase, saved: saved.state() };
}

// pppd reads the login from a private file in RAM. It never enters the
// procd request, the page or a log.
function save_login(user, secret) {
    fs.mkdir('/tmp/uf-pppoe', 0700);
    let dir = fs.lstat('/tmp/uf-pppoe');
    if (dir?.type !== 'directory' || dir.uid || dir.perm.group_read || dir.perm.other_read ||
        dir.perm.group_write || dir.perm.other_write) return false;
    fs.unlink(typed);
    let out = fs.open(typed, 'wx', 0600);
    if (!out) return false;
    let done = out.write(user + '\n' + secret + '\n');
    return out.close() && done == length(user) + length(secret) + 2;
}

function start(vlan) {
    // Same respawn policy as the start-up script: keep trying.
    ubus.call('service', 'set', {
        name, instances: { wan: {
            command: [path, vlan],
            respawn: ['300', '10', '0'], term_timeout: 30, stdout: true, stderr: true
        } }
    });
    if (!ubus.error(true)) return true;
    fs.unlink(typed);
    return false;
}

function stop() {
    ubus.call('service', 'delete', { name, instance: 'wan' });
    if (ubus.error(true)) return false;
    fs.unlink(typed);
    return true;
}

function update() {
    let action = http.formvalue('action');
    let service = instance();
    if (!service) return [false, 'Service manager unavailable.'];
    let running = service.running;
    if (action === 'stop') {
        if (!running) return [false, 'The connection is already stopped.'];
        if (!stop()) return [false, 'Could not stop the connection.'];
        return [true, saved.state()?.login ?
            'Connection stopped. It comes back when the router is turned on again.' : 'Connection stopped.'];
    }
    if (action === 'erase') {
        if (running && !stop()) return [false, 'Could not stop the connection. Nothing was erased.'];
        return saved.save({ user: '', secret: '', vlan: '' }) ?
            [true, 'Username, password and VLAN erased from the router.'] :
            [false, 'Could not erase the saved data. Try again.'];
    }
    if (action !== 'start' && action !== 'stored') return [false, 'Invalid option.'];
    if (running) return [false, 'Stop the connection before changing the data.'];
    if (action === 'stored') {
        let stored = saved.state();
        if (!stored?.login || system(['/usr/libexec/uf-saved', 'login']) !== 0)
            return [false, 'There is no saved username and password.'];
        return start(stored.vlan) ?
            [true, 'Connection started. Refresh the page in a few seconds.'] :
            [false, 'Could not start the connection.'];
    }
    let vlan = http.formvalue('vid');
    if (vlan === '' || vlan == null) vlan = 'untagged';
    else if (!valid_vlan(vlan)) return [false, 'The VLAN must be a number from 1 to 4083, or empty.'];
    let user = http.formvalue('user'), secret = http.formvalue('secret');
    for (let v in [user, secret])
        if (type(v) != 'string' || length(v) > 63 || !match(v, /^[!-~]+$/))
            return [false, 'Check the username and password. Use up to 63 letters, numbers or symbols, without spaces or accents.'];
    // A flash that refuses the data must not cost the connection.
    let kept = saved.save({ user, secret, vlan });
    if (!save_login(user, secret) || !start(vlan))
        return [false, kept ? 'Data saved, but the connection did not start.' : 'Could not save the data or start the connection.'];
    return kept ? [true, 'Data saved and connection started. Refresh the page in a few seconds.'] :
        [false, 'Connection started, but the data could not be saved. It is lost when the router is turned off.'];
}

return {
    status,
    apply: function() {
        include('wan', { feedback: update() });
    }
};
