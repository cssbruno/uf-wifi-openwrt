// SPDX-License-Identifier: GPL-2.0-only
// The first steps of a new router, on the overview and on the Internet page
// until they are done or hidden. The answer of this power-on stays in RAM, so
// that the pages do not ask the flash every time.
const fs = require('fs');
const saved = require('luci.ufsaved');
const mark = '/tmp/uf-guide';		// "open" or "over"
const original = '/usr/share/uf-wifi', key = '/etc/uf-field/passphrase';

function kept(name) {
    let from = fs.popen('uf-settings get ' + name + ' 2>/dev/null', 'r');
    let text = trim(from?.read('all') ?? '');
    from?.close();
    return text;
}

// The network of the owner, or one that still has the name or the password
// that the router came with.
function own_wifi() {
    // While Wi-Fi starts, the original file is there for a moment.
    if (index(fs.readfile('/tmp/uf-start', 64) ?? '', 'starting') >= 0 && kept('wireless') !== '') return true;
    let was = {}, own = true, c = require('uci').cursor(original), pass = trim(fs.readfile(key, 256) ?? '');
    c.load('wireless');
    c.foreach('wireless', 'wifi-iface', s => { was[s.ssid] = 1; });
    c = require('uci').cursor();
    c.load('wireless');
    c.foreach('wireless', 'wifi-iface', s => { if (was[s.ssid] || (pass !== '' && s.key === pass)) own = false; });
    return own;
}

function over() {
    fs.writefile(mark, 'over');
    return null;
}

// Null when there is nothing to show.
function steps() {
    let now = fs.readfile(mark, 8);
    if (now === 'over') return null;
    let data = saved.state();
    if (!data) return null;
    if (now == null && kept('guide') === 'off') return over();
    let list = [
        { name: _('Panel password'), done: kept('panel') !== '', text: _('Choose your own'), to: 'admin/system/admin' },
        { name: _('Wi-Fi name and password'), done: own_wifi(), text: _('Choose your own'), to: 'admin/network/wifi' },
        { name: _('Provider details'), done: !!data.vlan, text: _('Fill in what the provider gave you'), to: 'admin/network/wan' }
    ];
    let open = length(filter(list, step => !step.done));
    // After a later power-on the internet alone brings nothing back.
    if (!open && now !== 'open') return over();
    let online = require('luci.controller.ufnet').status().summary.level == 'good';
    if (!open && online) return over();
    if (now !== 'open') fs.writefile(mark, 'open');
    push(list, { name: _('Internet'), done: online, text: data.vlan ? _('Not connected yet. See what is missing') : _('Comes after the provider details'), to: 'admin/status/connection' });
    return list;
}

return {
    steps, mark,
    hide: function() {
        const page = dispatcher.build_url('admin/status/overview');
        if (!saved.save({ guide: 'off' })) {
            system('logger -t uf-guide -p daemon.err hide_failed stage=store');
            return http.redirect(page + '?guide=save-failed');
        }
        over();
        http.redirect(page);
    }
};
