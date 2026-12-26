// SPDX-License-Identifier: GPL-2.0-only
// The Connection page: the history in plain words, a test in steps and the
// text file for whoever helps. The test and the file start only by a button.
const fs = require('fs');
const events = require('luci.ufevents');
require('luci.ufwords');
const pon = '/sys/class/net/pon0/';
const web = 'example.com';		// Kept by IANA for examples like this one

function read(path, size) {
    return trim(fs.readfile(path, size ?? 4096) ?? '');
}

function traffic() {
    let rx = read(pon + 'statistics/rx_bytes'), tx = read(pon + 'statistics/tx_bytes');
    return match(rx, /^[0-9]+$/) && match(tx, /^[0-9]+$/) ? { rx: +rx, tx: +tx, time: events.uptime() } : null;
}

function amount(bytes) {
    for (let unit in [ 'B', 'kB', 'MB', 'GB' ]) {
        if (bytes < 1000) return sprintf(unit == 'B' || bytes >= 100 ? '%.0f %s' : '%.1f %s', bytes, unit);
        bytes /= 1000.0;
    }
    return sprintf('%.2f TB', bytes);
}

function lasting(seconds) {
    let s = int(seconds), d = int(s / 86400), h = int(s / 3600) % 24, m = int(s / 60) % 60;
    return d ? sprintf(_('%d d %d h'), d, h) : h ? sprintf(_('%d h %d min'), h, m) : m ? sprintf(_('%d min'), m) : sprintf(_('%d s'), s);
}

// The date of an event, once a time server has set the clock.
function clock_time() {
    return fs.stat('/tmp/uf-clock') ? time() : null;
}

function moment(now, ago) {
    if (now == null) return '';
    let x = localtime(int(now - ago));
    return sprintf(_('%1$d-%2$02d-%3$02d %4$02d:%5$02d'), x.year, x.mon, x.mday, x.hour, x.min);
}

const again = () => _('The router tries again by itself.');
const report = () => _('If it keeps happening, download the diagnostics from this page and ask for help.');
// Title, likely meaning, and what the owner can do.
const stops = {
    signal: () => [ _('Fiber signal lost'), _('The light from the provider was missing or could not be read. Common causes are a loose or bent fiber, a power cut or work at the provider.'),
        _('Check that the green or blue plug is fully in and that the cable has no tight bend. Clean plugs only with proper tools.') ],
    burst: () => [ _('Laser turned off by its own alarm'), _('The laser chip reported a problem while sending, so the router turned it off at once.') + ' ' + again(), report() ],
    deactivated: () => [ _('Taken off the line by the provider'), _('The equipment of the provider told this router to leave the line. That can be maintenance, or a serial number or GPON password that it does not accept.') + ' ' + again(),
        _('If it keeps happening, ask the provider if the serial number and the GPON password are registered.') ],
    disabled: () => [ _('Blocked by the provider'), _('The equipment of the provider ordered this serial number to stay dark.'),
        _('Only the provider can lift this. Call with the serial number shown on the Internet page.') ],
    activation: () => [ _('The provider did not complete the registration in time'), _('The router reads the fiber, but the registration did not finish.') + ' ' + again(),
        _('Ask the provider if this serial number and GPON password are registered.') ],
    omcc: () => [ _('Management channel of the provider lost'), _('The provider configures the router over this channel. It can stop when the provider restarts or changes its equipment.') + ' ' + again(), report() ],
    watchdog: () => [ _('Laser turned off by the time limit'), _('The router did not see the line working in time, so it turned the laser off to be safe.') + ' ' + again(), report() ]
};
const calls = {
    '8': () => [ _('No answer from the PPPoE server'), _('The router called on the saved VLAN and got no usable answer.'),
        _('Check the VLAN on the Internet page. If it worked before, the provider may have a problem: wait or call.') ],
    '10': () => [ _('The PPPoE call failed'), _('The server answered, but the two sides did not agree on the connection.'), report() ],
    '19': () => [ _('Wrong PPPoE username or password'), _('The provider refused the login. The router asks again every minute.'),
        _('Type the username and the password again on the Internet page.') ]
};
const downs = {
    light: () => [ _('Internet lost with the fiber'), _('The laser stopped at the same moment. The entry about it has the cause.') ],
    service: () => [ _('Internet lost, the provider changed the service'), _('The laser did not stop, but the internet service of the provider was gone or renewed.') ],
    lease: () => [ _('Internet lost, the address ended'), _('The provider took the address back or did not renew it.') ],
    renew: () => [ _('Internet lost while the address changed'), _('The provider gave another address, and it took long to work.') ],
    stop: () => [ _('Internet connection closed'), _('By an order on the panel, or because the router was restarting.') ],
    crash: () => [ _('Internet lost, the internet client was interrupted'), _('The router started it again.'), report() ],
    fault: () => [ _('Internet lost, a check in the router failed'), _('The router closed the connection to be safe and starts it again.'), report() ]
};
const owner = {
    save: () => _('Provider details saved on the panel'),
    erase: () => _('Provider details erased on the panel'), reconnect: () => _('Reconnect pressed on the panel')
};

