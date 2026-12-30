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
    let now = events.uptime();
    return now != null && match(rx, /^[0-9]+$/) && match(tx, /^[0-9]+$/) ? { rx: +rx, tx: +tx, time: now } : null;
}

function amount(bytes) {
    for (let unit in [ 'B', 'kB', 'MB', 'GB' ]) {
        if (bytes < 1000) return sprintf(unit == 'B' || bytes >= 100 ? '%.0f %s' : '%.1f %s', bytes, unit);
        bytes /= 1000.0;
    }
    return sprintf('%.2f TB', bytes);
}

function lasting(seconds) {
    if (seconds == null) return _('Reading unavailable');
    let s = int(seconds), d = int(s / 86400), h = int(s / 3600) % 24, m = int(s / 60) % 60;
    return d ? sprintf(_('%d d %d h'), d, h) : h ? sprintf(_('%d h %d min'), h, m) : m ? sprintf(_('%d min'), m) : sprintf(_('%d s'), s);
}

// Only a partial block without its original timestamps needs a range.
function bounds(day) {
    let span = (lo, hi) => lo == hi ? '' + lo : lo + '–' + hi;
    return sprintf(_('Interruptions %s · Offline %s s'), span(day.minDrops, day.maxDrops), span(day.minSeconds, day.maxSeconds));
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
    burst: () => [ _('GPON transmission alarm'), _('The GPON controller detected a transmission alarm and requested a stop.') + ' ' + again(), report() ],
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
    service: () => [ _('Internet service interrupted'), _('The router could not confirm what interrupted the service.') ],
    lease: () => [ _('Internet lost, the address ended'), _('The provider took the address back or did not renew it.') ],
    renew: () => [ _('Internet lost during renewal'), _('The router took at least a minute to renew the connection.') ],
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
            [ 'busy', _('Waiting for registration with the provider'), again() ];
    case 'laser':
        if (a[0] == 'on') return [ 'busy', _('The driver accepted the laser startup request') ];
        if (a[0] == 'unreadable') return [ 'bad', _('Could not read the fiber status after several attempts'), _('The router checks again automatically.'), report() ];
        if (a[0] == 'readable') return [ 'idle', _('The router can read the fiber status again') ];
        if (a[0] == 'noguard') return [ 'bad', _('GPON supervision status unavailable'), _('The router checks again automatically.'), report() ];
        if (a[0] == 'guardback') return [ 'idle', _('GPON supervision status is readable again') ];
        if (a[0] == 'stopfailed') return [ 'bad', _('The driver could not confirm that the laser is off'),
            _('The router skipped startup because it could not confirm that the laser was off.'), report() ];
        if (a[0] == 'refused') return [ 'bad', _('Laser startup failed'), again(), report() ];
        return [ 'bad', a[0] == 'stuck' ? _('The driver could not confirm that the laser is off') : _('The laser stopped'), _('The router checks again automatically.'), report() ];
    case 'unreported':
        return [ 'bad', _('Earlier GPON stops'), _('Only the most recent cause was recorded.'), report() ];
    case 'stop':
        if (a[0] == 'shutdown')
            return [ 'bad', _('The driver could not confirm that the laser is off'),
                _('Restart blocked · Shutdown not confirmed'), report() ];
        if (a[0] == 'profile' && a[1] == '0')
            return [ 'bad', _('Optical profile check failed'),
                _('The router could not verify the optical settings. Transmission is blocked before GPON registration.'), report() ];
        // Startup checks and O6 recovery can fail without an optical alarm.
        if (a[0] == 'signal' && (a[1] == '0' || a[1] == '6'))
            x = [ _('GPON synchronization failed'),
                _('GPON synchronization is not confirmed. Check the fiber logs. Optical power is not measured.'), report() ];
        else
            x = stops[a[0]]?.() ?? [ _('A router check stopped GPON'), sprintf(_('The check is called "%s".'), a[0]) + ' ' + again(), report() ];
        // Zero is outside a session. O6 follows O5 and O7 is a provider block.
        if (a[1] == '6') x[0] = sprintf(_('%s during GPON recovery (O6)'), x[0]);
        else if (+a[1] >= 1 && +a[1] <= 4) x[0] = sprintf(_('%s while registering'), x[0]);
        return [ 'bad', ...x ];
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
        case 'prefix': return [ 'idle', _('The subnet mask changed. The IPv4 address stayed the same.') ];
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
    let state = require('luci.controller.ufnet').status().summary, online = !!state.address;
    for (let i = length(s.list) - 1; i >= 0; i--) {
        let e = s.list[i], text = words(e);
        if (!text?.[1]) continue;
        let elapsed = sum.now == null ? null : max(0, sum.now - e.last);
        push(list, { level: text[0], title: text[1], why: text[2], act: text[3], n: e.n,
            ago: elapsed == null ? null : lasting(elapsed), date: elapsed == null ? '' : moment(now, elapsed),
            first: e.n > 1 && sum.now != null ? lasting(max(0, sum.now - e.first)) : null });
    }
    let since = !sum.incomplete && sum.ever && online == sum.online ? lasting(sum.now - sum.since) : null;
    return { state, online, since, sum, list, clock: moment(now, 0),
        sentence: sprintf(!since ? '%s.' : online ? _('%s for %s.') : _('%s. Offline for %s.'), state.headline, since) };
}

