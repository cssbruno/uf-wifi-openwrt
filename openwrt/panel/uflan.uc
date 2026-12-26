// SPDX-License-Identifier: GPL-2.0-only
// The owner's choices for the devices at home: names, fixed addresses,
// forwarded ports and name servers. settings.h has the format of each field.
// uf-lan hands them to who applies them, without closing the session.
const fs = require('fs');
const saved = require('luci.ufsaved');
const seen = require('luci.ufseen');
const worker = '/usr/libexec/uf-lan';
const home = '192.168.58.';
// The kind of a device, in the language of the page: [name, icon].
const type_of = (key) => seen.types[key] ? [_(seen.types[key][0]), seen.types[key][1]] : null;
const servers = {
    cloudflare: ['Cloudflare', '1.1.1.1', '1.0.0.1'],
    google: ['Google', '8.8.8.8', '8.8.4.4'],
    quad9: ['Quad9', '9.9.9.9', '149.112.112.112']
};
const silent = () => _('Router memory not responding. Nothing was changed.');

// Fixed commands. Keep the empty lines of "get lan".
function output(command) {
    let from = fs.popen(command + ' 2>/dev/null', 'r');
    let text = from?.read('all') ?? '';
    return { text, done: from?.close() === 0 };
}

// The three lists come from one settings generation. A missing field is a
// blank line. A failed or incomplete read must never mean an empty list.
let snapshot = null;
function kept(name) {
    if (name == 'devices' || name == 'forwards' || name == 'dns') {
        if (!snapshot) {
            let data = output('uf-settings get lan');
            let lines = data.done && match(data.text, /^([^\n]*)\n([^\n]*)\n([^\n]*)\n$/);
            if (!lines) return null;
            snapshot = { devices: lines[1], forwards: lines[2], dns: lines[3] };
        }
        return snapshot[name];
    }
    let field = output('uf-settings get ' + name);
    return field.done ? trim(field.text) : output('uf-settings status').done ? '' : null;
}

// Only checked values get here, and uf-settings checks them again.
function store(name, text, done) {
    if (!saved.save({ [name]: text })) return [false, _('Could not save. The previous settings were kept.')];
    snapshot = null;
    return [true, system([worker]) ? require('luci.controller.ufrestart').later(done + ' ' + _('It applies after a restart.')) : done];
}

const field = (name) => {
    let text = http.formvalue(name) ?? '';
    return type(text) == 'string' ? trim(text) : '';
};

// A name in the owner's own words, kept in hexadecimal.
function label(text) {
    if (length(text) > 80) return null;
    for (let i = 0; i < length(text); i++)
        if (ord(text, i) < 32 || ord(text, i) == 127) return null;
    return hexenc(text);
}

const full = () => _('The list is full. It takes 16 devices.');
const wrong_label = () => _('A name has up to 20 letters, numbers or symbols.');

// "192.168.58.20" or only "20". The router itself is .1.
function last(text) {
    let x = match(text, /^(192\.168\.58\.)?([1-9][0-9]{0,2})$/);
    return x && +x[2] >= 2 && +x[2] <= 254 ? x[2] : null;
}

const plain = (mac) => lc(replace(mac, /[:-]/g, ''));
const colons = (mac) => join(':', map([0, 2, 4, 6, 8, 10], i => substr(mac, i, 2)));

// A device's own address: twelve digits, and not a group address or zero.
function hardware(text) {
    let mac = plain(text);
    return match(text, /^([0-9A-Fa-f]{12}|[0-9A-Fa-f]{2}([:-][0-9A-Fa-f]{2}){5})$/) &&
        !(hex(substr(mac, 0, 2)) & 1) && mac !== '000000000000' ? mac : null;
}

function own_devices() {
    let text = kept('devices');
    return text == null ? null : map(text === '' ? [] : split(text, ','), item => {
        let part = split(item, ':');
        return { mac: part[0], host: part[1], name: hexdec(part[2]) ?? '', paused: part[3], times: part[4], type: part[5] ?? '' };
    });
}

const packed = (list) => join(',', map(list, d => join(':', [d.mac, d.host, hexenc(d.name), d.paused, d.times, ...(d.type ? [d.type] : [])])));

