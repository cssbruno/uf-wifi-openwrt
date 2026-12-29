// SPDX-License-Identifier: GPL-2.0-only
// The Wi-Fi page: name and password of the home and guest networks, QR code and
// card, the hours without Wi-Fi and the choice of the channel.
// Everything lives in the settings of the standard Wireless page, which uf-keep
// carries to flash. A password goes to a page only after a button asked for it.
const fs = require('fs');
const uci = require('uci');
const lan = require('luci.controller.uflan');
const config = '/etc/config/wireless';
const keeper = '/usr/libexec/uf-keep';
const started = '/tmp/uf-keep/wireless';	// From here on a change can be saved
const applied = '/tmp/uf-wifi.applied';
const until = '/tmp/uf-wifi/until';		// The end of a guest network with a time limit, see uf-wifi
const letters = 'abcdefghjkmnpqrstuvwxyz23456789';	// Without the ones that look alike

const text_of = (name) => {
    let text = http.formvalue(name) ?? '';
    return type(text) == 'string' ? text : '';
};
const field = (name) => trim(text_of(name));

function cursor() {
    let c = uci.cursor();
    c.load('wireless');
    return c;
}

const networks = (section) => type(section.network) == 'array' ? section.network : split(section.network ?? '', ' ');

// "open", "password", or "other" for what this page cannot offer.
function security(section) {
    let kind = section.encryption ?? 'none';
    return kind === 'none' ? 'open' : match(kind, /^(psk|sae)/) ? 'password' : 'other';
}

// The kinds of protection that this page offers. WPA3 keeps someone who recorded
// a device joining from trying passwords at home.
const kinds = { 'wpa2': 'psk2+ccmp', 'both': 'sae-mixed', 'wpa3': 'sae' };
const taken = (now, word) => length(word) && (word === now.guest?.key || word === now.smart?.key);

// Which one a network has. "" is one that only the standard page can set.
function protection(section) {
    let kind = split(section?.encryption ?? 'psk2', '+')[0];
    return { psk2: 'wpa2', none: 'open', 'sae-mixed': 'both', 'psk3-mixed': 'both', sae: 'wpa3', psk3: 'wpa3' }[kind] ?? '';
}

// The owner's networks as they are saved, with their passwords. Only for this file.
function saved_networks(c) {
    let home = null, radio = null, guest = null, smart = null;
    c.foreach('wireless', 'wifi-device', s => { radio ??= s; });
    c.foreach('wireless', 'wifi-iface', s => {
        if (s['.name'] === 'guest') guest = s;
        else if (s['.name'] === 'smart') smart = s;
        else if (s.mode === 'ap' && index(networks(s), 'lan') >= 0) home ??= s;
    });
    return { radio, home, guest, smart };
}

function on_air() {
    for (let path in fs.glob('/sys/class/net/phy0-ap*/operstate'))
        if (trim(fs.readfile(path) ?? '') === 'up') return true;
    return false;
}

const seconds_since = (path) => { let made = fs.stat(path)?.mtime; return made ? time() - made : 1e9; };

const uptime = () => +split(fs.readfile('/proc/uptime') ?? '0', '.')[0];

function span(seconds) {
    let h = int(seconds / 3600), m = int(seconds / 60) % 60;
    return h ? h + ' h ' + m + ' min' : m ? m + ' min' : _('less than a minute');
}

// The guest network. What it needs to keep guests apart may have been changed
// on the standard page, and then it does not count as one.
function guests(guest, on, busy, asleep) {
    let whole = !guest || (guest.mode === 'ap' && join(' ', networks(guest)) === 'guest' && guest.isolate === '1');
    let left = guest?.timed ? +trim(fs.readfile(until) ?? '0') - uptime() : 0;
    let wanted = on && guest && whole && guest.disabled !== '1' && (!guest.timed || left > 0);
    let up = wanted && !asleep && !!fs.stat('/sys/class/net/br-guest');
    let problem = wanted && !asleep ? trim(fs.readfile('/tmp/uf-wifi/problem') ?? '') : '';
    let now = up ? _('On') : busy ? _('Starting') : _('Not working');
    return {
        left: wanted ? left : 0, starting: wanted && !asleep && !problem && !up && busy,
        name: guest?.ssid ?? '', protection: protection(guest), open: !!guest && security(guest) === 'open', on: wanted, whole, hours: guest?.timed ?? '',
        text: !whole ? _('Changed on the Wireless page') : !wanted ? _('Off') : asleep ? _('Off by hours') :
            problem === 'clash' ? _('Off, because your provider uses the same addresses') : problem ? _('Not working') :
            guest.timed ? sprintf(_('%s for another %s'), now, span(left)) : now
    };
}

