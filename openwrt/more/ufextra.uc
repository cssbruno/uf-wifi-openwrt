// SPDX-License-Identifier: GPL-2.0-only
// The options that the pages added after the first ones share: VPN, name server
// on the router, usage, limits, extra networks and so on. Flash keeps them in
// two fields as JSON, "extras" for everything and "keys" for the secrets.
// "clean" decides what counts. What it does not know, or finds malformed, is
// off, so a damaged or foreign file never turns into a half-valid rule.
const fs = require('fs');
const saved = require('luci.ufsaved');
const sockets = [ 'lan1', 'lan2', 'lan3', 'lan4' ];
const roles = [ 'home', 'guest', 'smart', 'tv', 'spare' ];
const longest = 3000;			// Of the JSON, so that its base64 fits a field
const most = { peers: 8, limits: 16, tunnel: 16, domains: 40, looks: 6 };
// What a light on the front can show: nothing, always on or blinking, the internet,
// no internet, the Wi-Fi, the guest network, a VPN in use, the backup in use.
const shows = '012inwgvb', lamps = 6;

// DNS over TLS: address, second address for plain use, and the name to prove.
const secure = {
    cloudflare: [ 'Cloudflare', '1.1.1.1', 'cloudflare-dns.com' ],
    quad9: [ 'Quad9', '9.9.9.9', 'dns.quad9.net' ],
    google: [ 'Google', '8.8.8.8', 'dns.google' ],
    adguard: [ 'AdGuard', '94.140.14.14', 'dns.adguard-dns.com' ]
};
const providers = { duckdns: 'DuckDNS', noip: 'No-IP', dynu: 'Dynu' };

const object = (x) => type(x) == 'object' ? x : {};
const array = (x) => type(x) == 'array' ? x : [];
const text = (x) => type(x) == 'string' ? x : '';
const number = (x, low, high, other) => type(x) == 'int' && x >= low && x <= high ? x : other;
const one_of = (x, list, other) => type(x) == 'string' && index(list, x) >= 0 ? x : other;

const is_key = (x) => !!match(text(x), /^[A-Za-z0-9+\/]{42}[AEIMQUYcgkosw048]=$/);
const is_mac = (x) => !!match(text(x), /^[0-9a-f][02468ace][0-9a-f]{10}$/);
const is_time = (x) => !!match(text(x), /^([01][0-9]|2[0-3])[0-5][0-9]$/);
const is_look = (x) => !!match(text(x), /^[012inwgvb]{6}$/);
const is_label = (x) => length(text(x)) > 0 && length(x) <= 40 && !match(x, /[[:cntrl:]]/);

// Letters, digits, "-" and dots between them. It goes into files of programs.
function is_host(x) {
    if (length(text(x)) < 3 || length(x) > 120 || !match(x, /^[a-z0-9.-]+$/) || index(x, '.') < 0) return false;
    for (let part in split(x, '.'))
        if (!length(part) || length(part) > 63 || match(part, /^-|-$/)) return false;
    return true;
}

function is_address(x) {
    let part = match(text(x), /^([0-9]{1,3})\.([0-9]{1,3})\.([0-9]{1,3})\.([0-9]{1,3})$/);
    if (!part) return false;
    for (let i = 1; i < 5; i++) if (+part[i] > 255 || part[i] !== '' + +part[i]) return false;
    return +part[1] > 0 && +part[1] < 224 && +part[1] != 127;
}

// The home's own networks, 192.168.56.0/21, and nothing else may be there.
const is_ours = (x) => { let part = match(text(x), /^192\.168\.([0-9]+)\./); return !!part && +part[1] >= 56 && +part[1] < 64; };

