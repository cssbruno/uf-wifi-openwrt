// The panel's password and the return to the original settings. The page
// never shows a password, and only a hash reaches flash.
const fs = require('fs');
const saved = require('luci.ufsaved');
const gate = require('luci.ufgate');
const restart = require('luci.controller.ufrestart');
const extra = require('luci.ufextra');
const offered = '/tmp/uf-luci/totp';		// A secret that no phone has proved yet
const letters = './0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz';

function known(password) {
    if (type(password) != 'string' || password === '') return false;
    let session = ubus.call('session', 'login', { username: ctx.authuser, password, timeout: 5 });
    if (type(session?.ubus_rpc_session) != 'string') return false;
    ubus.call('session', 'destroy', { ubus_rpc_session: session.ubus_rpc_session });
    return true;
}

// Whoever is signed in elsewhere has to sign in again. rpcd answers with one
// message for each session.
function others_out() {
    for (let session in ubus.call('session', 'list', {}, 'multiple') ?? [])
        if (session?.data?.username && session.ubus_rpc_session !== ctx.authsession)
            ubus.call('session', 'destroy', { ubus_rpc_session: session.ubus_rpc_session });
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
    if (type(next) != 'string' || length(next) < 8 || length(next) > 64 || !match(next, /^[ -~]+$/))
        return [false, _('Use 8 to 64 letters, numbers or symbols, without accents.')];
    if (next !== http.formvalue('again')) return [false, _('The two new passwords are not the same.')];
    let secret = hash(next), login = null;
    if (!secret) return [false, _('Could not prepare the password. The current one still applies.')];
    uci.load('rpcd');
    uci.foreach('rpcd', 'login', s => { if (s.username == ctx.authuser) login = s['.name']; });
    if (!login) return [false, _('Panel user not found. Nothing changed.')];
    if (!saved.save({ panel: secret })) return [false, _('Could not save. The current password still applies.')];
    if (uci.set('rpcd', login, 'password', secret) && uci.commit('rpcd')) {
        others_out();
        // SSH, if the owner adds it, asks for the same one.
        system(['/usr/libexec/uf-packages', 'password']);
        return [true, _('Panel password changed.')];
    }
    return [false, restart.later(_('Password saved. It applies after a restart.'))];
}

// Two-step sign-in. The secret is on the page only until the phone has proved
// that it knows it.
function steps() {
    let o = extra.load();
    return { on: !!o?.totp, broken: o == null, clock: !!fs.stat('/tmp/uf-clock') };
}

function start_steps() {
    let problem = refused(http.formvalue('current'), _('The password does not match.'));
    if (problem) return { feedback: [false, problem] };
    if (!fs.stat('/tmp/uf-clock')) return { feedback: [false, _('The codes need the time from the internet, and the router does not have it yet.')] };
    let secret = gate.new_secret(), to = secret && fs.open(offered, 'w', 0600);
    if (!to?.write(secret) || !to.close()) return { feedback: [false, _('Could not make a key. Try again.')] };
    return { offer: secret };
}

function finish_steps() {
    let secret = fs.readfile(offered), o = extra.load(), keys = extra.keys();
    if (!secret || o == null || keys == null) return { feedback: [false, _('Could not save. Start again.')] };
    if (!gate.fits(secret, http.formvalue('code'))) return { offer: secret, feedback: [false, _('This code does not match. Wait for the next one on the phone.')] };
    keys.totp = secret;
    o.totp = true;
    if (!extra.store(o, keys)) return { offer: secret, feedback: [false, require('luci.controller.ufmore').unsaved(o)] };
    fs.unlink(offered);
    others_out();
    return { feedback: [true, _('On. From the next sign-in on, this panel also asks for a code.')] };
}

function stop_steps() {
    let problem = refused(http.formvalue('current'), _('The password does not match.')), o = extra.load(), keys = extra.keys();
    if (problem) return [false, problem];
    if (o == null || keys == null) return [false, _('Router memory not responding. Nothing was changed.')];
    delete keys.totp;
    o.totp = false;
    return extra.store(o, keys) ? [true, _('Off. The password is enough to sign in.')] : [false, require('luci.controller.ufmore').unsaved(o)];
}

function update() {
    let action = http.formvalue('action');
    if (action === 'password') return change();
    if (action === 'steps-off') return stop_steps();
    if (action !== 'erase-all') return [false, _('Invalid option.')];
    if (http.formvalue('sure') !== 'yes') return [false, _('Tick the confirmation to erase everything.')];
    if (!saved.erase()) return [false, _('Could not erase all the data. Try again.')];
    // Programs and files go at the start of the next start-up.
    if (system(['/usr/libexec/uf-root', 'erase'])) return [false, _('Could not erase all the data. Try again.')];
    fs.unlink('/tmp/uf-luci/slid');
    return [true, restart.later(_('Everything erased. Restart the router to return to the original settings.'))];
}

return {
    refused, wrong: gate.wrong, steps,
    apply: function() {
        let action = http.formvalue('action');
        include('access', action === 'steps' ? start_steps() : action === 'steps-on' ? finish_steps() : { feedback: update() });
    }
};
