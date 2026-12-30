// Fiber image for bank 1: one page for the laser and the operator's data.
// The data stay in flash. The laser starts at power-on, and uf-laser keeps it on.
const fs = require('fs');
const saved = require('luci.ufsaved');
const laser = require('luci.uflaser');
const events = require('luci.ufevents');
const words = require('luci.ufwords'), say = words.say;
const client = '/etc/init.d/uf-ipoe';
const store = '/usr/libexec/uf-saved';
const in_use = '/sys/class/net/pon0/onu_identity';
const guard = '/sys/class/net/pon0/onu_guard';
const failure = '/tmp/uf-laser.failed';		// Why the last order did not turn the laser on
const orders = '/tmp/uf-laser.lock';		// Held by whoever gives orders to the laser
const outdated = '/tmp/uf-laser.changed';	// The internet client may still run with the data of before

function vlan_name(key) {
    return key == 'untagged' ? _('no VLAN') : 'VLAN ' + key;
}

function runs(name, instance) {
    return !!ubus.call('service', 'list', { name })?.[name]?.instances?.[instance]?.running;
}

// One order at a time, for the page and for uf-laser. The kernel opens the lock
// when its holder ends, in whatever way. Then uf-laser takes the line from
// where it was left.
function alone(work) {
    let lock = fs.open(orders, 'w', 0600);
    for (let i = 0; !lock?.lock('xn'); i++) {
        if (!lock || i == 120) return [false, _('The router is still busy with another order. Try again in a few seconds.')];
        sleep(100);
    }
    let result = work();
    lock.lock('u');		// Also for a program that got it from here
    lock.close();
    return result;
}

// What does not end by itself, with the number of its step in summary().
function fault(line, net) {
    if (line?.state == 'off') {
        let why = words.kept(fs.readfile(failure));
        // The first LAN frame can arrive before the next automatic order.
        if (line.error == -11 && why == _('Waiting for the first Ethernet frame. Connect a device to a LAN port. The router will retry automatically.') &&
            laser.gmac() == 'gmac=v1 shared=matched') {
            line.text = _('Ethernet reception confirmed. The router will retry GPON startup automatically.');
            return null;
        }
        return why ? { step: 1, headline: _('The laser did not start'), text: why } : null;
    }
    if (line?.state == 'running' && line.phase == 7)
        return { step: 2, headline: _('Blocked by the provider'), text: _('Blocked by the provider. Check the serial number (O7)') };
    // The driver remembers the last trip even after a later attempt succeeds.
    if (line?.state == 'waiting' && line.phase <= 1 && line.cause == 'profile')
        return { step: 1, headline: _('Optical profile check failed'),
            text: _('The router could not verify the optical settings. Transmission is blocked before GPON registration.') };
    if ((line?.state == 'waiting' || line?.state == 'receiving') && line.restarts >= 2 &&
        (line.cause ?? match(fs.readfile(guard) ?? '', / last=([a-z0-9_]+) /)?.[1]) == 'signal')
        return { step: 2, headline: _('GPON synchronization failed'),
            text: _('GPON synchronization is not confirmed. Check the fiber logs. Optical power is not measured.') };
    if (line?.state == 'running' && line.phase == 5 && net.step == 'auth')
        return { step: 3, headline: _('Username or password refused'), text: net.phase };
    return null;
}

// uf-online holds its first confirmed VID in an unlinked file. Reopen it
// with a separate offset so the supervisor can still read the child's report.
// A new supervisor has its own file, even if the old client is still exiting.
function confirmed(service) {
    if (!service?.running || service.selected !== 'auto' || type(service.pid) != 'int' || service.pid <= 0) return null;
    let path = '/proc/' + service.pid + '/fd/7';
    if (!match(fs.readlink(path) ?? '', /^\/tmp\/uf-online\.[a-zA-Z0-9]{6} \(deleted\)$/)) return null;
    let vid = match(fs.readfile(path, 6) ?? '', /^(0|[1-9][0-9]{0,3})\n$/)?.[1];
    if (vid == null || +vid > 4083) return null;
    return vid === '0' ? 'untagged' : vid;
}

