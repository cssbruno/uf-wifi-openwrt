// SPDX-License-Identifier: GPL-2.0-only
// The pages of the options in ufextra.uc: VPN, names and ads, networks, usage,
// speed and lights. uf-extra carries them out, and starts again only what changed.
const fs = require('fs');
const extra = require('luci.ufextra');
const lan = require('luci.controller.uflan');
const dir = '/tmp/uf-extra/', codes = '/etc/uf/codes';
const letters = 'abcdefghjkmnpqrstuvwxyz23456789';	// Without the ones that look alike

const field = (name) => {
    let text = http.formvalue(name) ?? '';
    return type(text) == 'string' ? trim(text) : '';
};
const ticked = (name) => http.formvalue(name) === '1';
const silent = () => _('Router memory not responding. Nothing was changed.');
const uptime = () => +split(fs.readfile('/proc/uptime') ?? '0', '.')[0];
const clock = () => !!fs.stat('/tmp/uf-clock');

function read(path) {
    try { return json(fs.readfile(path, 262144) ?? 'null'); } catch (e) { return null; }
}

// A command with a secret gets it from a pipe, never as an argument.
function output(command, input) {
    if (input != null) {
        let name = `${dir}answer.${split(fs.readfile('/proc/self/stat') ?? '0', ' ')[0]}`;
        fs.writefile(name, '');
        fs.chmod(name, 0600);
        let to = fs.popen(`${command} > ${name} 2>/dev/null`, 'w');
        to?.write(input);
        let good = to?.close() === 0, text = fs.readfile(name) ?? '';
        fs.unlink(name);
        return good ? trim(text) : null;
    }
    let from = fs.popen(command + ' 2>/dev/null', 'r'), text = from?.read('all') ?? '';
    return from?.close() === 0 ? trim(text) : null;
}

const unsaved = (options) => extra.fits(options) ? _('Could not save. The previous settings were kept.') :
    _('No room for more options. Remove names, blocked addresses, speed limits or light profiles that you do not need, and try again. The previous settings were kept.');

// Let the service take saved options over. "restart" is for what only the
// start-up can do, such as a socket that moves to another network. The third
// value says that flash has them, whatever became of them afterwards.
function apply(text, restart) {
    if (restart) return [ true, require('luci.controller.ufrestart').later(text + ' ' + _('It applies after a restart.')) ];
    let reloaded = system('/etc/init.d/uf-extra reload > /dev/null 2>&1 9>&-') === 0;
    let wrong = read(dir + 'wrong');
    if (reloaded && !length(wrong)) return [ true, text ];
    let problem = _('Saved, but a part of it does not work now. Restart the router. If this message comes back, turn the option off.');
    if (!reloaded) {
        system([ 'logger', '-t', 'uf-extra', 'event=reload_failed' ]);
        require('luci.controller.ufrestart').later(problem);
    }
    return [ false, problem, true ];
}

const commit = (options, secrets, text, restart) => extra.store(options, secrets) ? apply(text, restart) : [ false, unsaved(options) ];

// A forwarded port goes to its device before the router's own VPN sees it.
const forwarded = (port) => length(filter(lan.forwards() ?? [], r => r.protocol !== 't' && port >= +r.from && port <= +r.to)) > 0;

const day_of = (when) => { let x = localtime(when); return sprintf('%04d-%02d-%02d', x.year, x.mon, x.mday); };
const moment = (when) => { let x = localtime(when); return sprintf('%04d-%02d-%02d %02d:%02d', x.year, x.mon, x.mday, x.hour, x.min); };

function bytes(n) {
    let units = [ 'B', 'kB', 'MB', 'GB', 'TB' ], i = 0;
    n *= 1.0;
    while (n >= 1000 && i < 4) { n /= 1000; i++; }
    return sprintf(i && n < 100 ? '%.1f %s' : '%.0f %s', n, units[i]);
}

const rate = (bits) => bits >= 1e6 ? sprintf('%.1f Mbit/s', bits / 1e6) : bits >= 1e3 ? sprintf('%.0f kbit/s', bits / 1e3) : bits ? '< 1 kbit/s' : '0';

function names_of() {
    let names = {};
    for (let d in lan.devices().list ?? []) names[d.mac] = d.name || d.says || '';
    return names;
}

// ------------------------------------------------------------------ VPN

function tunnel_state(name) {
    let all = {};
    for (let line in split(output(`uf-link show ${name}`) ?? '', '\n')) {
        let x = match(line, /^([^ ]+) (-?[0-9]+) ([0-9]+) ([0-9]+)$/);
        if (x) all[x[1]] = { seen: +x[2], rx: +x[3], tx: +x[4] };
    }
    return all;
}

// A tunnel that is in use agrees on new keys every two minutes.
const lively = (peer) => peer && peer.seen >= 0 && peer.seen < 190;

function seen_text(peer) {
    if (!peer || peer.seen < 0) return _('Not connected since the last start');
    return lively(peer) ? sprintf(_('Connected · %s'), bytes(peer.rx + peer.tx)) :
        sprintf(_('Last connected %s ago'), require('luci.controller.ufconn').lasting(peer.seen));
}

const ddns_words = () => ({
    pending: [ 'busy', _('Waiting for the service to confirm the address') ],
    good: [ 'good', _('Up to date') ], refused: [ 'bad', _('The service refused the name or the password') ],
    silent: [ 'busy', _('The service did not answer. The router tries again') ],
    shared: [ 'bad', _('Your provider shares the address between customers, so nobody can reach this router from outside') ]
});