function channel_flags() {
    let x = require('luci.controller.ufgpon').counter_readers.onu_channel();
    return length(x) > 1 ? { los: +x[3], lof: +x[4], lom: +x[5], fec: +x[6], crc: +x[7] } : null;
}

// What the driver tells about the line itself. It has no optical level and no
// count of bit errors, only these alarms and sums.
function line() {
    let x = channel_flags();
    let gpon = require('luci.controller.ufgpon'), g = gpon.gtc_counts(), out = [];
    let alarm = (v) => v ? _('Active now') : _('Not active');
    if (x) push(out, [ _('Loss of signal (LOS)'), alarm(x.los) ], [ _('No frame (LOF)'), alarm(x.lof) ], [ _('No multiframe (LOM)'), alarm(x.lom) ],
        [ _('Error correction (FEC)'), x.fec ? _('In use by the provider') : _('Not in use') ]);
    // rx_crc is the enable bit of the PLOAM receive filter.
    if (x) push(out, [ _('PLOAM CRC filter'), x.crc ? _('On') : _('Off') ]);
    if (!x && g) push(out, [ _('Fiber alarms'), _('Reading unavailable') ]);
    // Returning from O6 also counts as an O5 entry, even without a new registration.
    if (g) push(out, [ _('Entries into O5 since power-on'), gpon.count_text(g[1]) ], [ _('TO1 timeouts'), gpon.count_text(g[2]) ]);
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
    let channel = channel_flags();
    if (!step(_('Light'), on && channel && !channel.los && !channel.lof && lit.state == 'running' && lit.phase > 0,
        _('The GPON receiver reports no signal or frame loss.'),
        !lit ? _('The fiber driver did not answer. Try again in a moment.') :
        net.summary.steps[1].level == 'bad' ? net.summary.steps[1].text :
        !on ? _('The laser is off. The router turns it on by itself.') :
        !channel ? _('The fiber driver did not answer. Try again in a moment.') :
        _('GPON synchronization is not confirmed. Check the fiber logs. Optical power is not measured.'))) return out;
    if (!step(_('Registration'), lit.phase == 5, _('The provider accepted the router.'),
        lit.phase == 6 ? _('Recovering the GPON connection (O6). Wait for recovery and test again.') :
        net.summary.steps[2].level == 'bad' ? net.summary.steps[2].text :
        sprintf(_('The provider has not accepted the router yet (O%d). Wait a minute and test again. If it stays, ask the provider if the serial number and the GPON password are registered.'), lit.phase))) return out;
    let grant = net.net.grant;
    if (!step('VLAN', net.data?.vlan && grant && !net.problem, _('The provider delivers the internet service.'),
        !net.data ? net.summary.steps[0].text :
        !net.data.vlan ? _('No provider details are saved. Fill them in on the Internet page.') :
        net.problem ?? _('The provider has not delivered a service yet. Wait a minute and test again, then call the provider.'))) return out;
    let address = net.net.phase ?? _('The router has no address yet.');
    if (net.net.step == 'active') address = net.summary.steps[3].text;
    else if (net.net.step == 'auth') address += ' ' + _('Check the PPPoE username and password.');
    else if (!net.data.login && net.net.step == 'retry') address += ' ' + _('Check the VLAN, and that the provider uses DHCP.');
    if (!step(_('Address'), net.summary.address, _('The provider gave the router an address.'), address)) return out;
    found = lookup();
    if (!step(_('Names (DNS)'), length(found), _('The name servers of the provider answer.'),
        _('The connection is up, but the name servers of the provider did not answer. Press Reconnect. If it stays, call the provider.'))) return out;
    step(_('Web'), fetch(found[0]) || (length(found) > 1 && fetch(found[1])), _('A page on the internet answered. The internet works from this router.'),
        _('Names work, but the test page did not answer. The problem may be beyond the provider. Test again in a few minutes.'));
    return out;
}