// Why an authorized line has no internet yet.
function problem(net, data) {
    // Discovery, login and address confirmation refer to this exact grant.
    // Waiting may still describe an earlier grant, or the lack of one.
    if (!net.grant || (net.phase && net.step != 'waiting' && net.step != 'pending')) return null;
    let services = net.grant.services;
    let automatic = data.vlan == 'untagged';
    if (automatic && length(services) == 1) {
        let previous = confirmed(net.service);
        if (previous && previous !== services[0].key)
            return sprintf(_('The router blocked the switch from %s to %s. Confirm the new service with the provider before pressing Reconnect.'),
                vlan_name(previous), vlan_name(services[0].key));
    }
    // A live client can itself make ready false. Only the selected handoff's
    // residual flag identifies an address from the previous generation.
    let selected = automatic ? (length(services) == 1 ? services[0] : null) :
        filter(services, item => item.key === data.vlan)[0];
    if (selected) return selected.stale ? _('Reopening blocked · IPv4 from the previous session') : null;
    let names = join(', ', map(services, item => vlan_name(item.key)));
    return data.vlan == 'untagged' ? sprintf(_('The provider delivered %s. Save the internet VLAN.'), names) :
        sprintf(_('The provider did not deliver VLAN %s. It delivered %s.'), data.vlan, names || _('no service'));
}

// A verified OLT configuration can authorize the WAN even while the
// independent measurement is unknown. Check the whole live binding.
function gem_pending(line, service) {
    return line?.state == 'running' && line.phase == 5 &&
        !!(service ?? require('luci.controller.ufgpon').current_service()).grant?.encryption_pending;
}

// No path selected can mean the OLT offered only other VLANs, even with
// T-CONTs already allocated. Use the same evidence and grace period on GPON.
function vlan_mismatch(line, data, offers) {
    if (!data?.vlan || line?.state != 'running' || line.phase != 5) return null;
    // A named VID is only a hint while a bridge is incomplete or a
    // subscriber port still admits other VIDs.
    if (!offers?.connections || offers.open) return null;
    let offered = offers.vlans;
    if (!length(offered) || index(offered, data.vlan) >= 0) return null;
    let up = filter(events.read().list, item => item.code == 'line' && item.args[0] == 'up')[-1];
    if (up && events.uptime() - up.last < 10) return null;
    let vids = filter(offered, vid => +vid <= 4083);
    if (!length(vids))
        return _('The provider lists only VLANs reserved by the switch. Ask the provider for an internet VLAN from 1 to 4083.');
    // Several GEM ports can be branches of a single priority mapper.
    // Report what the driver saw without assuming why the path is missing.
    if (data.vlan == 'untagged' && length(vids) == 1)
        return offers.connections > 1 ? sprintf(_('The provider lists VLAN %s and several GEM ports. Check the internet service with the provider.'), vids[0]) : null;
    let more = length(vids) - 12;
    let list = join(', ', slice(vids, 0, 12));
    list = more > 0 ? sprintf(_('VLAN %s and %d more'), list, more) : 'VLAN ' + list;
    return data.vlan == 'untagged' ? sprintf(_('The provider uses %s. Save the internet VLAN.'), list) :
        sprintf(_('The provider does not offer VLAN %s. It uses %s.'), data.vlan, list);
}

// Authorized, but no service opened. The driver tells which VLANs the provider
// configured. That is for this text alone: only a grant opens a VLAN. The
// provider takes a few seconds for its settings after each registration.
function unserved(line, net, data) {
    if (net.grant || line?.state != 'running' || line.phase != 5) return null;
    let gpon = require('luci.controller.ufgpon'), service = gpon.current_service();
    if (gem_pending(line, service))
        return _('GPON registered. Internet access is on hold because the router cannot confirm the GEM encryption status.');
    if (service.waiting_tcont) return null;
    return vlan_mismatch(line, data, gpon.offers());
}