// The last word of the service counts for the address and the name that it was
// about. After a restart only what is in flash tells that it knows this address.
function ddns_result(ddns, address) {
    let last = read(dir + 'ddns'), kept = read('/etc/uf/ddns'), of = [ ddns.kind, ddns.host, ddns.user ];
    let same = (a, b) => sprintf('%J', a) === sprintf('%J', b);
    if (last?.result === 'shared' && last.address === address) return 'shared';
    if (same(last?.of, of)) {
        if (last.result !== 'good') return last.result;
        return last.address === address && extra.ddns_fresh(last.at, uptime()) ? 'good' : null;
    }
    return address && kept?.address === address && same(kept.of, slice(of, 0, 2)) &&
        clock() && kept.when > 0 && extra.ddns_fresh(kept.when, time()) ? 'good' : null;
}

function vpn() {
    let o = extra.load(), own = extra.keys(), out = lan.outside();
    if (o == null || own == null) return { broken: true };
    let home = o.home.on ? tunnel_state('wg-home') : {}, tunnel = o.tunnel.on ? tunnel_state('wg-out')[o.tunnel.peer] : null;
    let word = o.ddns.kind ? ddns_words()[ddns_result(o.ddns, out.address)] : null, names = names_of();
    for (let mac in o.tunnel.devices) names[mac] ??= '';
    return {
        o, address: out.address, blocked: out.shared || out.inner, host: o.ddns.kind ? o.ddns.host : out.address,
        peers: map(o.home.peers, p => ({ ...p, text: o.home.on ? seen_text(home[p.key]) : _('Off'), live: lively(home[p.key]) })),
        tunnel: { ...o.tunnel, has: !!own.tunnel, live: lively(tunnel), text: !o.tunnel.on ? _('Off') : seen_text(tunnel) },
        ddns: { ...o.ddns, has: !!own.ddns, level: word?.[0] ?? 'busy', text: !o.ddns.kind ? _('Off') : word?.[1] ?? _('Waiting for the internet') },
        devices: sort(map(keys(names), mac => ({ mac, name: names[mac] || lan.colons(mac), on: index(o.tunnel.devices, mac) >= 0 })), (a, b) => b.on - a.on || (a.name < b.name ? -1 : 1))
    };
}

// The settings for one phone or computer. Its private key exists only here.
function file_for(o, own, peer, secret, everything) {
    let out = lan.outside(), host = o.ddns.kind ? o.ddns.host : out.address, public = output('uf-link public', own + '\n');
    if (!host || !extra.is_key(public)) return null;
    let names = extra.resolves(o) ? '192.168.57.1' : '1.1.1.1';
    return '[Interface]\n' + `PrivateKey = ${secret}\nAddress = 192.168.57.${peer.at}/32\n` + (everything || extra.resolves(o) ? `DNS = ${names}\n` : '') +
        `\n[Peer]\nPublicKey = ${public}\nEndpoint = ${host}:${o.home.port}\n` +
        `AllowedIPs = ${everything ? '0.0.0.0/0, ::/0' : '192.168.56.0/22'}\nPersistentKeepalive = 25\n`;
}

const new_pair = () => {
    let x = split(output('uf-link key') ?? '', ' ');
    return extra.is_key(x[0]) && extra.is_key(x[1]) ? x : null;
};

function add_phone(o, keys) {
    let name = field('name'), at = 2, everything = field('all') === '1';
    if (!extra.is_label(name)) return { feedback: [ false, _('Give the device a name of up to 40 characters.') ] };
    if (length(o.home.peers) >= extra.most.peers) return { feedback: [ false, sprintf(_('The list is full. It takes %d devices.'), extra.most.peers) ] };
    if (!o.ddns.kind && !lan.outside().address)
        return { feedback: [ false, _('The router needs its address on the internet first. Connect the fiber, or set up a name under “Name on the internet”.') ] };
    if (forwarded(o.home.port)) return { feedback: [ false, sprintf(_('The VPN uses the UDP port %d, and that one belongs to a device under Port forwarding. Choose another port below first.'), o.home.port) ] };
    while (filter(o.home.peers, p => p.at == at)[0]) at++;
    let pair = new_pair();
    if (!pair) return { feedback: [ false, _('Could not make a key. Try again.') ] };
    // The router's own key comes with the first device.
    if (!keys.home) {
        let own = new_pair();
        if (!own) return { feedback: [ false, _('Could not make a key. Try again.') ] };
        keys.home = own[0];
    }
    let peer = { name, key: pair[1], at };
    push(o.home.peers, peer);
    o.home.on = true;
    let text = file_for(o, keys.home, peer, pair[0], everything);
    if (!text) return { feedback: [ false, _('Could not make a key. Try again.') ] };
    let feedback = commit(o, keys, sprintf(_('%s can now connect from outside.'), name));
    return { feedback, shown: feedback[0] || feedback[2] ? { name, text } : null };
}