function status() {
    let now = saved_networks(cursor()), radio = now.radio, home = now.home;
    let on = radio && home && radio.disabled !== '1' && home.disabled !== '1', air = on_air();
    let busy = !fs.stat(started) || seconds_since(applied) < 20;
    let c = cursor(), times = c.get('wireless', 'plan', 'hours');
    // What uf-wifi does about the hours: "off", or "skip" if they do not count this time.
    // A staged change only counts once ubus accepted it. A failed rename
    // leaves this marker until the worker can publish the same state.
    let accepted = fs.stat('/tmp/uf-wifi/accepted') ? fs.readfile('/tmp/uf-wifi/hours.new') : null;
    let rest = split(trim(accepted ?? fs.readfile('/tmp/uf-wifi/hours') ?? ''), ' '), asleep = on && rest[0] === 'off';
    let state = asleep ? [ 'idle', _('Off by hours') ] : on && air ? [ 'good', _('On') ] :
        on ? busy ? [ 'busy', _('Starting') ] : [ 'bad', _('Not working') ] : [ 'idle', _('Off') ];
    return {
        level: state[0], headline: state[1], on, radio: !!radio, ready: !!fs.stat(started),
        short: !!home?.key && length(home.key) < 12,
        name: home?.ssid ?? '', security: home ? security(home) : 'open', protection: protection(home), guest: guests(now.guest, on, busy, asleep),
        asleep, skipped: rest[0] === 'skip' && rest[1] === times, hours: lan.hours(times), clock: !!fs.stat('/tmp/uf-clock'),
        channel: radio?.channel ?? 'auto'
    };
}

function replace_file(target, before) {
    let path = target + '.back';
    fs.unlink(path);
    let back = fs.open(path, 'wx', 0600);
    if (!back) return false;
    let written = back.write(before) === length(before) && back.flush(), closed = back.close();
    if (written && closed && fs.rename(path, target)) return true;
    fs.unlink(path);
    return false;
}

function save(change, hours) {
    let lock = fs.open('/tmp/uf-wifi.lock', 'w', 0600);
    if (!lock?.lock('x')) return _('Could not save. The previous settings were kept.');
    if (!fs.stat(started)) return _('The Wi-Fi is still starting. Try again in half a minute.');
    let before = fs.readfile(config), c = cursor(), problem = change(c);
    if (problem) return problem;
    if (before == null) return _('Could not save. The previous settings were kept.');
    // Publish the deadline under the same lock, before enabling timed
    // guests. Keep the old one if the configuration cannot be saved.
    let old;
    if (hours) {
        fs.mkdir('/tmp/uf-wifi', 0700);
        let prior = fs.lstat(until);
        if (prior?.type == 'file') old = fs.readfile(until);
        if ((prior && old == null) || !replace_file(until, (uptime() + hours * 3600) + '\n')) {
            system([ 'logger', '-t', 'uf-wifi', 'event=guest_timer_failed stage=write' ]);
            return _('Could not set the guest network time limit. Nothing was changed.');
        }
    }
    let committed = c.commit('wireless');
    let result = committed ? system([ keeper, 'store', 'wireless' ]) : 1;
    if (result === 0) {
        if (hours === '') fs.unlink(until);
        return null;
    }
    let timer = !hours || (old == null ? fs.unlink(until) : replace_file(until, old));
    if (!timer) system([ 'logger', '-t', 'uf-wifi', 'event=guest_timer_failed stage=restore' ]);
    if ((committed && !replace_file(config, before)) || !timer)
        return _('Could not save. The router could not restore the previous Wi-Fi settings. Check the Wireless page.');
    if (!committed) return _('Could not save. The previous settings were kept.');
    system([ keeper, 'store' ]);		// Takes the notice about it away
    return result === 3 ? _('The router needs a restart first, because you brought back or erased settings. Restart it, then change the Wi-Fi. Nothing was changed now.') : _('Could not save. The previous settings were kept.');
}