// The way to the internet in the order it happens, for the page and the
// overview. A level is good, busy, bad or idle.
function summary(line, data, net, trouble, wrong, get_address) {
    let lit = !!line?.on && wrong?.step != 1, stopped = line?.state == 'ended' || line?.state == 'stuck';
    let phase = lit && line.state == 'running' ? line.phase : 0;
    let registered = phase == 5;
    // An accepted startup is not a confirmed release of the transmitter.
    let pending = lit && (phase < 3 || line.releases == 0);
    let active = registered && net.step == 'active';
    let address = active ? get_address(net) : null;
    let online = !!address;
    let steps = [
        { name: _('Provider details'), level: !data ? 'bad' : data.vlan ? 'good' : 'idle',
          text: !data ? _('Router memory not responding') : !data.vlan ? _('Nothing saved') :
            (data.login ? 'PPPoE' : 'DHCP') + ', ' + (data.vlan == 'untagged' ? _('automatic VLAN') : 'VLAN ' + data.vlan) +
            ', ' + (data.slid ? _('with GPON password') : _('no GPON password')) },
        { name: _('Laser'), pending, level: stopped ? 'bad' : phase >= 6 ? 'idle' : lit ? 'good' : line ? 'idle' : 'bad',
          text: !line ? _('Reading unavailable') : !lit || stopped ? line.text :
            phase >= 6 ? _('Transmission blocked') :
            pending ? _('Startup accepted. Transmission not yet enabled.') : _('On') },
        { name: _('Registration with the provider'), level: registered ? 'good' : lit && !stopped ? 'busy' : 'idle',
          text: lit && !stopped ? line.text + (phase ? ' (O' + phase + ')' : '') : _('Waits for the laser') },
        { name: _('Internet'), level: online ? 'good' : trouble ? 'bad' : registered ? 'busy' : 'idle',
          text: trouble ?? (active && !address ? _('Waiting for a confirmed IPv4 address on the current connection.') :
            net.phase ?? (net.service?.running ? _('Starting') : _('Stopped'))) }
    ];
    if (online) wrong = null;
    if (wrong) {
        steps[wrong.step].level = 'bad';
        steps[wrong.step].text = wrong.text;
    }
    let level = online ? 'good' : wrong || stopped || trouble || !line ? 'bad' : lit ? 'busy' : 'idle';
    return { steps, level, address,
        headline: online ? _('Connected to the internet') : wrong ? wrong.headline : trouble ? _('The internet needs attention') :
        stopped ? _('Connection interrupted') : !line ? _('Fiber driver not responding') :
        data && !data.vlan ? _('Not set up yet') : lit ? _('Connecting') : _('Laser off') };
}

// The address on the internet side. Two kinds of it cannot be reached from
// outside: the shared ones of RFC 6598 and the private ones.
function wan_address(net) {
    // A PPP address is on the PPP interface. An old address on another
    // service can survive for a moment while that service is retired.
    if (!net.service?.running) return null;
    let dev = 'ppp-wan';
    if (net.service.access == 'dhcp') {
        let key = net.service.selected;
        if (key == 'auto') {
            if (length(net.grant?.services) != 1) return null;
            key = net.grant.services[0].key;
        }
        dev = key == 'untagged' ? 'pon0' : 'pon0.' + key;
    } else if (net.service.access != 'pppoe') return null;
    const nl = require('rtnl');
    let found;
    for (let item in nl.request(nl.const.RTM_GETADDR, nl.const.NLM_F_DUMP, { family: 2 }) ?? [])
        if (item.dev === dev) {
            found = item.local ?? item.address;
            break;
        }
    let x = match(found ?? '', /^([0-9]+)[.]([0-9]+)[.][0-9]+[.][0-9]+/);
    if (!x) return null;
    let a = +x[1], b = +x[2];
    return { ip: split(found, '/')[0], kind: a == 100 && b >= 64 && b < 128 ? 'shared' :
        a == 10 || (a == 172 && b >= 16 && b < 32) || (a == 192 && b == 168) ? 'private' : 'public' };
}

// The driver does not answer while it raises or lowers the supply, so an order
// of the owner waits. A page does not.
function patient() {
    let line = laser.status();
    for (let i = 0; !line && i < 50; i++) {
        sleep(100);
        line = laser.status();
    }
    return line;
}

function status() {
    let data = saved.state(), net = require('luci.controller.ufipoe').status(), line = laser.status();
    // O5 can end between the handoff and laser readings. Do not diagnose the
    // previous client or let a form save its VLAN after registration loss.
    if (line?.state != 'running' || line.phase != 5) {
        net.grant = null;
        if (net.step && net.step != 'pending' && net.step != 'waiting') {
            net.step = null;
            net.phase = _('Waiting for GPON registration.');
        }
    }
    if (line?.state == 'stuck') line.text = _('Stop not confirmed. Laser blocked. The router checks again automatically');
    let trouble = data?.vlan ? problem(net, data) ?? unserved(line, net, data) : null;
    return { line, data, net, problem: trouble, summary: summary(line, data, net, trouble, fault(line, net), wan_address) };
}

