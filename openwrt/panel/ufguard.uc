// SPDX-License-Identifier: GPL-2.0-only
// The Security page: how the network is protected, what uf-guard has stopped
// and the owner's choices for it. The page changes nothing by itself: the
// password, the Wi-Fi and the ports have pages of their own.
const fs = require('fs');
const lan = require('luci.controller.uflan');
const extra = require('luci.ufextra');
const usual = 'fgilps';

// The choices in the order of the page: letter, title, explanation, and the
// counters that belong to it. The ones without counters open something.
const choices = () => [
    [ 'a', _('Ask before a new device gets internet'),
        _('Everything that is on your network now stays allowed. A new device joins the Wi-Fi, but has no internet until you allow it under Devices. It still reaches the devices at home.'), [ 'strangers' ] ],
    [ 'd', _('Only the chosen name servers'),
        _('Questions to other name servers go to the ones chosen under Devices / Name servers, for guests too. With a choice that blocks malware, no device gets around it by accident. A browser with its own encrypted DNS still can.'), [ 'names' ] ],
    [ 'f', _('Limit floods'),
        _('Holds back too many new connections (SYN and UDP floods) and pings, from a device at home and from the internet to an open port. A flood that fills the fiber itself can only be stopped by the provider.'), [ 'flood', 'knocks' ] ],
    [ 's', _('Shut out port scanners'),
        _('Whoever tries ten closed ports from the internet cannot reach your open ports for an hour.'), [ 'scans' ] ],
    [ 'i', _('Stop a device that attacks others'),
        _('A virus that spreads calls hundreds of addresses at the same port. The device then loses that port for ten minutes, and goes on with everything else.'), [ 'spread' ] ],
    [ 'b', _('Block dangerous networks'),
        _('No device reaches the networks that belong to criminals, and they do not reach your open ports. Uses the free DROP list of The Spamhaus Project, which the router fetches once a day.'), [ 'bad' ] ],
    [ 'l', _('Nobody can pretend to be the router'),
        _('Stops devices that give out false addresses to read what others send. Two devices on the same Wi-Fi talk through the radio, so between them it does not help.'), [ 'posing' ] ],
    [ 'p', _('Close the ways out that viruses use'),
        _('Windows file sharing, Telnet and direct mail delivery do not reach the internet. At home they go on working.'), [ 'ports' ] ],
    [ 'g', _('PPTP VPN'),
        _('PPTP passthrough, for old company VPNs, also with several devices at once. WireGuard, OpenVPN, IPsec and L2TP work without it.') ],
    [ 'x', _('FTP in active mode'),
        _('The FTP helper (ALG). Only for old programs that cannot use the passive mode. The server may open the agreed port of the device.') ],
    [ 't', 'TFTP',
        _('The TFTP helper (ALG), for equipment that loads its software from a server on the internet. At home TFTP works without it.') ],
    [ 'u', 'UPnP',
        _('Consoles, games and calls open the port that they need by themselves. A virus on a device can do that too, so turn it on only if something asks for it. Ports below 1024 stay closed, a device gets ports only for itself, and guests get none.') ]
];

// What the rules in use have counted since the router started, both families
// together, or null for a table that is not there.
function counted() {
    let from = fs.popen('nft list counters 2>/dev/null', 'r'), text = from?.read('all') ?? '', table = null, name = null, all = {}, seen = {};
    from?.close();
    for (let line in split(text, '\n')) {
        let x = match(line, /^table ([a-z0-9]+) ([a-z_]+)/);
        if (x) {
            table = x[2] === 'uf_guard' ? x[1] : null;
            if (table) seen[table] = true;
        }
        x = match(line, /^\tcounter ([a-z]+)/);
        if (x) name = x[1];
        x = match(line, /packets ([0-9]+) /);
        if (x && table && name) all[name] = (all[name] ?? 0) + +x[1];
    }
    return { all, home: !!seen.ip, frames: !!seen.bridge };
}

