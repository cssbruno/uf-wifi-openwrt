// The panel's password and the return to the original settings. The page
// never shows a password, and only a hash reaches flash.
const fs = require('fs');
const saved = require('luci.ufsaved');
const gate = require('luci.ufgate');
const restart = require('luci.controller.ufrestart');
const letters = './0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz';

function known(password) {
    if (type(password) != 'string' || password === '') return false;
    let session = ubus.call('session', 'login', { username: ctx.authuser, password, timeout: 5 });
    if (type(session?.ubus_rpc_session) != 'string') return false;
    ubus.call('session', 'destroy', { ubus_rpc_session: session.ubus_rpc_session });
    return true;
}

// null, or why this password does not open anything. "text" is for a wrong one.
function refused(password, text) {
    if (!gate.enter(http)) return gate.refused();
    if (!known(password)) return text;
    gate.passed();
    return null;
}

function hash(password) {
    let from = fs.open('/dev/urandom', 'r'), raw = from?.read(16), salt = '';
    from?.close();
    if (length(raw) != 16) return null;
    for (let i = 0; i < 16; i++) salt += substr(letters, ord(raw, i) & 63, 1);
    let out = require('luci.core').crypt(password, '$6$' + salt);
    return match(out ?? '', /^\$6\$[.\/0-9A-Za-z]{16}\$[.\/0-9A-Za-z]{86}$/) ? out : null;
}

function change() {
    let next = http.formvalue('next');
    let problem = refused(http.formvalue('current'), _('The current password does not match.'));
    if (problem) return [false, problem];
    if (type(next) != 'string' || !match(next, /^[ -~]+$/) || length(next) < 8 || length(next) > 64)
        return [false, _('Use 8 to 64 letters, numbers or symbols, without accents.')];
    if (next !== http.formvalue('again')) return [false, _('The two new passwords are not the same.')];
    let secret = hash(next), login = null;
    if (!secret) return [false, _('Could not prepare the password. The current one still applies.')];
    uci.load('rpcd');
    uci.foreach('rpcd', 'login', s => { if (s.username == ctx.authuser) login = s['.name']; });
    if (!login) return [false, _('Panel user not found. Nothing changed.')];
    if (!saved.save({ panel: secret })) return [false, _('Could not save. The current password still applies.')];
    if (uci.set('rpcd', login, 'password', secret) && uci.commit('rpcd')) {
        // SSH, if the owner adds it, asks for the same one.
        system(['/usr/libexec/uf-packages', 'password']);
        return [true, _('Panel password changed.')];
    }
    return [false, restart.later(_('Password saved. It applies after a restart.'))];
}

function update() {
    let action = http.formvalue('action');
    if (action === 'password') return change();
    if (action !== 'erase-all') return [false, _('Invalid option.')];
    if (http.formvalue('sure') !== 'yes') return [false, _('Tick the confirmation to erase everything.')];
    if (!saved.erase()) return [false, _('Could not erase all the data. Try again.')];
    // Programs and files go at the start of the next start-up.
    if (system(['/usr/libexec/uf-root', 'erase'])) return [false, _('Could not erase all the data. Try again.')];
    fs.unlink('/tmp/uf-luci/slid');
    return [true, restart.later(_('Everything erased. Restart the router to return to the original settings.'))];
}

return {
    refused, wrong: gate.wrong,
    apply: function() {
        include('access', { feedback: update() });
    }
};