// Fixed commands. A value leaves the flash through a pipe, for the driver
// and for the page of the signed-in owner. It never enters a log.
// An unset field exits with 1 and no output. A read error can also exit
// with 1, with a diagnostic, even if a subsequent status check succeeds.
// A form with fields that were not read would erase them.
let unread = false;
function kept(name) {
    let from = fs.popen('uf-settings get ' + name + ' 2>&1', 'r');
    let text = from?.read('all'), status = from?.close(), value = null;
    if (status === 1 && !length(text) && system('uf-settings status >/dev/null 2>&1') === 0)
        value = '';
    else if (status === 0 && length(text)) {
        if (name == 'slid-raw') {
            if (length(text) == 10) value = text;
        } else if (match(text, /^[!-~]+\n$/)) {
            let field = trim(text);
            if (name == 'priority' ? match(field, /^[1-7]$/) :
                name == 'label' ? match(field, /^([0-9a-f]{2}){1,80}$/) :
                name == 'six' ? field === 'on' : true) value = field;
        }
    }
    let marker = '/tmp/uf-net-read-' + name + '.fault';
    if (value === null) {
        unread = true;
        if (fs.mkdir(marker, 0700))
            system([ 'logger', '-t', 'uf-net', 'settings_read_failed field=' + name ]);
    } else if (fs.rmdir(marker))
        system([ 'logger', '-t', 'uf-net', 'settings_read_recovered field=' + name ]);
    return value;
}

// 802.1p, from 0 to 7. The flash holds no 0.
function priority(text) {
    return text === '0' || text === '' ? '' : type(text) == 'string' && match(text, /^[1-7]$/) ? text : null;
}

// A name in the owner's own words, kept in hexadecimal.
function label(text) {
    text = trim(text ?? '');
    if (type(text) != 'string' || length(text) > 80) return null;
    for (let i = 0; i < length(text); i++)
        if (ord(text, i) < 32 || ord(text, i) == 127) return null;
    return hexenc(text);
}

const wrong_label = () => _('A VLAN name has up to 20 letters, numbers or symbols.');

const uses = () => [_('Normal'), _('Background'), _('Better than normal'), _('Important'), _('Video'), _('Voice'), _('Network control'), _('Highest')];

// The internet VLAN as its owner describes it. The number is in the state.
function internet() {
    let rank = kept('priority'), name = kept('label');
    return { priority: rank === '' ? '0' : rank, name: name === null ? null : hexdec(name) ?? '' };
}

// IPv6 is off until the owner wants it. uf-six writes down how far it is.
function six() {
    let enabled = kept('six');
    if (enabled === null) return { on: null, text: _('No reading') };
    if (enabled != 'on') return { on: false, text: _('Off') };
    let phase = match(fs.readfile('/tmp/uf-six/state') ?? '', /^six=v1 phase=([a-z]+)\n$/)?.[1];
    return { on: true, text: {
        active: _('On'), asking: _('Asking the provider'), none: _('On, but the provider does not deliver it'),
        starting: _('Starting'), failed: _('Could not start. The router keeps trying')
    }[phase] ?? _('Waits for the internet') };
}

// The other VLANs. They stay out of the internet connection.
function extras() {
    let text = require('luci.ufextra').vlans();
    if (text == null) unread = true;
    let list = split(trim(text ?? '') || 'auto', ',');
    return {
        manual: shift(list) == 'manual',
        list: map(list, item => {
            let part = split(item, ':');
            return { vid: part[0], priority: part[1], name: hexdec(part[2]) ?? '' };
        })
    };
}

// The VLAN that belongs to a television on the Networks page, as text.
function television() {
    let o = require('luci.ufextra').load();
    if (o == null) unread = true;
    for (let name, role in o?.ports) if (role == 'tv') return '' + o.tv;
    return null;
}