// How well the router hears each Wi-Fi device that is connected right now.
function signals() {
    let heard = {};
    for (let device in [ 'phy0-ap0', 'phy0-ap1' ]) {
        if (!fs.stat('/sys/class/net/' + device)) continue;
        for (let s in ubus.call('iwinfo', 'assoclist', { device })?.results ?? []) {
            let dbm = s.signal;
            if (type(s.mac) != 'string' || type(dbm) != 'int' || dbm >= 0 || dbm < -120) continue;
            heard[plain(lc(s.mac))] = sprintf(dbm >= -55 ? _('Excellent signal (%d dBm)') : dbm >= -67 ? _('Good signal (%d dBm)') :
                dbm >= -75 ? _('Weak signal (%d dBm)') : _('Very weak signal (%d dBm)'), dbm);
        }
    }
    return heard;
}

// Every device that has a name, a lease or used the network since power-on.
function devices() {
    let list = own_devices(), all = {};
    for (let d in list ?? []) all[d.mac] = { ...d, own: true };
    let look = seen.look(all), connected = false;
    for (let mac, old in look.seen) all[mac] = { last: old.last, first: old.first, says: old.says, ...(all[mac] ?? {}) };
    for (let mac, lease in look.all) all[mac] = { ...(all[mac] ?? {}), ...lease };
    for (let mac, here in look.here) if (all[mac]) {
        connected = true;
        all[mac].port = here.port;
        delete all[mac][here.guest ? 'now' : 'guest'];
    }
    if (connected) {
        for (let mac, text in signals()) if (all[mac]?.port) all[mac].signal = text;
    }
    let rows = map(keys(all), mac => ({ name: '', host: '', paused: '0', times: '', type: '', ...all[mac], mac }));
    let fresh = 0, scheduled = false;
    for (let d in rows) {
        d.guess = seen.guess(d.name, d.says);
        d.kind = type_of(d.type || d.guess);
        d.fresh = list != null && !d.own && !look.known[d.mac];
        if (d.fresh) fresh++;
        if (d.times) scheduled = true;
        d.place = (d.port ? 0 : 1000) + +(d.now || (d.guest ? 400 + +split(d.guest, '.')[3] : d.host) || 999);
        if (d.last != null) d.ago = max(look.now - d.last, 0);
    }
    // The connected ones first, then in the order of their addresses.
    return {
        now: look.now, broken: list == null, own: length(list ?? []), clock: !!fs.stat('/tmp/uf-clock'),
        fresh, scheduled,
        list: sort(rows, (a, b) => a.place - b.place || (a.mac < b.mac ? -1 : 1))
    };
}

// The daily hours without internet: two hex digits with a bit for each day,
// Monday first, and the two times. A range over midnight belongs to its first day.
const days = () => [_('Mon'), _('Tue'), _('Wed'), _('Thu'), _('Fri'), _('Sat'), _('Sun')];

function hours(times) {
    if (!times) return null;
    let bits = hex(substr(times, 0, 2)), clock = (at) => substr(times, at, 2) + ':' + substr(times, at + 2, 2);
    let on = filter(days(), (day, i) => bits & (1 << i));
    return { from: clock(2), to: clock(6), bits, text: sprintf(_('%s to %s, %s'), clock(2), clock(6), length(on) == 7 ? _('every day') : join(' ', on)) };
}

// Null for a wrong form, or empty for no hours.
function chosen_hours() {
    let from = match(field('from'), /^([01][0-9]|2[0-3]):([0-5][0-9])$/), to = match(field('to'), /^([01][0-9]|2[0-3]):([0-5][0-9])$/);
    if (field('from') === '' && field('to') === '') return '';
    let bits = 0;
    for (let i = 0; i < 7; i++) if (field('day' + i) === '1') bits |= 1 << i;
    return from && to && from[0] !== to[0] && bits ? sprintf('%02x', bits) + from[1] + from[2] + to[1] + to[2] : null;
}

// Keep one device's entry in its place. An entry with nothing to say goes away.
function replaced(list, entry) {
    let empty = entry.host === '' && entry.name === '' && entry.paused === '0' && entry.times === '' && !entry.type;
    let found = false, next = [];
    for (let d in list) {
        if (d.mac !== entry.mac) push(next, d);
        else if (!found) {
            found = true;
            if (!empty) push(next, entry);
        }
    }
    if (!found && !empty) push(next, entry);
    return next;
}