function words(e) {
    let a = e.args, x;
    switch (e.code) {
    case 'boot': return a[0] == 'planned' ? [ 'idle', _('The router restarted at the planned time'), _('As chosen on the Restart page.') ] : [ 'idle', _('The router started') ];
    case 'lost': return [ 'idle', _('The history begins here'), _('What came before is lost, and the sums start here too.') ];
    case 'owner': return [ 'idle', owner[a[0]]?.() ];
    case 'line':
        return a[0] == 'up' ? [ 'good', _('Registered with the provider'), _('The provider accepted the router on the fiber.') ] :
            [ 'busy', _('Registration with the provider lost'), _('The laser is on and registers again.') ];
    case 'laser':
        if (a[0] == 'on') return [ 'good', _('The router turned on the laser') ];
        if (a[0] == 'refused') return [ 'bad', _('The laser did not turn on'), _('The fiber driver refused the order. The router tries again within a minute.'), report() ];
        return [ 'bad', a[0] == 'stuck' ? _('The driver could not confirm that the laser is off') : _('The laser stopped'), _('The router checks again within a minute.'), report() ];
    case 'stop':
        x = stops[a[0]]?.() ?? [ _('Laser turned off by a check in the router'), sprintf(_('The check is called "%s".'), a[0]) + ' ' + again(), report() ];
        return [ 'bad', a[1] == '5' ? x[0] : sprintf(_('%s while registering'), x[0]), x[1], x[2] ];
    case 'up':
        return [ 'good', _('Internet connected'), sprintf(a[1] == '0' ? _('By %s, without a VLAN.') : _('By %s on VLAN %s.'), a[0] == 'pppoe' ? 'PPPoE' : 'DHCP', a[1]) ];
    case 'down':
        if (a[0] == 'ppp') {
            x = a[1] == '15' ? _('The server of the provider stopped answering.') : a[1] == '19' ? _('The provider refused the login.') :
                _('The fiber stayed connected. The server of the provider closed the session or stopped answering. Some providers do this once a day.');
            return [ 'bad', _('Internet lost, the PPPoE session ended'), x + ' ' + _('The router calls again.') ];
        }
        x = downs[a[0]]?.();
        return x ? [ a[0] == 'stop' ? 'idle' : 'bad', ...x ] : null;
    case 'net':
        switch (a[0]) {
        case 'silent': return [ 'bad', _('No answer to the request for an address (DHCP)'), _('The provider sent no address on this VLAN.') + ' ' + again(),
            _('Check the VLAN, and that the provider really uses DHCP and not PPPoE.') ];
        case 'service': return [ 'bad', _('The service of the provider does not match the saved VLAN'), null, _('Open the Internet page. It shows what the provider delivered.') ];
        case 'address': return [ 'idle', _('The provider gave the router another address'), _('Games, calls and downloads that were open may have stopped.') ];
        case 'fault': return [ 'bad', _('The internet client stopped with an error'), _('It starts again after a few seconds.'), report() ];
        case 'call':
            x = calls[a[1]]?.() ?? [ _('The PPPoE call failed'), sprintf(_('The program that calls ended with code %s.'), a[1]) + ' ' + again(), report() ];
            return [ 'bad', ...x ];
        }
    }
    return null;
}

// Everything that the page shows. A line that this image does not know is left out.
function view() {
    let s = events.read(), sum = events.totals(s), list = [], now = clock_time();
    let state = require('luci.controller.ufnet').status().summary, online = !!state.address || state.level == 'good';
    for (let i = length(s.list) - 1; i >= 0; i--) {
        let e = s.list[i], text = words(e);
        if (!text?.[1]) continue;
        push(list, { level: text[0], title: text[1], why: text[2], act: text[3], n: e.n, ago: lasting(sum.now - e.last), date: moment(now, sum.now - e.last),
            first: e.n > 1 ? lasting(sum.now - e.first) : null });
    }
    let since = sum.ever && online == sum.online ? lasting(sum.now - sum.since) : null;
    return { state, online, since, sum, list, clock: moment(now, 0),
        sentence: sprintf(!since ? '%s.' : online ? _('%s for %s.') : _('%s. Offline for %s.'), state.headline, since) };
}