// The one service of the provider, when the saved VLAN is another one. A VLAN
// that the owner put on the list of the other ones is not for the internet.
function offer(net, data) {
    let only = net.grant?.services;
    if (!data?.vlan || data.vlan == 'untagged' || length(only) != 1 ||
        only[0].key === data.vlan || only[0].stale || !problem(net, data)) return null;
    let key = only[0].key;
    if (key != 'untagged' && (!match(key, /^[1-9][0-9]{0,3}$/) || +key > 4083)) return null;
    let tv = television();
    return length(filter(extras().list, item => item.vid === key)) || unread || key === tv ? null : key;
}

function save_extras() {
    let mode = http.formvalue('policy'), text = mode, seen = [], before = extras().list;
    if (unread) return [false, _('Router memory not responding. Nothing was changed.')];
    if (mode !== 'auto' && mode !== 'manual') return [false, _('Invalid VLAN option.')];
    for (let i = 0; i < 8; i++) {
        let vid = http.formvalue('vid' + i), name = label(http.formvalue('name' + i)), rank = priority(http.formvalue('priority' + i) ?? '');
        if (vid == null || vid === '') {
            // The line of a saved VLAN goes away with its number.
            if (name && i >= length(before)) return [false, _('A VLAN with a name needs a number.')];
            continue;
        }
        if (type(vid) != 'string' || !match(vid, /^[1-9][0-9]{0,3}$/) || +vid > 4083)
            return [false, _('Use VLAN numbers from 1 to 4083. The switch reserves the ones above.')];
        if (index(seen, vid) >= 0) return [false, sprintf(_('VLAN %s is in the list twice.'), vid)];
        if (vid === saved.state()?.vlan) return [false, sprintf(_('VLAN %s is the internet VLAN. Change it on the Internet page.'), vid)];
        if (name == null) return [false, wrong_label()];
        if (rank == null) return [false, _('The priority is a number from 0 to 7.')];
        push(seen, vid);
        text += ',' + vid + ':' + (rank || '0') + ':' + name;
    }
    let saved_list = saved.save({ vlans: text });
    if (saved_list === null) return [false, _('The router could not confirm the save. Check the settings before trying again.')];
    if (!saved_list) return [false, _('Could not save. The previous list was kept.')];
    if (system([store, 'vlans'])) return [false, _('The VLAN list was saved but could not be applied. Save again to retry.')];
    return [true, _('VLANs saved. The interfaces follow within five seconds.')];
}

function password() {
    let raw = kept('slid-raw'), key = '';
    if (length(raw) != 10) return null;
    for (let i = 0; i < 10; i++) key += sprintf('%02x', ord(raw, i));
    return key;
}

// What the provider sees: in use by the driver, and saved on the router. A
// serial number that is empty was read and is not set.
function identity() {
    let now = match(fs.readfile(in_use) ?? '', /^([!-~]+) ([0-9a-f:]{17})\n$/);
    let key = password(), slid = '';
    if (!key && saved.state()?.slid) {
        // A failed field read can leave the settings summary readable.
        // Never offer a blank value that would erase a saved SLID.
        unread = true;
        slid = null;
    } else if (key) {
        // In hex, because a zero byte ends the text for a pattern.
        let text = replace(key, /(00)+$/, '');
        slid = match(text, /^(2[1-9a-f]|[3-6][0-9a-f]|7[0-9a-e])+$/) ? hexdec(text) : key;
    }
    return {
        serial: now?.[1] == '-' ? '' : now?.[1], mac: now?.[2], slid,
        saved_serial: kept('serial'), saved_mac: kept('mac')
    };
}

// The commands of a service succeed even when nothing starts.
function client_runs(action) {
    if (action || !runs('uf-ipoe', 'wan')) system([client, action ?? 'start']);
    for (let i = 0; i < 15; i++) {
        if (runs('uf-ipoe', 'wan')) return true;
        sleep(200);
    }
    return runs('uf-ipoe', 'wan');
}

function client_restarts() {
    if (!client_runs('restart')) return false;
    fs.unlink(outdated);
    return true;
}

// What the start-up could not read or hand to the driver gets another chance.
// The laser never comes on with a serial number or MAC that is not the saved one.
function prepared() {
    let why;
    for (let i = 0; i < 2; i++) {
        if (i) system([store, 'boot']);
        let data = saved.state(), id = identity();
        if (data && (!data.serial || id.serial === id.saved_serial) && (!data.mac || id.mac === id.saved_mac))
            return { data };
        why = data ? say('The driver did not take the saved serial number or MAC. The laser is still off.') :
            say('Router memory not responding.');
    }
    return { why };
}