// The file that a VPN service or another router gives out.
function read_tunnel(text) {
    let part = '', all = {}, t = { peers: 0 };
    for (let line in split(replace(text, /\r/g, ''), '\n')) {
        line = trim(replace(line, /[#;].*$/, ''));
        let head = match(line, /^\[([A-Za-z]+)\]$/), x = match(line, /^([A-Za-z]+) *= *(.+)$/);
        if (head) {
            part = lc(head[1]);
            if (part === 'peer') t.peers++;
        }
        else if (x) {
            // These may come again, each time with more addresses.
            let name = part + '.' + lc(x[1]), list = index([ 'interface.address', 'interface.dns', 'peer.allowedips' ], name) >= 0;
            all[name] = all[name] == null ? trim(x[2]) : list ? all[name] + ',' + trim(x[2]) : all[name];
        }
    }
    let first = (name) => {
        for (let item in split(all[name] ?? '', ',')) {
            item = split(trim(item), '/')[0];
            if (extra.is_address(item)) return item;
        }
        return '';
    };
    let end = match(all['peer.endpoint'] ?? '', /^(.+):([0-9]{1,5})$/);
    if (t.peers != 1 || !extra.is_key(all['interface.privatekey']) || !extra.is_key(all['peer.publickey'])) return _('This is not a WireGuard file with one [Peer].');
    if (all['peer.presharedkey'] && !extra.is_key(all['peer.presharedkey'])) return _('This is not a WireGuard file with one [Peer].');
    if (!first('interface.address') || extra.is_ours(first('interface.address'))) return _('The file has no usable IPv4 address.');
    if (!end || !(extra.is_host(lc(end[1])) || extra.is_address(end[1])) || !+end[2] || +end[2] > 65535) return _('The file does not say where the other end is.');
    if (index(all['peer.allowedips'] ?? '', '0.0.0.0/0') < 0) return _('This file is only for some addresses. The router needs one for all of the internet (AllowedIPs = 0.0.0.0/0).');
    return { secret: all['interface.privatekey'], shared: all['peer.presharedkey'],
        tunnel: { address: first('interface.address'), peer: all['peer.publickey'], host: lc(end[1]), port: +end[2], dns: first('interface.dns') } };
}

function save_tunnel(o, keys) {
    let text = http.formvalue('file') ?? '', list = [];
    for (let i = 0; i < 80; i++) {
        let mac = http.formvalue('device' + i);
        if (mac != null && extra.is_mac(mac)) push(list, mac);
    }
    if (length(list) > extra.most.tunnel) return [ false, sprintf(_('Up to %d devices can use the VPN.'), extra.most.tunnel) ];
    if (type(text) == 'string' && trim(text) !== '') {
        let found = read_tunnel(text);
        if (type(found) == 'string') return [ false, found ];
        keys.tunnel = found.secret;
        keys.shared = found.shared;
        o.tunnel = { ...o.tunnel, ...found.tunnel };
    }
    o.tunnel.on = ticked('on');
    o.tunnel.devices = list;
    if (o.tunnel.on && !keys.tunnel) return [ false, _('Paste the file of the VPN service first.') ];
    if (o.tunnel.on && !length(list)) return [ false, _('Choose at least one device.') ];
    return commit(o, keys, o.tunnel.on ? _('Saved. The chosen devices only use the internet through the VPN.') : _('Saved. All devices use your own connection.'));
}

function save_ddns(o, keys) {
    let kind = field('servers'), host = lc(field('host')), user = field('user'), word = http.formvalue('word') ?? '';
    if (kind === 'off') {
        o.ddns = { kind: '', host: '', user: '' };
        delete keys.ddns;
        return commit(o, keys, _('Off. The name does not follow this router anymore.'));
    }
    if (!extra.providers[kind]) return [ false, _('Choose the service.') ];
    if (kind === 'duckdns' && !match(host, /[.]/)) host += '.duckdns.org';
    if (!extra.is_host(host)) return [ false, _('Use a name like myhome.example.com.') ];
    if (kind !== 'duckdns' && !match(user, /^[!-9;-~]{1,60}$/)) return [ false, _('Fill in the user name of the service.') ];
    if (word !== '') {
        if (!match(word, /^[!-~]{1,100}$/)) return [ false, _('The password or token has no spaces and no accents.') ];
        keys.ddns = word;
    }
    if (!keys.ddns || (kind !== o.ddns.kind && word === '')) return [ false, _('Fill in the password or token of the service.') ];
    o.ddns = { kind, host, user: kind === 'duckdns' ? '' : user };
    return commit(o, keys, _('Saved. The router tells the service its address within a minute.'));
}

function update_vpn() {
    let o = extra.load(), keys = extra.keys(), action = field('action');
    if (o == null || keys == null) return { feedback: [ false, silent() ] };
    if (action === 'add') return add_phone(o, keys);
    if (action === 'remove') {
        let rest = filter(o.home.peers, p => p.key !== field('key'));
        if (length(rest) == length(o.home.peers)) return { feedback: [ false, _('This device is not in the list anymore.') ] };
        o.home.peers = rest;
        return { feedback: commit(o, null, _('Removed. It cannot connect anymore.')) };
    }
    if (action === 'home') {
        let port = +field('port');
        if (!(port >= 1024 && port <= 65535)) return { feedback: [ false, _('Use a port from 1024 to 65535.') ] };
        if (ticked('on') && forwarded(port)) return { feedback: [ false, _('This port already belongs to a device under Port forwarding.') ] };
        let moved = port != o.home.port && length(o.home.peers);
        o.home.port = port;
        o.home.on = ticked('on');
        if (o.home.on && !keys.home) {
            keys.home = new_pair()?.[0];
            if (!keys.home) return { feedback: [ false, _('Could not make a key. Try again.') ] };
        }
        return { feedback: commit(o, keys, moved ? _('Saved. Change the port on the devices too, or add them again.') : _('Saved.')) };
    }
    if (action === 'tunnel') return { feedback: save_tunnel(o, keys) };
    if (action === 'ddns') return { feedback: save_ddns(o, keys) };
    return { feedback: [ false, _('Invalid option.') ] };
}

// ------------------------------------------------------------------ names and ads

function names() {
    let o = extra.load();
    if (o == null) return { broken: true };
    let list = read(dir + 'list.state'), spare = extra.spare(o);
    return {
        dns: o.dns, works: extra.resolves(o), must: !!spare,
        list: !o.dns.ads ? _('Off') : list?.many ? sprintf(_('%d names'), list.many) + (list.when ? ' · ' + moment(list.when) : '') : _('Waiting for the internet'),
        failed: o.dns.ads && list && !list.good, pending: !!list?.pending,
        own: slice(split(trim(fs.readfile(dir + 'hosts') ?? ''), '\n'), 1)
    };
}

// One name per line. Null and the first wrong one if it is none.
function domains(text) {
    let list = [];
    for (let item in split(replace(lc(type(text) == 'string' ? text : ''), /[,; \t\r]+/g, '\n'), '\n')) {
        item = replace(replace(item, /^[a-z]+:\/\//, ''), /^www\.|\/.*$/g, '');
        if (item === '' || index(list, item) >= 0) continue;
        if (!extra.is_host(item)) return { wrong: item };
        push(list, item);
    }
    return { list };
}

function update_names() {
    let o = extra.load();
    if (o == null) return [ false, silent() ];
    let secure = field('secure'), block = domains(http.formvalue('block')), allow = domains(http.formvalue('allow'));
    if (secure !== '' && !extra.secure[secure]) return [ false, _('Invalid option.') ];
    for (let list in [ block, allow ]) {
        if (list.wrong) return [ false, sprintf(_('“%s” is not a name like example.com.'), list.wrong) ];
        if (length(list.list) > extra.most.domains) return [ false, sprintf(_('Up to %d names fit in each list.'), extra.most.domains) ];
    }
    let was = extra.resolves(o);
    o.dns = { secure, ads: ticked('ads'), names: ticked('names'), block: block.list, allow: allow.list };
    let now = extra.resolves(o);
    return commit(o, null, now && !was ? _('Saved. Each device asks this router for names from the next time it connects. Turn its Wi-Fi off and on to have it now.') :
        now ? _('Saved. It counts within a few seconds.') : _('Saved. The devices ask the servers on the internet again when they connect the next time.'));
}

// ------------------------------------------------------------------ networks

const role_names = () => ({ home: _('Home'), guest: _('Guests'), smart: _('Smart home'), tv: _('Television of the provider (IPTV)'), spare: _('Another internet connection') });

function networks() {
    let o = extra.load();
    if (o == null) return { broken: true };
    let spare = extra.spare(o), state = read(dir + 'held');
    let lease = match(fs.readfile(dir + 'spare') ?? '', /^(lan[1-4]) ([0-9.]+) ([0-9.]+) ([0-9.]*)\n$/);
    let wifi = require('luci.controller.ufwifi').smart(), list = [], now = uptime(), active = read(dir + 'guests') ?? {}, names = names_of();
    for (let c in read(codes) ?? []) if (type(c.code) == 'string') {
        let left = !c.mac ? null : c.until ? (clock() ? c.until - time() : null) : (active[c.mac] ?? 0) - now;
        push(list, { code: c.code, hours: c.hours, used: !!c.mac, device: c.mac ? names[c.mac] || lan.colons(c.mac) : '', over: left != null && left <= 0,
            left: left > 0 ? require('luci.controller.ufconn').lasting(left) : '' });
    }
    let has = (name) => trim(fs.readfile('/sys/class/net/' + name) ?? '');
    let port = filter(extra.sockets, name => o.ports[name] === 'tv')[0], screen = null;
    if (port) {
        // Both ends must be on the same bridge before the VLAN can serve the socket.
        let bridge = has('br-tv/ifindex'), vlan = 'pon0.' + o.tv;
        if (fs.stat(dir + 'television.fault') || trim(fs.readfile(dir + 'tv') ?? '') !== '' + o.tv ||
            !bridge || !(+has('br-tv/flags') & 1) || !(+has(port + '/flags') & 1) || has(port + '/master/ifindex') !== bridge)
            screen = [ 'bad', _('Not confirmed') ];
        else if (has('pon0/carrier') !== '1') screen = [ 'busy', _('Waiting for the fiber') ];
        else if (has(vlan + '/master/ifindex') !== bridge) screen = [ 'busy', _('Starting') ];
        else if (+has(vlan + '/flags') & 1) screen = [ 'good', sprintf(_('VLAN %d is open'), o.tv) ];
        else screen = [ 'bad', sprintf(_('The provider does not carry VLAN %d on this connection'), o.tv) ];
    }
    let signal = spare && has(spare + '/carrier');
    let ready = spare && lease?.[1] === spare && extra.is_address(lease[2]) && extra.is_address(lease[3]);
    return {
        ...o, screen, sockets: map(extra.sockets, name => ({ name, role: o.ports[name], live: trim(fs.readfile(`/sys/class/net/${name}/carrier`) ?? '') === '1' })),
        roles: role_names(), wifi, codes: list, door: 'http://192.168.59.1',
        backup: !spare ? null :
            fs.stat(dir + 'spare.fault') || fs.stat(dir + 'spare_release.fault') ||
                state?.port && (!state.active || state.port !== spare) ? [ 'bad', _('Not confirmed') ] :
            signal === '0' ? [ 'bad', sprintf(_('No signal on %s'), uc(spare)) ] :
            signal !== '1' || state?.active && !ready ? [ 'bad', _('Not confirmed') ] :
            state?.active && state.port === spare ? [ 'busy', sprintf(_('In use on %s'), uc(spare)) ] :
            ready ? [ 'good', sprintf(_('Ready on %s'), uc(spare)) ] : [ 'bad', sprintf(_('Nothing answers on %s'), uc(spare)) ]
    };
}

function update_sockets(o) {
    let ports = {}, used = {}, tv = field('tv'), text = [];
    for (let name in extra.sockets) {
        let role = field(name);
        if (index(extra.roles, role) < 0) return [ false, _('Invalid option.') ];
        ports[name] = role;
        used[role] = (used[role] ?? 0) + 1;
    }
    if (!used.home) return [ false, _('One socket has to stay in your own network, so that you can always reach the panel by cable.') ];
    if (used.tv > 1 || used.spare > 1) return [ false, _('Television and another internet connection take one socket each.') ];
    let smart = ticked('smart'), vlan = 0;
    if (used.smart && !smart) return [ false, _('Turn the smart home network on to use it on a socket.') ];
    if (used.tv || tv !== '') {
        if (!match(tv, /^[1-9][0-9]{0,3}$/) || +tv > 4083) return [ false, _('Fill in the VLAN of the television, from 1 to 4083. The provider knows it.') ];
        if (tv === require('luci.ufsaved').state()?.vlan || tv === '600' && !require('luci.ufsaved').state()?.vlan)
            return [ false, _('This VLAN already carries your internet. The television needs its own.') ];
        let live = match(fs.readfile('/tmp/uf-ipoe/state') ?? '', /(^| )vid=([0-9]+)( |\n|$)/)?.[2];
        if (tv === live) return [ false, _('This VLAN already carries your internet. The television needs its own.') ];
        vlan = +tv;
    }
    let same = sprintf('%J', ports) === sprintf('%J', o.ports) && smart === o.smart;
    if (!smart && require('luci.controller.ufwifi').smart().on) return [ false, _('Turn the Wi-Fi of the smart home off first.') ];
    o.ports = ports;
    o.smart = smart;
    o.tv = vlan;
    return commit(o, null, _('Saved.'), !same);
}

// 8 of 31 letters and numbers: 40 bits, and 30 attempts in ten minutes.
function new_code() {
    let from = fs.open('/dev/urandom', 'r'), out = '';
    while (length(out) < 8) {
        let byte = ord(from?.read(1) ?? '');
        if (byte == null) return null;
        if (byte < 248) out += substr(letters, byte % 31, 1);
    }
    return out;
}

// "done" has the lock too, for what goes with the codes.
function change_codes(work, done) {
    let lock = fs.open(dir + 'door.lock', 'w', 0600);
    if (!lock?.lock('x')) return false;
    let list = read(codes), next = work(type(list) == 'array' ? list : []), text = sprintf('%J', next);
    let part = fs.open(codes + '.new', 'w', 0600), good = part?.write(text) === length(text) && part.flush();
    good = part?.close() && good && fs.rename(codes + '.new', codes);
    if (good && done) done();
    lock.close();
    return !!good;
}

function update_networks() {
    let o = extra.load(), action = field('action');
    if (o == null) return { feedback: [ false, silent() ] };
    if (action === 'sockets') return { feedback: update_sockets(o) };
    if (action === 'smart-wifi' || action === 'smart-wifi-off') {
        if (!o.smart) return { feedback: [ false, _('Turn the smart home network on first.') ] };
        return { feedback: require('luci.controller.ufwifi').save_smart(action === 'smart-wifi') };
    }
    if (action === 'portal') {
        o.portal = ticked('portal');
        return { feedback: commit(o, null, o.portal ? _('On. A guest now needs a code.') : _('Off. The Wi-Fi password is enough for guests.')) };
    }
    if (action === 'code') {
        let hours = +field('hours'), code = new_code();
        if (index([ 3, 24, 72, 168, 720 ], hours) < 0) return { feedback: [ false, _('Choose for how long.') ] };
        let full = false;
        if (!code || !change_codes(list => {
            full = length(list) >= 30;
            return full ? list : [ { code, hours }, ...list ];
        })) return { feedback: [ false, _('Could not save. The previous settings were kept.') ] };
        return full ? { feedback: [ false, _('The list is full. Remove codes that are over.') ] } : { feedback: [ true, sprintf(_('The new code is %s.'), code) ] };
    }
    if (action === 'code-off') {
        let gone = null, left = 0;
        let good = change_codes(list => {
            list = filter(list, c => c.code !== field('code') || !(gone = c));
            // The same phone may have another one that still counts.
            for (let c in list) if (gone?.mac && c.mac === gone.mac)
                left = max(left, c.until && clock() ? c.until - time() : c.hours * 3600);
            return list;
        }, () => {
            if (!gone?.mac) return;
            let active = read(dir + 'guests') ?? {};
            if (left > 0 && active[gone.mac]) active[gone.mac] = min(active[gone.mac], uptime() + left);
            else delete active[gone.mac];
            fs.writefile(dir + 'guests', sprintf('%J', active));
        });
        if (!good) return { feedback: [ false, _('Could not save. The previous settings were kept.') ] };
        if (!gone) return { feedback: [ false, _('This code does not exist anymore.') ] };
        if (gone.mac) {
            fs.writefile(dir + 'mix', uptime() + '\n');
            system('/etc/init.d/uf-extra reload > /dev/null 2>&1 9>&-');
        }
        return { feedback: [ true, _('Removed. Whoever used it has no internet anymore.') ] };
    }
    return { feedback: [ false, _('Invalid option.') ] };
}

// ------------------------------------------------------------------ usage

// The sum since the day of the month on which the provider starts counting.
function month_total(u, from, today) {
    let x = map(split(today, '-'), n => +n), start = x[2] >= from ? sprintf('%04d-%02d-%02d', x[0], x[1], from) :
        sprintf('%04d-%02d-%02d', x[1] == 1 ? x[0] - 1 : x[0], x[1] == 1 ? 12 : x[1] - 1, from), sum = [ 0, 0 ];
    for (let name, pair in u.days ?? {}) if (name >= start) {
        sum[0] += pair[0];
        sum[1] += pair[1];
    }
    return { start, down: sum[0], up: sum[1], all: sum[0] + sum[1] };
}

// The last 30 days, with a hole where the router was off.
function days(u) {
    // From noon to noon, because a day with a change of the clock has 23 or 25 hours.
    let list = [], noon = timelocal({ ...localtime(), hour: 12, min: 0, sec: 0, isdst: -1 });
    for (let i = 29; i >= 0; i--) {
        let name = day_of(noon - i * 86400), pair = u.days?.[name] ?? [ 0, 0 ];
        push(list, { name, down: pair[0], up: pair[1], all: pair[0] + pair[1] });
    }
    return list;
}

// "months" of the file only has the days that are not in "days" anymore.
function months(u) {
    let all = {};
    for (let list in [ u.months, u.days ]) for (let name, pair in list ?? {}) {
        let month = all[substr(name, 0, 7)] ??= [ 0, 0 ];
        month[0] += pair[0];
        month[1] += pair[1];
    }
    return all;
}

// The delay for each quarter of an hour of the last day.
function quality() {
    let now = uptime(), slots = map([ ...split(sprintf('%96s', ''), '') ], () => ({ sent: 0, lost: 0, sum: 0, n: 0, worst: 0 })), all = { sent: 0, lost: 0, sum: 0, n: 0, worst: 0 };
    for (let line in split(fs.readfile(dir + 'quality') ?? '', '\n')) {
        let x = map(split(line, ' '), n => +n), at = 95 - int((now - x[0]) / 900);
        if (length(x) != 5 || at < 0 || at > 95) continue;
        let good = x[1] - x[2];
        for (let s in [ slots[at], all ]) {
            s.sent += x[1];
            s.lost += x[2];
            s.sum += x[3] * good;
            s.n += good;
            s.worst = max(s.worst, x[4]);
        }
    }
    let say = (s) => ({ sent: s.sent, delay: s.n ? s.sum / s.n : null, worst: s.worst, loss: s.sent ? s.lost * 100.0 / s.sent : null });
    return { slots: map(slots, say), all: say(all) };
}

function usage() {
    let o = extra.load(), ram = read(dir + 'usage'), flash = read('/etc/uf/usage'), live = read(dir + 'rates'), names = names_of(), today = day_of(time());
    if (o == null) return { broken: true };
    let unreadable = type(ram) != 'object' && !!fs.stat(dir + 'usage') ||
        type(flash) != 'object' && !!fs.stat('/etc/uf/usage');
    let u = type(ram) == 'object' ? ram : type(flash) == 'object' ? flash : {};
    if (flash && flash.boot === u.boot && flash.at > (u.at ?? 0)) u = flash;
    let stale = live && (uptime() - live.at >= 150 || (u.at ?? 0) > live.at);
    let ready = live && !stale ? live.ready ?? [ true, true ] : [ false, false ];
    let list = {}, week = keys(u.devices ?? {});
    for (let name in week) for (let mac, pair in u.devices[name]) {
        let d = list[mac] ??= { mac, name: names[mac] || lan.colons(mac), today: 0, week: 0, down: 0, up: 0 };
        if (name === today) d.today += pair[0] + pair[1];
        d.week += pair[0] + pair[1];
    }
    if (live && !stale) for (let mac, pair in live.list) if (list[mac]) {
        list[mac].down = pair[0];
        list[mac].up = pair[1];
    }
    let month = clock() ? month_total(u, o.month.day, today) : null;
    return { o, ready, missing: !!(live?.missing || stale || (!live && length(list))), unsaved: unreadable || !!live?.unsaved,
        clock: clock(), month, part: month && o.month.limit ? month.all / (o.month.limit * 1e9) : null, days: days(u), months: months(u),
        devices: sort(values(list), (a, b) => b.week - a.week), quality: quality() };
}

function update_usage() {
    let o = extra.load(), action = field('action');
    if (o == null) return [ false, silent() ];
    if (action === 'month') {
        let day = +field('day'), limit = field('limit') === '' ? 0 : +field('limit');
        if (!(day >= 1 && day <= 28)) return [ false, _('Use a day from 1 to 28.') ];
        if (!(limit >= 0 && limit <= 100000)) return [ false, _('Use a limit from 1 to 100000 GB, or none.') ];
        o.month = { day: int(day), limit: int(limit) };
        return commit(o, null, _('Saved.'));
    }
    if (action === 'measure') {
        o.meter = ticked('meter');
        o.quality = ticked('quality');
        return commit(o, null, _('Saved. The first numbers come after a minute.'));
    }
    if (action === 'forget') {
        // Also taken by the watcher and the shutdown copy.
        let lock = fs.open(dir + 'usage.lock', 'w', 0600);
        let step = !lock?.lock('x') ? 'lock' : fs.writefile(dir + 'forget', '') !== 0 ? 'mark' :
            fs.writefile('/etc/uf/usage', '{}') !== 2 ? 'flash' : fs.writefile(dir + 'usage', '{}') !== 2 ? 'ram' : '';
        lock?.close();
        if (step) {
            system([ 'logger', '-t', 'uf-extra', 'usage_reset state=failed step=' + step ]);
            return [ false, _('Could not save. Start again.') ];
        }
        return [ true, _('Erased. The counting starts again.') ];
    }
    return [ false, _('Invalid option.') ];
}

// ------------------------------------------------------------------ speed

function speed() {
    let o = extra.load(), now = read(dir + 'speed'), old = read('/etc/uf/speed');
    let pending = now?.state in [ 'down', 'up' ], stopped = !!fs.stat(dir + 'speed.failed');
    let running = pending && !stopped && uptime() - now.at < 60;
    let queue_failed = index(read(dir + 'wrong') ?? [], 'queue') >= 0 || !!fs.stat(dir + 'queue.fault');
    return { broken: o == null, o, running, queue_failed, now, unsaved: now?.state === 'unsaved',
        failed: stopped || now?.state === 'failed' || (pending && !running),
        list: map(filter(type(old) == 'array' ? old : [], x => type(x) == 'array'), x => ({ when: x[0] ? moment(x[0]) : '–', down: x[1], up: x[2] })) };
}

function start_speed() {
    let path = dir + 'speed', text = sprintf('%J', { state: 'down', at: uptime() });
    let lock = fs.open(path + '.start', 'w', 0600);
    if (!lock?.lock('x')) return 'lock';
    if (speed().running) return null;
    if (fs.stat(path + '.failed') && !fs.unlink(path + '.failed')) return 'reset';
    let out = fs.open(path + '.start-state', 'w', 0600);
    let sent = out?.write(text) === length(text) && out.flush();
    if (!(out?.close() && sent && fs.rename(path + '.start-state', path))) {
        fs.unlink(path + '.start-state');
        return 'start_state';
    }
    // A shell accepting a background job does not confirm the worker ran.
    // Keep its exit status separate from the measurements written by it.
    if (system(`test -x /usr/libexec/uf-extra && command -v setsid >/dev/null || exit 1
        (setsid /usr/libexec/uf-extra speed || {
            logger -t uf-extra 'speed state=failed step=worker'
            : > /tmp/uf-extra/speed.failed
        }) </dev/null >/dev/null 2>&1 9>&- &`) !== 0) {
        fs.unlink(path);
        return 'launch';
    }
    return null;
}

function update_speed() {
    let o = extra.load(), action = field('action');
    if (o == null) return [ false, silent() ];
    if (action === 'test') {
        if (speed().running) return null;
        if (!lan.outside().address) return [ false, _('The fiber has no internet right now.') ];
        let failed = start_speed();
        if (failed) {
            system([ 'logger', '-t', 'uf-extra', 'speed state=failed step=' + failed ]);
            return [ false, _('The last test did not work. Try again in a minute.') ];
        }
        return null;
    }
    if (action === 'queue') {
        let down = +field('down'), up = +field('up');
        o.queue.on = ticked('on');
        if (field('down') !== '' || field('up') !== '' || o.queue.on) {
            if (!(down >= 1 && down <= 2000 && up >= 1 && up <= 2000)) return [ false, _('Fill in both speeds, from 1 to 2000 Mbit/s.') ];
            o.queue.down = int(down);
            o.queue.up = int(up);
        }
        return commit(o, null, o.queue.on ? _('On. Try a call while something downloads.') : _('Off. The fiber runs without a limit.'));
    }
    return [ false, _('Invalid option.') ];
}

// ------------------------------------------------------------------ lights

// What one light can show, in the order of the list.
const meanings = () => ({
    '0': _('Off'), '1': _('Always on'), '2': _('Blink slowly'), '3': _('Blink quickly'),
    i: _('Internet: on, or blinking while it connects'), n: _('No internet: blinking'), w: _('Wi-Fi is on'),
    g: _('Guest network is open'), v: _('A VPN is in use'), b: _('Second internet connection is in use')
});

function lights() {
    let o = extra.load(), now = trim(fs.readfile('/sys/kernel/debug/uf_lights') ?? '');
    let l = o?.lights ?? {}, lamps = [];
    for (let i = 0; i < extra.lamps; i++) push(lamps, l.names?.[i] || sprintf(_('Light %d'), i + 1));
    let list = [];
    for (let id in sort(keys(l.looks ?? {})))
        push(list, { id, ...l.looks[id], used: l.mode === id && l.night === id ? _('Day and night') : l.mode === id ? (l.night ? _('By day') : _('In use')) : l.night === id ? _('At night') : '' });
    let pattern = match(now, /^[0-3]{6}$/) ? now : null;
    return { broken: o == null, ...l, there: now === 'untouched' || !!pattern, now: pattern, clock: clock(), lamps, list,
        failed: !!fs.stat(dir + 'lights.fault'), preview_failed: !!fs.stat(dir + 'lights_preview.fault'),
        meanings: meanings(), full: length(list) >= extra.most.looks };
}

// The service shows it for a moment and then goes back to the owner's choice.
function try_lights(show, text) {
    let now = trim(fs.readfile('/sys/kernel/debug/uf_lights') ?? '');
    if (now !== 'untouched' && !match(now, /^[0-3]{6}$/))
        return [ false, _('The driver of the lights does not answer. Your choice is kept, but has no effect now.') ];
    let path = dir + 'light', body = sprintf('%J', { show, until: uptime() + 20 });
    let part = path + '.new.' + split(fs.readfile('/proc/self/stat') ?? '0', ' ')[0];
    if (fs.writefile(part, body) === length(body) && fs.readfile(part) === body && fs.rename(part, path))
        return [ true, text ];
    fs.unlink(part);
    let fault = dir + 'lights_preview.fault';
    if (fs.readfile(fault) !== 'queue') {
        fs.writefile(fault, 'queue');
        system([ 'logger', '-t', 'uf-extra', 'lights_preview state=failed step=queue' ]);
    }
    return [ false, _('The last light preview failed. Try again.') ];
}

function update_lights() {
    let o = extra.load(), action = field('action'), id = field('look');
    if (o == null) return { feedback: [ false, silent() ] };
    let l = o.lights, wrong = (text) => ({ feedback: [ false, text ] });
    if (action === 'lights') {
        let mode = field('mode'), night = field('night'), at = (name) => replace(field(name), ':', '');
        let blink = http.formvalue('blink') ?? l.blink ?? 'slow';
        if (blink !== 'slow' && blink !== 'fast') return wrong(_('Invalid option.'));
        for (let x in [ mode, night ]) if (x !== '' && x !== 'on' && x !== 'off' && !l.looks[x]) return wrong(_('Invalid option.'));
        if (night && !mode) return wrong(_('First choose what the lights show by day.'));
        if (night && (!extra.is_time(at('from')) || !extra.is_time(at('to')) || at('from') === at('to'))) return wrong(_('Fill in two different times.'));
        let was = l.mode;
        o.lights = { ...l, mode, night, blink, from: extra.is_time(at('from')) ? at('from') : l.from, to: extra.is_time(at('to')) ? at('to') : l.to };
        return { feedback: commit(o, null, mode === '' && was ? _('Saved. The router leaves the lights alone after a restart.') : _('Saved. The lights follow in a few seconds.'), mode === '' && !!was) };
    }
    if (action === 'names') {
        let names = [];
        for (let i = 0; i < extra.lamps; i++) {
            push(names, field('name' + i));
            if (names[i] !== '' && !extra.is_label(names[i])) return wrong(_('Use a name of up to 40 characters.'));
        }
        l.names = names;
        return { feedback: commit(o, null, _('Saved.')) };
    }
    if (action === 'show') {
        let n = field('lamp');
        if (!match(n, /^[0-5]$/)) return wrong(_('Invalid option.'));
        return { feedback: try_lights(join('', map([ 0, 1, 2, 3, 4, 5 ], i => i == n ? '2' : '0')), sprintf(_('Look at the router: “%s” blinks alone for some seconds.'), l.names[+n] || sprintf(_('Light %d'), +n + 1))) };
    }
    if (action === 'look') {
        let name = field('name'), show = join('', map([ 0, 1, 2, 3, 4, 5 ], i => field('lamp' + i)));
        if (id !== '' && !l.looks[id]) return wrong(_('This profile no longer exists.'));
        if (!extra.is_label(name)) return wrong(_('Give the profile a name of up to 40 characters.'));
        if (!extra.is_look(show)) return wrong(_('Invalid option.'));
        for (let other, look in l.looks) if (other !== id && look.name === name) return wrong(_('Another profile has this name.'));
        for (let i = 1; id === '' && i <= extra.most.looks; i++) if (!l.looks['p' + i]) id = 'p' + i;
        if (id === '') return wrong(sprintf(_('There is room for %d profiles. Remove one first.'), extra.most.looks));
        l.looks[id] = { name, show };
        return { feedback: commit(o, null, l.mode === id || l.night === id ? _('Saved. The lights follow in a few seconds.') : _('Saved. Choose it under “What they show”.')) };
    }
    let look = l.looks[id];
    if (!look) return wrong(_('This profile no longer exists.'));
    if (action === 'edit') return { edit: { id, ...look } };
    if (action === 'try') return { feedback: try_lights(look.show, sprintf(_('Look at the router: it shows “%s” for some seconds.'), look.name)) };
    if (action === 'remove') {
        if (l.mode === id || l.night === id) return wrong(_('This profile is in use. Choose another one first.'));
        delete l.looks[id];
        return { feedback: commit(o, null, _('Removed.')) };
    }
    return wrong(_('Invalid option.'));
}

// ------------------------------------------------------------------ for other pages

// What to save for a limit: nothing if it is the same, or what is wrong with it.
function limit_fields(mac, down, up) {
    let o = extra.load();
    if (o == null) return { wrong: silent() };
    let pair = [];
    for (let text in [ down, up ]) {
        if (text !== '' && (!match(text, /^[1-9][0-9]{0,3}$/) || +text > 1000))
            return { wrong: _('Use a speed from 1 to 1000 Mbit/s, or leave it empty.') };
        push(pair, +text);
    }
    let old = o.limits[mac] ?? [ 0, 0 ];
    if (old[0] == pair[0] && old[1] == pair[1]) return {};
    if (pair[0] || pair[1]) o.limits[mac] = pair;
    else delete o.limits[mac];
    if (length(o.limits) > extra.most.limits) return { wrong: sprintf(_('Up to %d devices can have a speed limit.'), extra.most.limits) };
    let fields = extra.pack(o);
    return fields ? { fields } : { wrong: unsaved(o) };
}

const wake = (mac) => system([ 'uf-link', 'wake', 'br-lan', lan.colons(mac) ]) === 0 ?
    [ true, _('The signal was sent. The device wakes up only if its own settings allow it (Wake-on-LAN).') ] : [ false, _('The signal could not be sent.') ];

// The last seven days in sentences, for the Security page.
function week() {
    let u = read(dir + 'usage') ?? read('/etc/uf/usage'), sum = {}, days = 0;
    for (let name, day in u?.guard ?? {}) {
        if (clock() && name < day_of(time() - 6 * 86400)) continue;
        days++;
        for (let kind, n in day) sum[kind] = (sum[kind] ?? 0) + n;
    }
    if (!days) return null;
    let list = [], row = (n, title, bad) => push(list, { n: n ?? 0, title, bad: bad && n > 0 });
    row(sum.refused, _('Uninvited connections refused'));
    row(sum.scans, _('Attempts of port scanners stopped'));
    row((sum.flood ?? 0) + (sum.knocks ?? 0), _('Packets of floods held back'));
    row(sum.bad, _('Contacts with dangerous networks stopped'));
    row(sum.spread, _('Attempts of a device to spread stopped'), true);
    row(sum.posing, _('False addresses at home stopped'), true);
    row(sum.wrong, _('Wrong passwords on the panel'), true);
    row(sum.fresh, _('Devices that were never here before'));
    return { days, list };
}

return {
    vpn, names, networks, usage, speed, lights, limit_fields, apply, unsaved, wake, week, bytes, rate, secure: extra.secure, providers: extra.providers, read_tunnel, domains, month_total,
    apply_vpn: () => include('vpn', update_vpn()),
    apply_names: () => include('names', { feedback: update_names() }),
    apply_networks: () => include('networks', update_networks()),
    apply_usage: () => include('usage', { feedback: update_usage() }),
    apply_speed: () => include('speed', { feedback: update_speed() }),
    apply_lights: () => include('lights', update_lights())
};