function save_device(list, entry) {
    let name = label(field('name')), host = field('address');
    if (name == null) return [false, wrong_label()];
    if (host !== '') {
        host = last(host);
        if (!host) return [false, _('Use an address from 192.168.58.2 to 192.168.58.254.')];
        for (let d in list)
            if (d.host === host && d.mac !== entry.mac) return [false, sprintf(_('Another device already has the address %s.'), home + host)];
    }
    let times = chosen_hours();
    if (times == null) return [false, _('For daily hours, fill in two different times and choose at least one day.')];
    let kind = field('type');
    if (kind !== '' && !seen.types[kind]) return [false, _('Choose the type of the device.')];
    let moved = host !== '' && host !== entry.host;
    list = replaced(list, { ...entry, name: hexdec(name) ?? '', host, times, type: kind });
    if (length(list) > 16) return [false, full()];
    if (length(filter(list, d => d.times)) > 8) return [false, _('Up to 8 devices can have daily hours.')];
    return store('devices', packed(list), moved ? _('Device saved. It gets the new address when it connects again.') : _('Device saved.'));
}

// "provider", the key of a known pair, or "own".
function name_servers() {
    let text = kept('dns'), own = text ? split(text, ',') : [];
    let choice = length(own) ? 'own' : 'provider';
    for (let key, pair in servers)
        if (text === pair[1] + ',' + pair[2]) choice = key;
    return { broken: text == null, choice, own };
}

function server(text) {
    let x = match(text, /^(0|[1-9][0-9]{0,2})\.(0|[1-9][0-9]{0,2})\.(0|[1-9][0-9]{0,2})\.(0|[1-9][0-9]{0,2})$/);
    return x && +x[1] && +x[1] != 127 && +x[1] < 224 && +x[2] < 256 && +x[3] < 256 && +x[4] < 256 &&
        !(+x[1] == 169 && +x[2] == 254) && index(text, home) != 0;
}

function save_servers() {
    let choice = field('servers'), text = '';
    if (choice === 'own') {
        let pair = filter([field('dns1'), field('dns2')], item => item !== '');
        if (!length(pair)) return [false, _('Fill in the address of at least one server.')];
        for (let item in pair)
            if (!server(item)) return [false, _('Use the IPv4 address of a server on the internet, like 1.1.1.1.')];
        if (pair[0] === pair[1]) return [false, _('The two servers are the same.')];
        text = join(',', pair);
    } else if (servers[choice]) {
        text = servers[choice][1] + ',' + servers[choice][2];
    } else if (choice !== 'provider') {
        return [false, _('Choose the name servers.')];
    }
    return store('dns', text, _('Name servers saved. Each device uses them when it connects again.'));
}

function update_devices() {
    let action = field('action');
    if (action === 'dns') return { feedback: save_servers() };
    if (action === 'known') {
        seen.know(...map(filter(devices().list, d => d.fresh), d => d.mac));
        return { feedback: [true, _('The mark “New” now waits for the next device.')] };
    }
    let mac = hardware(field('mac')), list = own_devices();
    if (!mac) return { feedback: [false, _('Use a MAC address like 02:11:22:33:44:55.')] };
    if (list == null) return { feedback: [false, silent()] };
    let entry = filter(list, d => d.mac === mac)[0] ?? { mac, host: '', name: '', paused: '0', times: '', type: '' };
    // Whoever opens a device has met it.
    seen.know(mac);
    if (action === 'edit') return { edit: mac };
    if (action === 'device') {
        let feedback = save_device(list, entry);
        return { feedback, edit: feedback[0] ? null : mac };
    }
    if (action === 'pause' || action === 'resume') {
        list = replaced(list, { ...entry, paused: action === 'pause' ? '1' : '0' });
        if (length(list) > 16) return { feedback: [false, full()] };
        return { feedback: store('devices', packed(list), action === 'pause' ?
            _('Internet paused for this device. It stops within a few seconds and still reaches the devices at home.') :
            _('Internet is back for this device.') + (entry.times ? ' ' + _('Its daily hours still apply.') : '')) };
    }
    if (action === 'forget')
        return { feedback: store('devices', packed(filter(list, d => d.mac !== mac)), _('Everything saved for this device is forgotten.')) };
    return { feedback: [false, _('Invalid option.')] };
}

const protocols = () => ({ t: 'TCP', u: 'UDP', b: _('TCP and UDP') });

function forwards() {
    let text = kept('forwards');
    return text == null ? null : map(text === '' ? [] : split(text, ','), item => {
        let part = split(item, ':');
        return {
            protocol: part[0], from: part[1], to: part[2], host: part[3], inside: part[4], name: hexdec(part[5]) ?? '',
            key: part[0] + part[1]
        };
    });
}