// What the driver tells about the line itself. It has no optical level and no
// count of bit errors, only these alarms and sums.
function line() {
    let x = match(read(pon + 'onu_channel'), / los=([01]) lof=([01]) lom=([01]) fec=([01]) rx_crc=([0-9]+) /);
    let g = match(read(pon + 'onu_gtc'), /^gtc=v1 o5=([0-9]+) to1=([0-9]+) /), out = [];
    let alarm = (v) => v == '1' ? _('Active now') : _('Not active');
    if (x) push(out, [ _('No light (LOS)'), alarm(x[1]) ], [ _('No frame (LOF)'), alarm(x[2]) ], [ _('No multiframe (LOM)'), alarm(x[3]) ],
        [ _('Error correction (FEC)'), x[4] == '1' ? _('In use by the provider') : _('Not in use') ], [ _('Frames with a wrong checksum'), x[5] ]);
    if (g) push(out, [ _('Registrations since power-on'), g[1] ], [ _('Registrations out of time'), g[2] ]);
    return out;
}

// A program with a limit on its time and on the length of its answer. The
// shell turns into the program, so that nothing is left when the time is over.
function run(program, seconds, question) {
    const ask = '/tmp/uf-events/ask', answer = '/tmp/uf-events/answer';
    fs.unlink(ask);
    fs.unlink(answer);
    fs.writefile(ask, question ?? '');
    system('ulimit -f 32; exec ' + program + ' <' + ask + ' >' + answer + ' 2>/dev/null', seconds * 1000);
    let text = fs.readfile(answer, 4096) ?? '';
    fs.unlink(ask);
    fs.unlink(answer);
    return text;
}

function lookup() {
    let text = run('nslookup -type=a ' + web, 5), found = [];
    // The first address is the one of the server that was asked.
    for (let part in slice(split(text, /\nName:/), 1)) {
        for (let line in split(part, '\n')) {
            let x = match(line, /^Address[ 0-9]*:[ \t]*([0-9]{1,3}([.][0-9]{1,3}){3})$/);
            if (x && index(found, x[1]) < 0) push(found, x[1]);
            if (length(found) == 2) return found;
        }
    }
    return found;
}

function fetch(address) {
    let answer = run('nc ' + address + ' 80', 5, 'GET / HTTP/1.1\r\nHost: ' + web + '\r\nConnection: close\r\n\r\n');
    return !!match(answer, /^HTTP\/1[.][01] [1-5][0-9][0-9]/);
}

// The steps in their order, up to the first that fails.
function steps() {
    let net = require('luci.controller.ufnet').status(), found, out = [];
    let step = (name, good, yes, no) => {
        push(out, { name, level: good ? 'good' : 'bad', text: good ? yes : no });
        return good;
    };
    let lit = net.line, on = lit?.on && lit.state != 'ended' && lit.state != 'stuck';
    let dark = match(read(pon + 'onu_channel'), / los=1 /);
    if (!step(_('Light'), on && !dark && lit.state != 'waiting', _('The laser is on and the fiber has a signal.'),
        !lit ? _('The fiber driver did not answer. Try again in a moment.') : !on ? _('The laser is off. The router turns it on by itself.') :
        _('No usable light from the provider. Check the fiber plug and the cable. If they look fine, call the provider.'))) return out;
    if (!step(_('Registration'), lit.phase == 5, _('The provider accepted the router.'),
        sprintf(_('The provider has not accepted the router yet (O%d). Wait a minute and test again. If it stays, ask the provider if the serial number and the GPON password are registered.'), lit.phase))) return out;
    let grant = net.net.grant;
    if (!step('VLAN', net.data?.vlan && grant && !net.problem, _('The provider delivers the internet service.'),
        !net.data?.vlan ? _('No provider details are saved. Fill them in on the Internet page.') :
        net.problem ?? _('The provider has not delivered a service yet. Wait a minute and test again, then call the provider.'))) return out;
    if (!step(_('Address'), net.summary.address, _('The provider gave the router an address.'),
        (net.net.phase ?? _('The router has no address yet.')) + ' ' + (net.data.login ? _('Check the PPPoE username and password.') :
        _('Check the VLAN, and that the provider uses DHCP.')))) return out;
    found = lookup();
    if (!step(_('Names (DNS)'), length(found), _('The name servers of the provider answer.'),
        _('The connection is up, but the name servers of the provider did not answer. Press Reconnect. If it stays, call the provider.'))) return out;
    step(_('Web'), fetch(found[0]) || (length(found) > 1 && fetch(found[1])), _('A page on the internet answered. The internet works from this router.'),
        _('Names work, but the test page did not answer. The problem may be beyond the provider. Test again in a few minutes.'));
    return out;
}

