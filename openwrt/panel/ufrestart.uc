// SPDX-License-Identifier: GPL-2.0-only
// The Restart page: now, or by itself on chosen days. uf-restart does the work.
const fs = require('fs');
const saved = require('luci.ufsaved');
const lan = require('luci.controller.uflan');
const waiting = '/tmp/uf-restart.needed';	// A saved change waits for the restart
const service = '/etc/init.d/uf-restart';

// For whoever saved something that only a restart brings into use. The mark
// stays until the power goes, and every page shows it.
function later(text) {
    fs.writefile(waiting, '');
    return text;
}

// "DDhhmm", as settings.h has it.
function plan() {
    let text = lan.kept('restart'), x = match(text ?? '', /^([0-7][0-9a-f])([01][0-9]|2[0-3])([0-5][0-9])$/);
    let bits = x ? hex(x[1]) : 0, on = filter(lan.days(), (day, i) => bits & (1 << i));
    return { broken: text == null, on: !!bits, bits, time: bits ? x[2] + ':' + x[3] : '', clock: !!fs.stat('/tmp/uf-clock'),
        text: length(on) == 7 ? _('every day') : join(' ', on) };
}

function save_plan() {
    let text = '', bits = 0, at = match(trim(http.formvalue('at') ?? ''), /^([01][0-9]|2[0-3]):([0-5][0-9])$/);
    if (http.formvalue('on') === '1') {
        for (let i = 0; i < 7; i++) if (http.formvalue('day' + i) === '1') bits |= 1 << i;
        if (!bits || !at) return [false, _('Choose at least one day and the time.')];
        text = sprintf('%02x', bits) + at[1] + at[2];
    }
    let done = saved.save({ restart: text });
    if (done === null) return [false, _('The router could not confirm the save. Check the settings before trying again.')];
    if (!done) return [false, _('Could not save. The previous plan was kept.')];
    if (system([service, 'restart'])) return [true, later(_('Plan saved. It counts after a restart.'))];
    return [true, text ? _('Plan saved.') : _('The router does not restart by itself anymore.')];
}

function update() {
    let action = http.formvalue('action');
    if (action === 'restart' && require('luci.controller.ufupdate').held())
        return { feedback: [false, _('Restart is blocked until the router confirms the image in flash. Open the Update page.')] };
    if (action === 'plan') return { feedback: save_plan() };
    if (action !== 'restart') return { feedback: [false, _('Invalid option.')] };
    // It waits for this page to leave, and for the flash.
    return system(['/usr/libexec/uf-restart', 'request']) !== 0 ?
        { feedback: [false, _('The restart did not begin. Try again.')] } : { going: true };
}

return {
    later, plan, days: lan.days,
    apply: function() { include('restart', update()); }
};