// The members of a set that empties by itself: [address or device, port, seconds left].
function members(family, name) {
    let from = fs.popen(`nft -j list set ${family} uf_guard ${name} 2>/dev/null`, 'r'), text = from?.read('all') ?? '', list = [];
    from?.close();
    try {
        for (let part in json(text).nftables)
            for (let e in part.set?.elem ?? []) {
                let value = e.elem?.val?.concat ?? [ e.elem?.val ];
                if (e.elem) push(list, [ value[0], value[1], e.elem.expires ]);
            }
    } catch (e) { }
    return list;
}

// Who is shut out at this moment, for the page and its buttons.
function blocked() {
    let names = {}, list = [];
    for (let d in lan.devices().list ?? []) names[d.mac] = d.name || d.says || '';
    let add = (kind, who, port, left, title, text) => push(list, { kind, who, port, title, text, minutes: +left / 60 + 1 });
    let device = (mac) => names[lc(replace(mac, /:/g, ''))] || mac;
    for (let family in [ 'ip', 'ip6' ])
        for (let x in members(family, 'shut'))
            add('shut', x[0], x[1], x[2], device(x[0]), sprintf(_('Called too many addresses at port %d. It may have a virus.'), x[1]));
    for (let x in members('bridge', 'snoops'))
        add('snoops', x[0], '', x[2], device(x[0]), _('Looked for all devices at home. Nothing was blocked. An app that finds devices does this too.'));
    for (let x in members('ip', 'scanners'))
        add('scanners', x[0], '', x[2], x[0], _('From the internet. Tried ten closed ports.'));
    return list;
}

// Forget it, with what led to it. An element that is gone by now is no error.
function release() {
    let x = split(http.formvalue('who') ?? '', '/'), kind = x[0], who = x[1] ?? '', port = x[2] ?? '';
    let mac = !!match(who, /^[0-9a-f]{2}(:[0-9a-f]{2}){5}$/), sets = [], value = who;
    if (kind === 'shut' && mac && match(port, /^[1-9][0-9]{0,4}$/)) {
        value = who + ' . ' + port;
        for (let family in [ 'ip', 'ip6' ]) push(sets, family + ' uf_guard shut', family + ' uf_guard pace');
    }
    else if (kind === 'snoops' && mac) sets = [ 'bridge uf_guard snoops', 'bridge uf_guard looks' ];
    else if (kind === 'scanners' && match(who, /^[0-9]{1,3}([.][0-9]{1,3}){3}$/)) sets = [ 'ip uf_guard scanners', 'ip uf_guard tries' ];
    else return [ false, _('Invalid option.') ];
    for (let set in sets) system(`nft 'delete element ${set} { ${value} }' 2>/dev/null`);
    return [ true, _('Released. If it does the same again, it comes back to the list.') ];
}

// The list of dangerous networks: how many, and its date.
function dangerous() {
    let x = match(fs.readfile('/tmp/uf-router/drop') ?? '', /^([0-9]+) ([0-9]+) ([0-9]+)\n$/);
    if (!x || !+x[1]) return _('No list yet. The router fetches it a few minutes after the internet works.');
    let day = localtime(+x[3]);
    return sprintf(_('%d networks, list of %s.'), +x[1] + +x[2], sprintf('%04d-%02d-%02d', day.year, day.mon, day.mday));
}

// Whether there is somewhere to send the questions that go elsewhere.
const fixed_servers = () => lan.name_servers().choice !== 'provider' || extra.resolves(extra.load() ?? extra.clean({}));

function status() {
    let kept = lan.kept('guard'), now = kept == null || kept === '' ? usual : kept, count = counted();
    let has = (key) => index(now, key) >= 0;
    let sum = (names) => { let n = 0; for (let name in names) n += count.all[name] ?? 0; return n; };
    let chosen = fixed_servers();
    return {
        broken: kept == null, refused: count.all.refused ?? 0,
        // Rules that could not be loaded must not look like protection.
        failed: kept != null && (!count.home || ((has('l') || has('i')) && !count.frames)),
        list: map(choices(), c => ({
            key: c[0], title: c[1], text: c[2], on: has(c[0]), waits: c[0] === 'd' && has('d') && !chosen,
            count: sum(c[3] ?? []), opens: !c[3], more: c[0] === 'b' && has('b') ? dangerous() : null
        }))
    };
}