// Turn on the laser with what is saved. Without details the ONU still
// registers by its serial number.
function start_laser() {
    let ready = prepared(), data = ready.data;
    if (!data) return [false, ready.why];
    let key = data.slid ? password() : '';
    if (key == null) return [false, say('Could not read the saved GPON password.')];
    let rank = kept('priority');
    if (rank === null) return [false, say('Router memory not responding.')];
    if (data.vlan && !(fs.stat(outdated) ? client_restarts() : client_runs()))
        return [false, say('The internet client did not start. The laser is still off.')];
    return laser.order('laser-on', !data.vlan || data.vlan == 'untagged' ? '' : data.vlan, key, 'yes', rank);
}

// The page tells a failure.
function light() {
    let done = start_laser();
    if (done[0]) fs.unlink(failure);
    else fs.writefile(failure, sprintf('%J\n', done[1]));
    return done;
}

// One try of uf-laser, which holds the lock. A line that ended is closed first,
// which also checks again that it is dark. The driver never opens one that is
// not. Return an exit status to the service. A failed close or missing
// second reading means startup was never attempted.
function power_on() {
    let line = laser.status();
    if (!line) {
        print(words.english(say('Fiber driver busy or unavailable.')), '\n');
        return 43;
    }
    if (line.on) {
        if (line.state != 'ended' && line.state != 'stuck') return 0;
        let stop = laser.order('laser-off');
        if (!stop[0]) {
            print(words.english(stop[1]), '\n');
            return 42;
        }
    }
    let result = light();
    print(words.english(result[1]), '\n');
    return result[0] ? 0 : 1;
}

// PPPoE closes its session while the line still works, or some operators
// refuse the next login for minutes. The laser goes off within 2 s anyway.
function hang_up() {
    const link = '/sys/class/net/ppp-wan';
    if (!fs.stat(link)) return;
    // The client then does not call again at once, see uf-ppp.
    fs.writefile('/tmp/uf-pppoe/hangup', '');
    system(['killall', 'pppd']);
    for (let i = 0; i < 20 && fs.stat(link); i++) sleep(100);
}

// The answer to an order, in the language of the page.
const told = (done) => [done[0], words.read(done[1])];

// The driver takes the VLAN and the password only with the order, so a change
// turns the laser off and on again, but never one that did not confirm the order.
function change(write, done, failed) {
    let line = patient(), off = [false, _('Fiber driver busy or unavailable.')];
    if (line?.on) {
        // PPPoE can report the interruption before the write even starts.
        events.note('owner', 'changing');
        hang_up();
        off = told(laser.order('laser-off'));
        if (!off[0]) events.note('owner', 'cancel');
    } else if (line) {
        off = [true];
    }
    if (!off[0]) return [false, off[1] + ' ' + _('Nothing was saved.')];
    let written = write();
    if (!written && line.on) events.note('owner', 'stopped');
    let result = written === null ? [false, _('The router could not confirm the save. Check the settings before trying again.')] :
        written ? [true, done] : [false, failed];
    let on = told(light());
    return on[0] ? result : [false, result[1] + ' ' + on[1] + ' ' + _('The router keeps trying.')];
}

// The data of the fields given replace the saved ones, and the connection
// starts again with them.
function apply_details(fields) {
    let started = true;
    let result = change(function() {
        fs.writefile(outdated, '');
        let written = saved.save(fields);
        if (!written) return written;
        events.note('owner', 'save');
        started = client_restarts();
        return true;
    }, _('Data saved. Connecting with it now.'),
       _('Could not save. The previous data was kept.'));
    return started ? result : [false, _('Data saved, but the internet client did not start.')];
}