function clean(from) {
    from = object(from);
    let home = object(from.home), ddns = object(from.ddns), dns = object(from.dns), queue = object(from.queue);
    let month = object(from.month), tunnel = object(from.tunnel), lights = object(from.lights), ports = object(from.ports);
    let out = {
        home: { on: home.on === true, port: number(home.port, 1024, 65535, 51820), peers: [] },
        ddns: { kind: providers[text(ddns.kind)] ? ddns.kind : '', host: is_host(ddns.host) ? ddns.host : '',
            user: match(text(ddns.user), /^[!-9;-~]{1,60}$/) ? ddns.user : '' },
        dns: { secure: secure[text(dns.secure)] ? dns.secure : '', ads: dns.ads === true, names: dns.names === true,
            block: slice(filter(array(dns.block), is_host), 0, most.domains), allow: slice(filter(array(dns.allow), is_host), 0, most.domains) },
        queue: { on: queue.on === true, down: number(queue.down, 1, 2000, 0), up: number(queue.up, 1, 2000, 0) },
        meter: from.meter === true, limits: {}, quality: from.quality !== false,
        month: { day: number(month.day, 1, 28, 1), limit: number(month.limit, 1, 100000, 0) },
        ports: {}, smart: from.smart === true, tv: number(from.tv, 1, 4083, 0),
        tunnel: { on: tunnel.on === true, address: is_address(tunnel.address) && !is_ours(tunnel.address) ? tunnel.address : '',
            peer: is_key(tunnel.peer) ? tunnel.peer : '', host: is_host(tunnel.host) || is_address(tunnel.host) ? tunnel.host : '',
            port: number(tunnel.port, 1, 65535, 51820), dns: is_address(tunnel.dns) ? tunnel.dns : '',
            devices: slice(filter(array(tunnel.devices), is_mac), 0, most.tunnel) },
        totp: from.totp === true, signer: match(text(from.signer), /^RW[A-Za-z0-9+\/]{54}$/) ? from.signer : '',
        lights: { mode: '', night: '', from: is_time(lights.from) ? lights.from : '2200', to: is_time(lights.to) ? lights.to : '0700', looks: {}, names: [] },
        portal: from.portal === true
    };
    // "mode" is for the day and "night" for the hours from "from" to "to", or empty.
    for (let id, look in object(lights.looks)) {
        look = object(look);
        if (length(out.lights.looks) < most.looks && match(id, /^p[1-9]$/) && is_label(look.name) && is_look(look.show))
            out.lights.looks[id] = { name: look.name, show: look.show };
    }
    let known = (x) => x === 'on' || x === 'off' || !!out.lights.looks[text(x)];
    let mode = text(lights.mode);
    if (mode) out.lights.mode = known(mode) ? mode : 'on';
    if (mode && known(lights.night)) out.lights.night = lights.night;
    if (mode === 'night') out.lights.night = 'off';
    if (length(filter(array(lights.names), is_label)))
        for (let i = 0; i < lamps; i++) out.lights.names[i] = is_label(lights.names[i]) ? lights.names[i] : '';
    let taken = {};
    for (let p in array(home.peers)) {
        p = object(p);
        if (length(out.home.peers) == most.peers || !is_key(p.key) || !is_label(p.name) || !number(p.at, 2, 254, 0) || taken[p.at] || taken[p.key]) continue;
        taken[p.at] = taken[p.key] = true;
        push(out.home.peers, { name: p.name, key: p.key, at: p.at });
    }
    for (let mac, pair in object(from.limits))
        if (is_mac(mac) && length(out.limits) < most.limits && type(pair) == 'array') {
            let down = number(pair[0], 1, 1000, 0), up = number(pair[1], 1, 1000, 0);
            if (down || up) out.limits[mac] = [ down, up ];
        }
    // Someone has to reach the panel by cable, so one socket always stays at
    // home. Television and the other internet connection take one socket each.
    let used = {}, left = 4;
    for (let name in sockets) {
        let role = one_of(ports[name], roles, 'home');
        if ((role == 'tv' && (used.tv || !out.tv)) || (role == 'spare' && used.spare) || (role == 'smart' && !out.smart) || (role != 'home' && left == 1)) role = 'home';
        if (role != 'home') left--;
        used[role] = true;
        out.ports[name] = role;
    }
    // Without all of it there is no tunnel.
    let t = out.tunnel;
    if (!t.address || !t.peer || !t.host) t.on = false;
    if (!out.queue.down || !out.queue.up) out.queue.on = false;
    return out;
}

function clean_keys(from) {
    from = object(from);
    let out = {};
    for (let name in [ 'home', 'tunnel', 'shared' ]) if (is_key(from[name])) out[name] = from[name];
    if (match(text(from.ddns), /^[!-~]{1,100}$/)) out.ddns = from.ddns;
    if (match(text(from.totp), /^[A-Z2-7]{32}$/)) out.totp = from.totp;
    return out;
}

// null if the flash does not answer. An unset field is no error.
function field(name) {
    let from = fs.popen('uf-settings get ' + name + ' 2>/dev/null', 'r');
    let raw = trim(from?.read('all') ?? '');
    if (from?.close() === 0) {
        try { return json(b64dec(raw)); } catch (e) { return {}; }
    }
    return system('uf-settings status > /dev/null 2>&1') === 0 ? {} : null;
}

const load = () => { let raw = field('extras'); return raw == null ? null : clean(raw); };
const keys_of = () => { let raw = field('keys'); return raw == null ? null : clean_keys(raw); };

// "options" and "secrets" are whole objects, as "load" and "keys" gave them. This
// is how the flash keeps them, or null if they do not fit.
function pack(options, secrets) {
    let fields = {};
    if (options) {
        let body = sprintf('%J', clean(options));
        if (length(body) > longest) return null;
        fields.extras = b64enc(body);
    }
    if (secrets) {
        let body = clean_keys(secrets);
        fields.keys = length(body) ? b64enc(sprintf('%J', body)) : '';
    }
    return fields;
}

const fits = (options) => pack(options) != null;

function store(options, secrets) {
    let fields = pack(options, secrets);
    return !!fields && saved.save(fields);
}

function spare(o) {
    for (let name, role in o.ports) if (role == 'spare') return name;
    return null;
}

// Whether the devices at home ask this router for names.
const resolves = (o) => !!(o.dns.secure || o.dns.ads || o.dns.names || spare(o) || length(o.dns.block));

return { load, keys: keys_of, store, pack, fits, clean, clean_keys, resolves, spare, secure, providers, sockets, roles, most, shows, lamps, is_look,
    is_key, is_mac, is_host, is_address, is_label, is_ours, is_time };