function test() {
    events.read();		// Makes the folder if it is not there
    let lock = fs.open('/tmp/uf-events/test', 'w', 0600);
    if (!lock?.lock('xn')) return null;
    let out = steps();
    lock.close();
    return out;
}

// ---- The file for whoever helps ----

// Only these words of each file of the driver leave the router, and only with
// values that look like a number or a short word.
const attributes = {
    onu_status: 'serial mac mode rst_done soft_rst driver_tx registration', onu_service: 'service phase omcc ext sync rx tx tcont gem iw lock live',
    onu_guard: 'guard last phase trips', onu_gtc: 'gtc o5 to1 polled irq_faults',
    onu_channel: 'channel state superframe los lof lom fec rx_crc tx_checks us_fec normal_empty urgent_empty suppression',
    onu_dma: 'dma rx tx stalled stale recovered expired', onu_data: 'data posted completed discarded pending busy faults',
    onu_ingress: 'ingress accepted stale inactive rejected', onu_vlans: 'live untagged other',
    onu_provision: 'provision handoff mapper untagged vlans',
    onu_binding: 'binding epoch revision generation state onu_id omcc_gem alloc_id tcont gem queue_us queue_ds omci encrypted untagged vlans',
    onu_offers: 'offers connections open vlans lost',
    onu_wan: 'wan vid ifindex generation allowed up carrier ipv4 stale', onu_handoffs: 'handoffs generation',
    onu_storage: 'state generation', onu_optics: 'state calibration',
    onu_preflight: 'serial mac lane mode reset clock_stop override125 burst_override digital_controls controller_state_code clock_lock physical_tx driver_tx registration'
};

function attribute(name) {
    let known = split(attributes[name], ' '), out = [];
    for (let word in split(replace(read(pon + name), '\n', ' '), ' ')) {
        let x = match(word, /^([a-z0-9_]+)=(.*)$/);
        if (match(word, /^[0-9]{1,4}(:[0-9]{1,10}){5}$/) || match(word, /^[0-9]{1,4}=[0-9]{1,10}$/)) push(out, word);
        else if (x && index(known, x[1]) >= 0)
            push(out, x[1] + '=' + (match(x[2], /^([a-z]{1,14}|v[0-9]|-?[0-9]{1,10}|0x[0-9a-f]{1,8}|[?-]|[0-9]{1,4}(,[0-9]{1,4}){1,17})$/) ||
                (x[1] == 'epoch' && match(x[2], /^[0-9]{1,20}$/)) ? x[2] : '[hidden]'));
    }
    return join(' ', out);
}

function output(command) {
    let from = fs.popen(command + ' 2>/dev/null', 'r');
    let text = from?.read('all') ?? '';
    from?.close();
    return text;
}