function save() {
    let typed = (name) => { let v = http.formvalue(name); return type(v) == 'string' ? trim(v) : v; };
    let vlan = typed('vid'), slid = typed('slid'), access = http.formvalue('access');
    if (vlan === '' || vlan == null) vlan = 'untagged';
    else if (type(vlan) != 'string' || !match(vlan, /^[1-9][0-9]{0,3}$/) || +vlan > 4083)
        return [false, _('The VLAN must be a number from 1 to 4083, or empty.')];
    // That list would go on giving its priority to the internet.
    if (length(filter(extras().list, item => item.vid === vlan)))
        return [false, sprintf(_('VLAN %s is in the list of extra VLANs. Remove it on the GPON page first.'), vlan)];
    let tv = television();
    if (unread) return [false, _('Router memory not responding. Nothing was changed.')];
    if (vlan === tv)
        return [false, sprintf(_('VLAN %s carries the television. Change that on the Networks page first.'), vlan)];
    let fields = { vlan, user: '', secret: '' };
    // Fields that a form does not have keep their value.
    let requested = http.formvalue('priority');
    if (requested != null) {
        fields.priority = priority(requested);
        if (fields.priority == null) return [false, _('The priority is a number from 0 to 7.')];
    }
    let raw_label = http.formvalue('label');
    if (raw_label != null) {
        fields.label = label(raw_label);
        if (fields.label == null) return [false, wrong_label()];
    }
    let six = http.formvalue('six');
    if (six != null) {
        fields.six = six;
        if (fields.six !== '' && fields.six !== 'on') return [false, _('Invalid option.')];
    }
    if (access === 'pppoe' && typed('user') === '' && http.formvalue('secret') === '' && saved.state()?.login) {
        // Both empty keep the saved login. The page never shows it.
        delete fields.user;
        delete fields.secret;
    } else if (access === 'pppoe') {
        for (let name in ['user', 'secret']) {
            let v = name == 'user' ? typed(name) : http.formvalue(name);
            if (type(v) != 'string' || !match(v, /^[!-~]+$/) || length(v) > 63)
                return [false, _('Check the username and password. Use up to 63 letters, numbers or symbols, without spaces or accents.')];
            fields[name] = v;
        }
    } else if (access !== 'dhcp') {
        return [false, _('Choose how the provider delivers the internet.')];
    }
    // The page shows the saved password, so an empty field erases it.
    if (slid === '') {
        fields.slid = '';
    } else if (type(slid) == 'string') {
        // Shorter passwords are padded with zero bytes, as in the driver.
        if (match(slid, /^[0-9A-Fa-f]{20}$/)) fields.slid = lc(slid);
        else if (match(slid, /^[!-~]{1,10}$/)) {
            fields.slid = '';
            for (let i = 0; i < 10; i++) fields.slid += sprintf('%02x', i < length(slid) ? ord(slid, i) : 0);
        } else return [false, _('The GPON password has up to 10 characters or 20 hex digits.')];
    }
    return apply_details(fields);
}

// The VLAN comes with the form, so that the button does what its page said.
function use_vlan() {
    let state = status(), key = offer(state.net, state.data);
    if (unread) return [false, _('Router memory not responding. Nothing was changed.')];
    if (!key || http.formvalue('vid') !== key)
        return [false, _('The provider now delivers something else. Check the page again.')];
    return apply_details({ vlan: key });
}

// Close the session and open it again. The laser and the registration stay.
function reconnect() {
    if (!saved.state()?.vlan) return [false, _('Fill in the provider details first.')];
    events.note('owner', 'reconnect');
    return client_runs('restart') ? [true, _('Connecting again. This takes a few seconds.')] :
        [false, _('The internet client did not start.')];
}

function update(action) {
    if (action === 'use-vlan') return use_vlan();
    if (action === 'save') return save();
    if (action === 'erase') {
        return change(function() {
            system([client, 'stop']);
            let written = saved.save({ vlan: '', priority: '', label: '', user: '', secret: '', slid: '', six: '' });
            if (written) events.note('owner', 'erase');
            return written;
        }, _('Provider details erased.'), _('Could not erase. Try again.'));
    }
    return [false, _('Invalid option.')];
}

// After a refusal the form shows again what was typed, except a password that
// the page never shows.
function answer(page, feedback) {
    let form = feedback[0] ? null : (name) => { let v = http.formvalue(name); return type(v) == 'string' && name != 'secret' ? v : null; };
    include(page, { feedback, form });
}

return {
    answer, status, gem_pending, vlan_mismatch, unread: () => unread, identity, power_on, uses, internet, six, extras, save_extras, reconnect,
    offer: (state) => offer(state.net, state.data),
    apply: function() {
        answer('net', alone(() => update(http.formvalue('action'))));
    }
};