// The answer must still reach a phone that is about to lose its connection.
function apply_soon() {
    if (system('test -x /usr/libexec/uf-wifi || exit 1; (sleep 2; /usr/libexec/uf-wifi apply) < /dev/null > /dev/null 2>&1 9>&- &') !== 0)
        return [false, require('luci.controller.ufrestart').later(_('Saved. Restart the router to apply the Wi-Fi settings.'))];
    fs.writefile(applied, '');
    return null;
}

// Up to 32 bytes, as the standard counts them.
function wrong_name(name) {
    return !length(name) || length(name) > 32 || match(name, /[[:cntrl:]]/) ?
        _('A network name has from 1 to 32 characters. Accents and symbols count as more than one.') : null;
}

function wrong_password(word) {
    return match(word, /^[ -~]+$/) && length(word) >= 8 && length(word) <= 63 && word === trim(word) ? null :
        _('A password has from 8 to 63 letters without accents, numbers or symbols, and no space at the ends.');
}

// 16 of 31 letters and numbers. A byte that would favor some of them is left out.
function strong() {
    let from = fs.open('/dev/urandom', 'r'), out = '';
    while (length(out) < 19) {
        let byte = ord(from?.read(1) ?? '');
        if (byte == null) return '';
        if (byte >= 248) continue;
        out += substr(letters, byte % 31, 1);
        if (length(out) < 19 && length(out) % 5 == 4) out += '-';
    }
    return out;
}