// Everything on this router that must not leave it, for a search in free text.
function secrets() {
    let out = [], put = (v) => { if (type(v) == 'string' && length(v = trim(v))) push(out, v); };
    let get = (name) => replace(output('uf-settings get ' + name), /\n$/, '');
    for (let name in [ 'serial', 'mac', 'user', 'secret' ]) put(get(name));
    let label = get('label'), slid = get('slid-raw');
    put(label);
    put(hexdec(label));
    put(replace(slid, /[^!-~]/g, ''));
    put(hexenc(slid));
    for (let item in split(get('vlans'), ',')) put(hexdec(split(item, ':')[2] ?? ''));
    for (let item in split(get('devices'), ',')) put(hexdec(split(item, ':')[2] ?? ''));
    for (let item in split(get('forwards'), ',')) put(hexdec(split(item, ':')[5] ?? ''));
    let more = require('luci.ufextra').load();
    for (let word in [ more?.ddns?.host, more?.ddns?.user, more?.tunnel?.host, more?.tunnel?.peer ]) put(word);
    for (let peer in more?.home?.peers ?? []) put(peer.name);
    for (let word in split(read(pon + 'onu_identity'), ' ')) put(word);
    for (let word in split(fs.readfile('/tmp/uf-pppoe/login', 256) ?? '', '\n')) put(word);
    put(fs.readfile('/etc/uf-field/passphrase', 256));
    for (let path in fs.glob('/sys/class/net/*/address')) put(read(path));
    for (let row in split((fs.readfile('/tmp/dhcp.leases', 65536) ?? '') + (fs.readfile('/tmp/dhcp.guests', 65536) ?? ''), '\n'))
        for (let word in slice(split(row, ' '), 1)) put(word);
    let c = require('uci').cursor();
    for (let name in [ 'wireless', 'system', 'dhcp' ]) {
        c.load(name);
        for (let section, all in c.get_all(name) ?? {})
            for (let option in [ 'ssid', 'key', 'key1', 'key2', 'key3', 'key4', 'sae_password', 'macaddr', 'bssid', 'mac', 'name', 'hostname' ]) {
                let v = all[option];
                for (let one in type(v) == 'array' ? v : [ v ]) put(one);
            }
    }
    // The serial number also travels as text with four letters in hexadecimal.
    for (let v in [ ...out ]) {
        let x = match(v, /^([A-Za-z]{4})([0-9A-Fa-f]{8})$/);
        if (x) push(out, hexenc(x[1]) + x[2], x[2]);
    }
    return uniq(filter(out, v => !match(v, /^[*:0-]*$/)));
}

const bare = (text) => replace(lc(text), /[^a-z0-9\n]+/g, '');

// Replace a private word, in capitals or not. A short one only where it stands
// alone, or nothing would be left of the text.
function without(line, words, whole) {
    let low = lc(line), from;
    for (let v in words) {
        for (let at = index(low, v); at >= 0; at = index(substr(low, from), v), at = at < 0 ? at : at + from) {
            from = at + length(v);
            if (whole && match((at ? substr(low, at - 1, 1) : '') + ' ' + substr(low, from, 1), /[a-z0-9]/)) continue;
            line = substr(line, 0, at) + '[private]' + substr(line, from);
            low = lc(line);
            from = at + 9;
        }
    }
    return line;
}