// The state of everything else, with the page that changes it.
function checkup(state) {
    let wifi = require('luci.controller.ufwifi').status(), wrong = require('luci.ufgate').wrong();
    let own = lan.kept('panel'), open = lan.forwards(), devices = lan.devices(), list = [];
    let row = (level, title, text, path) => push(list, { level, title, text, path });
    if (own != null)
        row(own ? 'good' : 'busy', _('Panel password'), (own ? _('Your own') : _('Still the first one. Choose your own')) +
            (wrong ? ' · ' + sprintf(_('Wrong attempts: %d'), wrong.count) : ''), 'system/admin');
    if (wifi.radio)
        row(!wifi.on ? '' : wifi.security === 'open' ? 'bad' : wifi.short ? 'busy' : 'good', 'Wi-Fi',
            !wifi.on ? _('Off') : wifi.security === 'open' ? _('Without a password. Anyone nearby can join') :
            wifi.short ? _('Short password. Use 12 characters or more') :
            { wpa2: _('WPA2. WPA3 is stronger, if your devices know it'), both: 'WPA2 / WPA3', wpa3: 'WPA3' }[wifi.protection] ?? _('As set on the Wireless page'), 'network/wifi');
    if (wifi.guest?.on)
        row(wifi.guest.open ? 'bad' : 'good', _('Guest Wi-Fi'), wifi.guest.open ? _('Without a password. Anyone nearby can join') : _('Apart from your network'), 'network/wifi');
    row(state.failed ? 'bad' : 'good', _('Firewall'), state.failed ? _('Not all of it is working') : _('On (SPI). Only answers and your open ports get in'), null);
    if (open != null) {
        let lent = length(lan.lent());
        row(length(open) || lent ? 'busy' : 'good', _('Open ports'), (length(open) ? sprintf(_('%d. Remove the ones that you do not use'), length(open)) : lent ? '' : _('None')) +
            (lent ? (length(open) ? ' · ' : '') + sprintf(_('Opened by devices: %d'), lent) : ''), 'network/forwards');
    }
    let caught = filter(blocked(), x => x.kind !== 'scanners');
    if (length(caught)) row('bad', _('Suspicious devices'), sprintf(_('%d. See the list below'), length(caught)), null);
    if (devices.waiting) row('busy', _('Devices'), sprintf(_('Waiting for your permission: %d'), devices.waiting), 'network/devices');
    else if (devices.fresh) row('', _('Devices'), sprintf(_('New: %d'), devices.fresh), 'network/devices');
    row(state.failed ? '' : 'good', _('From the internet'), sprintf(_('Uninvited connections refused since the router started: %d'), state.refused), null);
    return list;
}

function save() {
    if (http.formvalue('action') === 'release') return release();
    if (http.formvalue('action') !== 'guard') return [ false, _('Invalid option.') ];
    let before = lan.kept('guard');
    if (before == null) return [ false, _('Router memory not responding. Nothing was changed.') ];
    let next = join('', filter([ 'a', 'b', 'd', 'f', 'g', 'i', 'l', 'p', 's', 't', 'u', 'x' ], key => http.formvalue('guard-' + key) === '1'));
    if (index(next, 'd') >= 0 && !fixed_servers())
        return [ false, _('Choose the name servers under Devices first. The ones from the provider can change.') ];
    let fields = { guard: next === usual ? '' : next || 'none' }, asked = index(before, 'a') >= 0, asks = index(next, 'a') >= 0;
    // Nobody who is here now gets cut off, least of all the owner.
    if (asks && !asked) fields.known = lan.everyone();
    else if (!asks && asked) fields.known = '';
    return lan.store(fields, _('Protections saved.') + (asks && !asked ? ' ' + _('Your devices stay allowed. The next new one has to wait for you.') : ''));
}

return {
    status, checkup, blocked, week: () => require('luci.controller.ufmore').week(),
    apply: function() { include('security', { feedback: save() }); }
};