const span = (from, to) => from === to ? from : from + '-' + to;

function port(text) {
    let x = match(text, /^([1-9][0-9]{0,4})( *- *([1-9][0-9]{0,4}))?$/);
    if (!x) return null;
    let to = x[3] ?? x[1];
    return +to < 65536 && +x[1] <= +to ? [x[1], to] : null;
}

function save_forward(list) {
    let old = field('old'), protocol = field('protocol'), name = label(field('name')), host = last(field('address'));
    let outside = port(field('outside')), inside = field('inside') === '' ? outside : port(field('inside'));
    if (name == null) return [false, wrong_label()];
    if (!protocols()[protocol]) return [false, _('Choose TCP, UDP or both.')];
    if (!outside) return [false, _('Use an outside port from 1 to 65535, or a range like 5000-5010.')];
    if (!host) return [false, _('Use the address of a device, from 192.168.58.2 to 192.168.58.254.')];
    if (!inside || (inside[0] !== inside[1] && inside[0] !== outside[0])) return [false, _('Use an inside port from 1 to 65535.')];
    if (outside[0] !== outside[1] && inside[0] !== outside[0])
        return [false, _('A range keeps its port numbers. Leave the inside port empty.')];
    if (protocol !== 't' && +outside[0] <= 68 && +outside[1] >= 67)
        return [false, _('UDP ports 67 and 68 belong to the internet connection itself.')];
    let next = [], put = false;
    let rule = { protocol, from: outside[0], to: outside[1], host, inside: outside[0] === outside[1] ? inside[0] : outside[0], name };
    for (let r in list) {
        if (r.key === old) {
            push(next, rule);
            put = true;
            continue;
        }
        if ((r.protocol === protocol || r.protocol === 'b' || protocol === 'b') && +r.from <= +rule.to && +rule.from <= +r.to)
            return [false, sprintf(_('Another rule already uses the outside port %s.'), span(r.from, r.to))];
        push(next, { ...r, name: hexenc(r.name) });
    }
    if (!put) push(next, rule);
    if (length(next) > 16) return [false, _('The list is full. It takes 16 rules.')];
    return store('forwards', join(',', map(next, r => join(':', [r.protocol, r.from, r.to, r.host, r.inside, r.name]))),
                 _('Rule saved. The port opens within a few seconds while the internet is connected.'));
}

function update_forwards() {
    let action = field('action'), key = field('rule'), list = forwards();
    if (list == null) return { feedback: [false, silent()] };
    if (action === 'forward') {
        let feedback = save_forward(list);
        return { feedback, edit: feedback[0] ? null : field('old'), again: !feedback[0] };
    }
    if (!filter(list, r => r.key === key)[0]) return { feedback: [false, _('This rule does not exist anymore.')] };
    if (action === 'edit') return { edit: key };
    if (action !== 'remove') return { feedback: [false, _('Invalid option.')] };
    let rest = map(filter(list, r => r.key !== key), r => join(':', [r.protocol, r.from, r.to, r.host, r.inside, hexenc(r.name)]));
    return { feedback: store('forwards', join(',', rest), _('Rule removed. The port closes within a few seconds.')) };
}

// The router's address on the provider's side. Nobody outside can reach one
// that the provider shares between customers (RFC 6598) or a private one.
function outside() {
    let at = null, address = null;
    for (let line in split(output('ip -4 addr show').text, '\n')) {
        let link = match(line, /^[0-9]+: ([^:@ ]+)/), x = match(line, /^ +inet ([0-9.]+)/);
        if (link) at = link[1];
        else if (x && match(at ?? '', /^(ppp-wan|pon0(\.[0-9]+)?)$/)) address = x[1];
    }
    if (!address) return {};
    let part = map(split(address, '.'), item => +item);
    let shared = part[0] == 100 && part[1] >= 64 && part[1] < 128;
    let inner = part[0] == 10 || (part[0] == 172 && part[1] >= 16 && part[1] < 32) || (part[0] == 192 && part[1] == 168);
    return { address, shared, inner };
}

return {
    kept, devices, types: seen.types, type_of, days, hours, chosen_hours, name_servers, servers, forwards, protocols, span, outside, colons, home,
    apply_devices: function() { include('devices', update_devices()); },
    apply_forwards: function() { include('forwards', update_forwards()); }
};