// Whatever looks like an address, a key or a login, even one that this router
// does not know as its own.
const looks = [
    [ /((pass|psk|secret|login|ssid|token|session|cookie|serial|slid|name|user|key|auth)[a-z_ -]{0,12}["']?[ ]?[=:])[^\n]*/gi, '$1 [hidden]' ],
    [ /"[^"\n]*"?/g, '[quoted]' ],
    [ /[^ \n]+@[^ \n]+/g, '[login]' ],
    [ /[$][0-9a-z]+[$][^ \n]+/g, '[hash]' ],
    [ /[0-9a-f]{1,2}([:.-][0-9a-f]{1,2}){5,}/gi, '[mac]' ],
    [ /[0-9a-f]{4}[.][0-9a-f]{4}[.][0-9a-f]{4}/gi, '[mac]' ],
    [ /[0-9a-f]{0,4}(:[0-9a-f]{0,4}){3,}/gi, '[ipv6]' ],
    [ /[0-9a-f]{1,4}::[0-9a-f]{0,4}/gi, '[ipv6]' ],
    [ /[0-9]{1,3}([.][0-9]{1,3}){3}/g, '[ip]' ],
    [ /(0x)?[0-9a-f]{2}([ ,]+(0x)?[0-9a-f]{2}){3,}/gi, '[bytes]' ],
    [ /[0-9a-f]{10,}/gi, '[hex]' ],
    [ /[a-z]{4}[0-9a-f]{8}/gi, '[serial]' ]
];

// First the known words, then every line that still holds one of them in
// another spelling, and last what only looks private.
function masked(text, known) {
    let exact = [], short = [], loose = [], hidden = 0, out = [];
    for (let v in known) {
        push(length(v) < 4 ? short : exact, lc(v));
        for (let form in [ bare(v), lc(hexenc(v)), bare(b64enc(v)) ])
            if (length(form) >= 4) push(loose, form);
    }
    text = replace(text, /[^\n -~]/g, '?');
    // Most words are nowhere in the text. Only the others are worth the time.
    let low = lc(text), all = bare(text);
    exact = sort(filter(uniq(exact), v => index(low, v) >= 0), (a, b) => length(b) - length(a));
    short = filter(uniq(short), v => index(low, v) >= 0);
    loose = filter(uniq(loose), v => index(all, v) >= 0);
    for (let line in split(text, '\n')) {
        if (length(exact)) line = without(line, exact);
        if (!length(loose)) { push(out, line); continue; }
        let plain = bare(line), hide = false;
        for (let word in loose)
            if (index(plain, word) >= 0) { hide = true; break; }
        if (hide) hidden++;
        else push(out, line);
    }
    text = join('\n', out);
    for (let rule in looks) text = replace(text, rule[0], rule[1]);
    if (length(short)) text = join('\n', map(split(text, '\n'), line => without(line, short, true)));
    return { text, hidden };
}

function report_file() {
    let s = events.read(), sum = events.totals(s), known = secrets(), net = require('luci.controller.ufnet').status(), l = net.line;
    let out = [ 'UF-WIFI diagnostics', 'Made on the router by its owner. Private data is left out or replaced by words in [brackets].' ];
    let part = (title, ...rows) => push(out, '', '== ' + title + ' ==', ...rows);
    let rows = split(read('/proc/meminfo'), '\n');
    part('Router', 'image: ' + read('/etc/uf-image'), 'kernel: ' + read('/proc/sys/kernel/osrelease') + ' ' + read('/proc/sys/kernel/version'),
        'uptime: ' + sum.now + ' s', 'load: ' + read('/proc/loadavg'), 'clock: ' + (moment(clock_time(), 0) || 'not set yet'),
        ...filter(rows, v => match(v, /^(MemTotal|MemFree|MemAvailable|Shmem|Slab|SUnreclaim): +[0-9]+ kB$/)));
    part('Connection', net.summary.headline, ...map(net.summary.steps, v => v.name + ': ' + v.level + ', ' + v.text),
        'address: ' + (net.summary.address?.kind ?? 'none'),
        sprintf('interruptions: %d, offline %d s, last 24 h: %d, offline %d s', sum.all.drops, sum.all.offline, sum.day.drops, sum.day.offline));
    part('Driver', ...map(keys(attributes), v => v + ': ' + (attribute(v) || 'no reading')),
        'laser: ' + (!l ? 'no reading' : sprintf('state=%s error=%d ended=%d restarts=%d releases=%d registration=%d',
            l.state, l.error, l.ended, l.restarts, l.releases, l.phase)));
    part('Interfaces (bytes, packets, errors, dropped: received, then sent)');
    for (let row in split(fs.readfile('/proc/net/dev', 16384) ?? '', '\n')) {
        let x = split(trim(row), /[: ]+/);
        if (match(x[0], /^(pon0([.][0-9]+)?|ppp-wan|br-lan|br-guest|phy0-ap[01]|lan[1-4]|eth0)$/) && length(x) > 12)
            push(out, join(' ', [ x[0], ...slice(x, 1, 5), ...slice(x, 9, 13) ]));
    }
    part('History (seconds since power-on, times, event)', ...map(s.list, e =>
        sprintf('%.0f%s x%d %s %s', e.first, e.n > 1 ? '-' + sprintf('%.0f', e.last) : '', e.n, e.code, join(' ', e.args))));
    // The names and addresses of devices are in the lines of other programs.
    rows = filter(split(output('logread -l 500'), '\n'), v => match(v, / (kernel|pppd|procd|netifd|init|ntpd|uf-[a-z]+)(\[[0-9]+\])?: /));
    let log = masked(join('\n', rows), known), kernel = masked(output('dmesg 2>/dev/null | tail -n 300'), known);
    part('System log', log.text, '(' + log.hidden + ' lines left out)');
    part('Kernel log', kernel.text, '(' + kernel.hidden + ' lines left out)');
    return join('\n', out) + '\n';
}

return {
    traffic, amount, lasting, view, line, test, masked, secrets, attribute, report_file,
    apply: function() {
        let action = http.formvalue('action'), result = null, feedback = null;
        if (action === 'reconnect') feedback = require('luci.controller.ufnet').reconnect();
        else if (action === 'test') {
            result = test();
            if (!result) feedback = [ false, _('A test is already running. Wait a few seconds.') ];
        } else feedback = [ false, _('Invalid option.') ];
        include('connection', { feedback, result });
    },
    download: function() {
        // For whoever helps, so its few words stay in English.
        _ = (text) => text;
        let text = report_file();
        http.prepare_content('text/plain; charset=UTF-8');
        http.header('Content-Disposition', 'attachment; filename="uf-wifi-diagnostics.txt"');
        http.header('Cache-Control', 'no-store');
        http.header('X-Content-Type-Options', 'nosniff');
        http.write(text);
    }
};