// One fixed message per failure until the next successful attempt. The
// command output, the request and the shell's errors stay out of syslog.
function diagnostic_warning(name, failed, message) {
    let dir = fs.lstat('/tmp/uf-events'), marker = '/tmp/uf-events/failed-' + name;
    if (dir?.type == 'directory' && !dir.uid) {
        if (!failed) {
            fs.rmdir(marker);
            return;
        }
        if (!fs.mkdir(marker, 0700) && fs.stat(marker)?.type == 'directory') return;
    }
    if (failed) system([ 'logger', '-t', 'uf-conn', message ], 1000);
}

function test() {
    events.read();		// Makes the folder if it is not there
    let lock = fs.open('/tmp/uf-events/test', 'w', 0600);
    diagnostic_warning('test', !lock, 'event=test_unavailable stage=lock_open');
    if (!lock) return false;
    if (!lock.lock('xn')) {
        lock.close();
        return null;
    }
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
    onu_binding: 'binding epoch revision generation state onu_id omcc_gem alloc_id tcont gem queue_us queue_ds omci encrypted untagged vlans olt_config',
    onu_offers: 'offers connections open vlans lost',
    onu_wan: 'wan vid ifindex generation allowed up carrier ipv4 stale', onu_handoffs: 'handoffs generation',
    onu_storage: 'state generation', onu_optics: 'state calibration',
    onu_preflight: 'serial mac lane mode reset clock_stop override125 burst_override digital_controls controller_state_code clock_lock physical_tx driver_tx registration'
};

function attribute(name) {
    // A partial or inconsistent counter line must not look like a valid reading.
    let gpon = require('luci.controller.ufgpon'), counts = gpon.counter_readers[name];
    let known = split(attributes[name], ' '), out = [];
    let sample = counts ? counts()?.[0] ?? '' : read(pon + name);
    for (let word in split(replace(sample, '\n', ' '), ' ')) {
        let x = match(word, /^([a-z0-9_]+)=(.*)$/);
        if (match(word, /^[0-9]{1,4}(:[0-9]{1,10}){5}$/) || match(word, /^[0-9]{1,4}=[0-9]{1,10}$/)) push(out, word);
        else if (name == 'onu_offers' && x?.[1] == 'vlans')
            push(out, gpon.offered_vlans(x[2]) === null ? 'vlans=[hidden]' : word);
        else if (x && index(known, x[1]) >= 0)
            push(out, x[1] + '=' + (match(x[2], /^([a-z]{1,14}|v[0-9]|-?[0-9]{1,10}|0x[0-9a-f]{1,8}|[?-]|[0-9]{1,4}(,[0-9]{1,4}){1,17})$/) ||
                (x[1] == 'epoch' && match(x[2], /^[0-9]{1,20}$/)) ? x[2] : '[hidden]'));
    }
    return join(' ', out);
}