// What a phone reads from the picture. These five characters need a backslash.
const escaped = (text) => replace(text, /[\\;,:"]/g, '\\$&');

function code(section) {
    let kind = section.encryption ?? 'none', open = security(section) === 'open';
    return 'WIFI:T:' + (open ? 'nopass' : match(kind, /^sae($|\+)/) ? 'SAE' : 'WPA') + ';S:' + escaped(section.ssid ?? '') + ';' +
        (open ? '' : 'P:' + escaped(section.key ?? '') + ';') + (section.hidden === '1' ? 'H:true;' : '') + ';';
}

function card(which) {
    let section = saved_networks(cursor())[which === 'guest' ? 'guest' : 'home'];
    if (!section?.ssid || security(section) === 'other') return null;
    return { name: section.ssid, open: security(section) === 'open', password: section.key ?? '', code: code(section) };
}

// A new name, another protection and, if there is one, a new password for one network.
function set_network(c, section, name, word, wanted) {
    // What stands there with a space at an end, and was not touched, stays.
    if (name !== trim(section.ssid ?? '')) c.set('wireless', section['.name'], 'ssid', name);
    if (length(word)) c.set('wireless', section['.name'], 'key', word);
    let locked = security(section) === 'password';
    if (!locked && !length(word)) return;
    // What the standard page set stays until the owner chooses another one here.
    if (locked && (!wanted || wanted === protection(section))) return;
    c.set('wireless', section['.name'], 'encryption', kinds[wanted] ?? kinds.wpa2);
    // Management frames follow the protection, unless someone set them by hand.
    c.delete('wireless', section['.name'], 'ieee80211w');
}

// null, or why the choice does not work.
function wrong_kind(kind) {
    return index([ '', 'open' ], kind) >= 0 || kinds[kind] ? null : _('Invalid option.');
}

function save_home() {
    let unchanged = false;
    let name = field('name'), word = text_of('password'), kind = field('kind');
    let problem = wrong_name(name) ?? wrong_kind(kind) ?? (length(word) ? wrong_password(word) : null);
    problem ??= save(c => {
        let now = saved_networks(c), radio = now.radio, home = now.home;
        if (!radio) return _('Radio not found. Restart the router.');
        if (now.guest?.ssid === name) return _('The guest network already has this name.');
        if (now.smart?.ssid === name) return _('The smart home network already has this name.');
        if (!home) {
            if (!length(word)) return _('Choose a password for the new network.');
            c.set('wireless', 'ufiber', 'wifi-iface');
            for (let option, value in { device: radio['.name'], mode: 'ap', network: 'lan' })
                c.set('wireless', 'ufiber', option, value);
            home = { '.name': 'ufiber' };
        }
        if (taken(now, word)) return _('Another network of this router has this password. Your own network needs one that nobody else knows.');
        if (kind === 'open' && security(home) !== 'open') return _('Invalid option.');
        if (kind && kind !== 'open' && security(home) !== 'password' && !length(word)) return _('Choose a password for the new network.');
        unchanged = name === trim(home.ssid ?? '') && !length(word) && (!kind || kind === protection(home));
        set_network(c, home, name, word, kind);
    });
    if (problem) return [ false, problem ];
    if (unchanged) return [true, _('Nothing was changed.')];
    return apply_soon() ?? [ true, _('Saved. The Wi-Fi stops for a few seconds. Join it again on each device if you changed the name, the password or the protection.') ];
}

function turn(on) {
    let problem = save(c => {
        let now = saved_networks(c), radio = now.radio, home = now.home;
        if (!radio || (on && !home)) return _('Set up the network first.');
        c.set('wireless', radio['.name'], 'disabled', on ? '0' : '1');
        if (on) c.delete('wireless', home['.name'], 'disabled');
    });
    if (problem) return [ false, problem ];
    return apply_soon() ?? [ true, on ? _('The Wi-Fi is starting. It takes up to half a minute.') :
        _('The Wi-Fi is turning off, and stays off after a restart. A LAN cable brings you back to this page.') ];
}

// Everything that keeps guests apart is set again each time.
function open_guests() {
    let name = field('name'), word = text_of('password'), hours = field('hours'), kind = field('kind');
    let problem = wrong_name(name) ?? wrong_kind(kind) ?? (length(word) ? wrong_password(word) : null);
    if (index([ '', '1', '4', '24' ], hours) < 0) problem ??= _('Choose for how long.');
    problem ??= save(c => {
        let now = saved_networks(c), radio = now.radio, guest = now.guest;
        if (!radio || radio.disabled === '1' || !now.home || now.home.disabled === '1') return _('Turn the Wi-Fi on first.');
        if (name === now.home.ssid || name === now.smart?.ssid) return _('Give the guest network a name of its own.');
        if (!length(word) && !(guest?.key && security(guest) === 'password')) return _('Choose a password for the guest network.');
        if (length(word) ? word === now.home.key : guest.key === now.home.key) return _('Guests need another password than your own network.');
        if (!guest) c.set('wireless', 'guest', 'wifi-iface');
        for (let option, value in { device: radio['.name'], mode: 'ap', network: 'guest', isolate: '1', disabled: '0' })
            c.set('wireless', 'guest', option, value);
        if (hours) c.set('wireless', 'guest', 'timed', hours);
        else c.delete('wireless', 'guest', 'timed');
        set_network(c, guest ?? { '.name': 'guest' }, name, word, kind);
    }, hours);
    if (problem) return [ false, problem ];
    return apply_soon() ?? [ true, _('The guest network is starting. The Wi-Fi may stop for a few seconds.') ];
}

function close_guests() {
    let problem = save(c => {
        if (!saved_networks(c).guest) return _('There is no guest network.');
        c.set('wireless', 'guest', 'disabled', '1');
    }, '');
    if (problem) return [ false, problem ];
    return apply_soon() ?? [ true, _('The guest network is turning off.') ];
}

// The Wi-Fi of the smart home network, for the Networks page. Lamps and plugs
// often know WPA2 only, and some of them talk to each other.
function smart() {
    let section = saved_networks(cursor()).smart;
    return { name: section?.ssid ?? '', on: !!section && section.disabled !== '1' };
}

function save_smart(on) {
    let name = field('name'), word = text_of('password');
    let problem = on ? wrong_name(name) ?? (length(word) ? wrong_password(word) : null) : null;
    problem ??= save(c => {
        let now = saved_networks(c), radio = now.radio, section = now.smart;
        if (!on) {
            if (!section) return _('There is no such network.');
            c.set('wireless', 'smart', 'disabled', '1');
            return;
        }
        if (!radio || radio.disabled === '1' || !now.home || now.home.disabled === '1') return _('Turn the Wi-Fi on first.');
        if (name === now.home.ssid || name === now.guest?.ssid) return _('Give this network a name of its own.');
        if (!length(word) && !section?.key) return _('Choose a password for the new network.');
        if ((length(word) ? word : section.key) === now.home.key) return _('This network needs another password than your own network.');
        if (!section) c.set('wireless', 'smart', 'wifi-iface');
        for (let option, value in { device: radio['.name'], mode: 'ap', network: 'smart', disabled: '0' })
            c.set('wireless', 'smart', option, value);
        set_network(c, section ?? { '.name': 'smart' }, name, word, 'wpa2');
    });
    if (problem) return [ false, problem ];
    return apply_soon() ?? [ true, on ? _('The Wi-Fi of the smart home is starting. The other networks may stop for a few seconds.') : _('The Wi-Fi of the smart home is turning off.') ];
}

// uf-wifi reads the new hours by itself within a few seconds.
function save_hours() {
    let times = lan.chosen_hours();
    if (times == null) return [ false, _('Fill in two different times and choose at least one day.') ];
    let problem = save(c => {
        if (!times) {
            c.delete('wireless', 'plan');
            return;
        }
        c.set('wireless', 'plan', 'uf-plan');
        c.set('wireless', 'plan', 'hours', times);
    });
    return problem ? [ false, problem ] : [ true, times ? _('Hours saved. If they are running right now, they count from the next time on.') :
        _('The Wi-Fi stays on at all hours.') ];
}

// How much the other networks on the air would disturb each channel that does
// not overlap with the others. A network counts by its strength, and less if it
// is a few channels away. How busy it is cannot be seen from here.
function channels(list, current) {
    let all = map([ 1, 6, 11 ], number => {
        let c = { number, networks: 0, strongest: null, points: 0 };
        for (let n in list) {
            let away = max(n.channel - number, number - n.channel), signal = n.signal;
            if (away > 4) continue;
            c.networks++;
            if (c.strongest == null || signal > c.strongest) c.strongest = signal;
            c.points += min(max(signal + 95, 1), 65) * (5 - away) / 5.0;
        }
        return c;
    });
    let best = sort([ ...all ], (a, b) => a.points - b.points || a.number - b.number)[0];
    let now = filter(all, c => '' + c.number === current)[0];
    // A small difference is not worth a change.
    let stay = now && now.points - best.points <= 15;
    return { all, best: stay ? now : best, stay, current };
}

function scan() {
    if (!on_air()) return { feedback: [ false, _('Turn the Wi-Fi on first.') ] };
    let answer = ubus.call('iwinfo', 'scan', { device: 'phy0-ap0' });
    if (type(answer?.results) != 'array') return { feedback: [ false, _('The radio could not look around. Try again in a minute.') ] };
    let list = filter(answer.results, n => type(n.channel) == 'int' && n.channel >= 1 && n.channel <= 14 && type(n.signal) == 'int');
    return { found: channels(list, saved_networks(cursor()).radio?.channel) };
}

function use_channel() {
    let number = field('channel');
    if (index([ '1', '6', '11' ], number) < 0) return [ false, _('Invalid channel.') ];
    let problem = save(c => {
        let radio = saved_networks(c).radio;
        if (!radio) return _('Radio not found. Restart the router.');
        c.set('wireless', radio['.name'], 'channel', number);
    });
    if (problem) return [ false, problem ];
    return apply_soon() ?? [ true, sprintf(_('Changing to channel %s. The Wi-Fi stops for a few seconds, and the devices come back by themselves.'), number) ];
}

function update() {
    let action = field('action');
    if (action === 'home') return { feedback: save_home() };
    if (action === 'guest') return { feedback: open_guests() };
    if (action === 'guest-off') return { feedback: close_guests() };
    if (action === 'suggest' || action === 'suggest-guest') return { suggested: strong() };
    if (action === 'on' || action === 'off') return { feedback: turn(action === 'on') };
    if (action === 'wake') {
        if (system([ '/usr/libexec/uf-wifi', 'on' ]) !== 0)
            return { feedback: [false, _('The Wi-Fi did not start. Try again.')] };
        fs.writefile(applied, '');
        return { feedback: [ true, _('The Wi-Fi is starting, and stays on until its hours begin again.') ] };
    }
    if (action === 'hours') return { feedback: save_hours() };
    if (action === 'scan') return scan();
    if (action === 'channel') return { feedback: use_channel() };
    if (action === 'show') {
        let shown = card(field('which'));
        return shown ? { shown } : { feedback: [ false, _('There is no password to show for this network.') ] };
    }
    return { feedback: [ false, _('Invalid option.') ] };
}

return {
    status, escaped, strong, channels, smart, save_smart, days: lan.days,
    apply: function() { include('wifi', update()); }
};