function output(command, source) {
    let from = fs.popen(command + ' 2>/dev/null', 'r');
    let text = from?.read('all') ?? '';
    let failed = from?.close() !== 0;
    if (source) {
        diagnostic_warning(source, failed, 'event=diagnostic_collection_failed source=' + source);
        if (failed) return null;
    }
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

// Name the counters at their limit without changing any raw driver lines.
function counter_limit(out) {
    let limits = [];
    for (let row in out) {
        let sample = match(row, /^(onu_(guard|gtc|dma|ingress|data|vlans)): (.+)$/);
        if (!sample) continue;
        for (let field in split(sample[3], ' ')) {
            let full = match(field, /^([a-z0-9_]+)=4294967295$/);
            if (full) push(limits, sample[1] + '.' + full[1] + '>=4294967295');
        }
    }
    if (length(limits)) push(out, 'saturated_counters: ' + join(', ', limits));
}

function report_file() {
    let s = events.read(), sum = events.totals(s), known = secrets(), net = require('luci.controller.ufnet').status(), l = net.line;
    let out = [ 'UF-WIFI diagnostics', 'Made on the router by its owner. Private data is left out or replaced by words in [brackets].' ];
    let part = (title, ...rows) => push(out, '', '== ' + title + ' ==', ...rows);
    let rows = split(read('/proc/meminfo'), '\n');
    part('Router', 'image: ' + read('/etc/uf-image'), 'kernel: ' + read('/proc/sys/kernel/osrelease') + ' ' + read('/proc/sys/kernel/version'),
        'uptime: ' + (sum.now == null ? 'unavailable' : sum.now + ' s'), 'load: ' + read('/proc/loadavg'), 'clock: ' + (moment(clock_time(), 0) || 'not set yet'),
        ...filter(rows, v => match(v, /^(MemTotal|MemFree|MemAvailable|Shmem|Slab|SUnreclaim): +[0-9]+ kB$/)));
    part('Connection', net.summary.headline, ...map(net.summary.steps, v => v.name + ': ' + v.level + ', ' + v.text),
        'address: ' + (net.summary.address?.kind ?? 'none'),
        sprintf('interruptions: %d, offline %d s, last 24 h: %s', sum.all.drops, sum.all.offline,
            !sum.day ? 'unavailable' : sum.day.minDrops != null ? bounds(sum.day) :
            sprintf('%d, offline %d s', sum.day.drops, sum.day.offline)));
    if (sum.incomplete) push(out, 'Some connection events could not be recorded. The totals may be incomplete.');
    if (sum.from) push(out, 'Earlier events unavailable.');
    part('Driver', ...map(keys(attributes), v => v + ': ' + (attribute(v) || 'no reading')),
        'uf_gmac_rings: ' + (require('luci.uflaser').gmac() ?? 'no reading'),
        'laser: ' + (!l ? 'no reading' : sprintf('state=%s error=%d ended=%d restarts=%d releases=%d registration=%d',
            l.state, l.error, l.ended, l.restarts, l.releases, l.phase)));
    counter_limit(out);
    part('Interfaces (bytes, packets, errors, dropped: received, then sent)');
    for (let row in split(fs.readfile('/proc/net/dev', 16384) ?? '', '\n')) {
        let x = split(trim(row), /[: ]+/);
        if (match(x[0], /^(pon0([.][0-9]+)?|ppp-wan|br-lan|br-guest|phy0-ap[01]|lan[1-4]|eth0)$/) && length(x) > 12)
            push(out, join(' ', [ x[0], ...slice(x, 1, 5), ...slice(x, 9, 13) ]));
    }
    part('History (seconds since power-on, times, event)', ...map(s.list, e =>
        sprintf('%.0f%s x%d %s %s', e.first, e.n > 1 ? '-' + sprintf('%.0f', e.last) : '', e.n, e.code, join(' ', e.args))));
    for (let source in [ 'system', 'kernel' ]) {
        let title = source == 'system' ? 'System log' : 'Kernel log';
        let text = output(source == 'system' ? 'logread -l 500' : 'set -o pipefail && dmesg 2>/dev/null | tail -n 300', source);
        if (text === null) {
            part(title, title + ' unavailable.');
            continue;
        }
        // The names and addresses of devices are in the lines of other programs.
        if (source == 'system')
            text = join('\n', filter(split(text, '\n'), v => match(v, / (kernel|pppd|procd|netifd|init|ntpd|uf-[a-z]+)(\[[0-9]+\])?: /)));
        let log = masked(text, known);
        part(title, log.text, '(' + log.hidden + ' lines left out)');
    }
    return join('\n', out) + '\n';
}

// The GPON download uses only driver counters and known event formats. Never
// include the identity, service identifiers, saved settings or raw log lines.
function fiber_file() {
    let laser = require('luci.uflaser'), l = laser.status(), history = events.read();
    let image = read('/etc/uf-image'), missing = 'no reading', now = events.uptime();
    let out = [ 'UF-WIFI GPON diagnostics',
        'image: ' + (match(image, /^UF-WIFI FIBER BANK 1 [0-9a-f]{12}$/) ? image : missing),
        now == null ? 'uptime: unavailable' : sprintf('uptime: %.2f s', now), 'Optical power is not measured.',
        '', '== Driver ==', 'uf_gmac_rings: ' + (laser.gmac() ?? missing) ];
    let causes = split('none timeout supply inhibit profile lane qualify signal frame isolation dma omcc data shutdown activation irq watchdog burst deactivated disabled', ' ');
    let cause = (v) => index(causes, v) >= 0;
    let states = split('idle prepared running blocked sampled unavailable matched missing invalid unsupported mismatch unverified ' +
        'off gpon other asserted complete unconfirmed unknown enabled managed detached fault configured waiting', ' ');
    push(out, 'laser: ' + (l ? sprintf('state=%s error=%d ended=%d restarts=%d releases=%d registration=%d last=%s',
        l.state, l.error, l.ended, l.restarts, l.releases, l.phase, cause(l.cause) ? l.cause : 'unknown') : missing));
    for (let name in [ 'onu_guard', 'onu_gtc', 'onu_channel', 'onu_optics', 'onu_preflight', 'onu_service', 'onu_dma', 'onu_ingress', 'onu_data' ]) {
        let fields = [];
        for (let word in split(attribute(name), ' ')) {
            let x = match(word, /^([a-z][a-z0-9_]*)=([a-z0-9]+)$/);
            if (!x || x[1] == 'serial' || x[1] == 'mac') continue;
            if (cause(x[2]) || index(states, x[2]) >= 0 || match(x[2], /^(v1|[0-9]{1,10}|0x[0-9a-f]{2})$/))
                push(fields, word);
        }
        push(out, name + ': ' + (join(' ', fields) || missing));
    }
    counter_limit(out);
    // Keep the bridge decision in the fiber file without the subscriber's VLAN list.
    let provision = match(read(pon + 'onu_provision'),
        /^provision=v1 (handoff=(none|waiting|any|exact) mapper=[01] untagged=[01]) vlans=(-|[0-9]{1,4}(,[0-9]{1,4}){0,16})$/);
    push(out, 'onu_provision: ' + (provision ? provision[1] : missing));
    // An active priority gap can outlast the kernel log. Omit all GEM IDs.
    let gpon = l?.state == 'running' && l.phase == 5 ? require('luci.controller.ufgpon') : null;
    let lost = gpon?.offers()?.lost;
    push(out, 'onu_offers: ' + (lost == null ? missing : 'priority_gems_not_carried=' + lost));
    let grant = gpon?.grant();
    if (grant?.encryption_pending)
        push(out, 'WAN: GEM encryption status unconfirmed. Internet access on hold.');
    else if (grant?.olt_config === 0 || grant?.olt_config === 1)
        push(out, 'GEM olt_config=' + grant.olt_config + ' encrypted=? (OLT order matches the chip configuration)');
    push(out, '', '== Recent fiber events (seconds since boot, count) ==',
        'Laser on means an accepted request. Check releases and O5 separately.',
        'Laser refused means startup failed, possibly before the request reached the driver.',
        'Laser stopfailed means shutdown was not confirmed. Startup was skipped.',
        'Laser unreadable/readable refer only to status checks, not optical signal or registration.',
        'Laser noguard/guardback refer only to availability of GPON supervision readings.');
    if (history.from) push(out, 'Earlier events unavailable.');
    if (history.incomplete) push(out, 'Some connection events could not be recorded. The totals may be incomplete.');
    let count = 0;
    for (let e in history.list) {
        let a = e.args, event;
        if (e.code == 'stop' && length(a) == 2 && cause(a[0]) && match(a[1], /^[0-7]$/))
            event = 'stop last=' + a[0] + ' phase=' + a[1];
        else if (e.code == 'unreported') event = 'stop cause=unavailable';
        else if (e.code == 'laser' && length(a) == 1 && match(a[0], /^(on|off|refused|ended|stuck|stopfailed|unreadable|readable|noguard|guardback)$/))
            event = 'laser ' + a[0];
        else if (e.code == 'line' && length(a) == 1 && match(a[0], /^(up|down)$/))
            event = 'line ' + a[0];
        else continue;
        push(out, sprintf('%.2f%s x%d %s', e.first, e.last > e.first ? sprintf('-%.2f', e.last) : '', e.n, event));
        count++;
    }
    if (!count) push(out, 'No recorded fiber events.');
    push(out, '', '== Recent GPON kernel messages ==');
    let messages = [
        /^No data service for revision [0-9]{1,10} \(-[0-9]{1,4}\)$/,
        /^The OLT assigned more Alloc-IDs than the plan has slots$/,
        /^Optical session ended \(-[1-9][0-9]{0,3}\), a new order is required$/,
        /^Management RX ring quarantined$/,
        /^The OLT asks for a PLOAM password and none is set$/,
        /^Fiber line not opened, missing: (darkness with TXDIS alone|darkness with TXPWR alone|feedback of the block|feedback of the supply|supply times|calibration of the RTL8290|receiver levels|bit order|start-up times|queue plan)$/,
        /^Fiber line stays blocked at step ([1-9]|10)$/,
        /^Laser chip: its bus did not get the pins: -[1-9][0-9]{0,3}$/,
        /^The switch ports are still not confirmed apart: -[1-9][0-9]{0,3}$/,
        /^The data path of the last session is confirmed closed$/,
        /^Optical shutdown unconfirmed, reattach blocked$/,
        /^(Management RX interrupt|Switch port isolation|Switch GPON interrupt|GPON interrupt) shutdown unconfirmed$/,
        /^Light input [0-9a-f]{3}, alarms [0-9a-f]$/,
        /^GPON startup busy at (owner|pins|chip|i2c|transceiver|status|rx2|board|plan|session)$/,
        /^GPON startup signal check failed at (lane|downstream|receiver|activation|initial|interrupt): -[0-9]{1,4}$/,
        /^GPON DMA (before-ack|after-ack|popup|open|periodic|message) check (tx|layout|descriptors|poller|quiet|gate|verify|watch|tx-reserve|tx-idle|tx-recheck|tx-open|tx-verify|rx-owner|rx-binding|rx-ready|rx-recheck|rx-route|rx-mask|rx2-write|rx2-read|rx2-clear|rx2-set|rx2-full|rx2-frame|rx2-confirm|rx2-event|rx2-silent) failed: -[0-9]{1,4}$/,
        /^GPON RX activity omci=[01x] drop=[01x] crc=[01x] pon1=[01] err1=[01] pos2=[01x] swept=[01]$/,
        /^GPON OMCC TX armed, RX2 supervised(, RX1 (armed|unavailable))?$/,
        /^GPON O5 stop=(direct|broadcast) ms=[0-9]{1,14} config=[0-9]{1,4} first_ms=[0-9]{1,14} alloc=[0-9]{1,4} mode=[0-9]{1,4} ignored=[0-9]{1,4} other=[0-9]{1,4} asked=[0-9]{1,4} answered=[0-9]{1,4} ack=[0-9]{1,4} pending=[01]( reason=(-1|[0-9]|1[0-6]))?$/,
        /^GPON RX[12] stage=[1-7] size=[0-9]{1,4}$/,
        /^GPON activation stopped at (mode|reset|clock|sample)$/,
        /^GPON activation state=([0-9]|1[0-5]) unassigned=[01] alarms=[0-3a-b89] clk=[0-9a-f]{2} burst=[01] opt=[0-9a-f]{4} iface=[01] ds=[0-9a-f]{3} dp=[0-7]00 us=[0-9a-f]{4} up=[0-1][0-3] proc=[02]$/,
        /^PON MAC setting refused at [0-9a-f]{6}, reads [0-9a-f]{8}: -?[0-9]{1,4}$/,
        /^Laser chip: (state|start|normal mode|temperature|identity|reset|profile|comparison|stop) failed at [0-9a-f]{2}[.][0-9a-f]{2}: -?[0-9]{1,4}$/,
        /^Laser chip: control [0-9a-f]{2} status [0-9a-f]{2} signal [0-9a-f]{2} faults [0-9a-f]{2}$/
    ];
    // tail can succeed even when dmesg failed. Keep both errors out of the file.
    let source = fs.popen('set -o pipefail && dmesg 2>/dev/null | tail -n 300 2>/dev/null', 'r');
    let recent = source?.read('all');
    if (source?.close() !== 0) {
        push(out, 'Kernel log unavailable.');
        return join('\n', out) + '\n';
    }
    count = 0;
    for (let row in split(recent ?? '', '\n')) {
        // The OMCI RX2 owner reports through the GMAC on eth0.
        // Keep just the time and the two fixed warnings.
        let rx2 = match(row, /^(\[ *([0-9]{1,10}[.][0-9]{1,6})\] )?(rtl960x-gmac 18012000[.]ethernet )?eth0: (GMAC stopped, ring 2 remains claimed|GMAC IRQ retirement failed, retaining any RX2 claim)$/);
        if (rx2) {
            push(out, (rx2[2] ? '[' + rx2[2] + '] ' : '') + rx2[4]);
            count++;
            continue;
        }
        // The bank 1 kernel prints the switch prefix without a timestamp.
        // Strip it and apply the same full-message checks in both formats.
        // Device diagnostics have the switch prefix without a port name.
        let board = match(row, /^(\[ *([0-9]{1,10}[.][0-9]{1,6})\] )?rtl960x-switch [0-9a-f]{8}[.]ethernet-switch: (.+)$/);
        if (board) {
            if (match(board[3], /^UF-WIFI (fiber stop reported -[1-9][0-9]{0,3}|fiber (shutdown unconfirmed|control unavailable) \(-[1-9][0-9]{0,3}\)|fiber closed before shutdown|fiber line not released, kept dark|shutdown callback unavailable, laser stays off|(without packet buffer|factory data unreadable) \(-[1-9][0-9]{0,3}\), laser stays off)$/) ||
                match(board[3], /^UF-WIFI (pon0 registration failed|switch IRQ unavailable): -[1-9][0-9]{0,3}$/) ||
                match(board[3], /^PON packet (clock|block) reset not confirmed$/)) {
                push(out, (board[2] ? '[' + board[2] + '] ' : '') + board[3]);
                count++;
            } else if (match(board[3], /^PON setting [0-9a-f]{6} reads [0-9a-f]{8}, (needs|expected) [0-9a-f]{8} in [0-9a-f]{8}$/)) {
                push(out, (board[2] ? '[' + board[2] + '] ' : '') + 'PON setting readback mismatch.');
                count++;
            }
            continue;
        }
        let x = match(row, /^\[ *([0-9]{1,10}[.][0-9]{1,6})\] ([a-z0-9_.-]+ ){0,2}pon0: (.+)$/);
        let plain = !x && match(row, /^rtl960x-switch [0-9a-f]{8}[.]ethernet-switch pon0: (.+)$/);
        if (!x && !plain) continue;
        let message = x ? x[3] : plain[1], stamp = x ? '[' + x[1] + '] ' : '';
        if (match(message, /^Receiver setting [0-9a-f]{6} reads [0-9a-f]{8}, expected [0-9a-f]{8} in [0-9a-f]{8}$/)) {
            push(out, stamp + 'Receiver setting readback mismatch.');
            count++;
            continue;
        }
        // The warning matters, the provider's GEM port number stays on the router.
        if (match(message, /^The broadcast GEM port [0-9]{1,4} of the OLT is not carried$/)) {
            push(out, stamp + 'Broadcast GEM traffic not carried.');
            count++;
            continue;
        }
        if (match(message, /^The GEM port [0-9]{1,4} of the OLT for other priorities is not carried$/)) {
            push(out, stamp + 'GEM traffic for other priorities not carried.');
            count++;
            continue;
        }
        for (let pattern in messages) {
            if (!match(message, pattern)) continue;
            push(out, stamp + message);
            count++;
            break;
        }
    }
    if (!count) push(out, 'No matching messages.');
    return join('\n', out) + '\n';
}

return {
    traffic, amount, lasting, bounds, view, line, test, masked, secrets, attribute, report_file,
    apply: function() {
        let action = http.formvalue('action'), result = null, feedback = null;
        if (action === 'reconnect') feedback = require('luci.controller.ufnet').reconnect();
        else if (action === 'test') {
            result = test();
            if (result === false) feedback = [ false, _('The router could not start the connection test. Try again later.') ];
            else if (result === null) feedback = [ false, _('A test is already running. Wait a few seconds.') ];
        } else feedback = [ false, _('Invalid option.') ];
        include('connection', { feedback, result });
    },
    download: function() {
        // For whoever helps, so its few words stay in English.
        _ = (text) => text;
        let fiber = http.formvalue('scope') === 'fiber';
        let text = fiber ? fiber_file() : report_file();
        http.prepare_content('text/plain; charset=UTF-8');
        http.header('Content-Disposition', fiber ? 'attachment; filename="uf-wifi-gpon.txt"' : 'attachment; filename="uf-wifi-diagnostics.txt"');
        http.header('Cache-Control', 'no-store');
        http.header('X-Content-Type-Options', 'nosniff');
        http.write(text);
    }
};
