// SPDX-License-Identifier: GPL-2.0-only
// One text file with everything that the router keeps in flash, and the way
// back. The file goes to the browser and is never written on the router.
const fs = require('fs');
const digest = require('digest');
const saved = require('luci.ufsaved');
const access = require('luci.controller.ufaccess');
const restart = require('luci.controller.ufrestart');
const extra = require('luci.ufextra');
const first = 'UF-WIFI settings 1';
// The fields of settings.h. A file with another one is from another version.
const names = [
    'serial', 'mac', 'slid', 'user', 'secret', 'vlan', 'wireless', 'system', 'luci', 'packages', 'keys', 'panel', 'priority',
    'label', 'vlans', 'devices', 'forwards', 'dns', 'restart', 'guide', 'six', 'guard', 'known', 'extras', 'saved'
];

const files = [ 'system', 'luci', 'wireless' ];

// uf-keep keeps an oversized file on the filesystem. In that case "get all"
// can still contain the older version, and presenting it as current loses data.
function copy_problem() {
    for (let name in files)
        if (fs.stat('/etc/config/' + name)?.size > 3069)  // 4092 bytes in base64
            return _('Some Wi-Fi or system settings are too long for a backup. Shorten long notes, lists or scheduled tasks before downloading a copy.');
    if (fs.readfile('/tmp/uf-keep/missed'))
        return _('Some changes have not been saved. Resolve the warnings above before downloading a copy.');
    return null;
}

function everything() {
    let from = fs.popen('uf-settings get all 2>/dev/null', 'r');
    let text = from?.read('all') ?? '';
    return from?.close() === 0 ? text : null;
}

// The last line proves that the file is whole. It is not a signature.
const seal = (body) => 'sha256=' + digest.sha256(body) + '\n';

function open_file(text) {
    if (type(text) != 'string') return _('Choose a file or paste its contents.');
    text = trim(replace(text, /\r/g, ''));
    if (text === '') return _('Choose a file or paste its contents.');
    let lines = split(text, '\n'), last = pop(lines), fields = {};
    if (lines[0] !== first)
        return match(lines[0] ?? last, /^UF-WIFI settings /) ? _('This file is from another version of the router software.') :
            _('This is not a settings file of this router.');
    if (last + '\n' !== seal(join('\n', lines) + '\n')) return _('The file is incomplete or was changed.');
    shift(lines);
    for (let name in names) fields[name] = '';
    for (let line in lines) {
        let at = index(line, '='), name = substr(line, 0, max(at, 0));
        if (at < 1 || index(names, name) < 0) return _('This file is from another version of the router software.');
        if (fields[name] !== '' || at + 1 == length(line)) return _('The file is incomplete or was changed.');
        fields[name] = substr(line, at + 1);
    }
    return fields;
}

// Two-step sign-in and the owner's key for updates end only on their own pages,
// which ask for the password. Other settings that come back do not end them.
function locks() {
    let o = extra.load(), keys = extra.keys();
    if (o == null || keys == null) return null;
    return (fields) => {
        if (!o.totp && !o.signer) return true;
        // The fields of a file that is not saved yet, or what the flash has now.
        let part = (name) => { try { return json(b64dec(fields[name])); } catch (e) { return {}; } };
        let now = fields ? extra.clean(part('extras')) : extra.load(), now_keys = fields ? extra.clean_keys(part('keys')) : extra.keys();
        if (now == null || now_keys == null) return false;
        if ((!o.totp || (now.totp && now_keys.totp === keys.totp)) && (!o.signer || now.signer === o.signer)) return true;
        if (o.totp) {
            now.totp = true;
            now_keys.totp = keys.totp;
        }
        if (o.signer) now.signer = o.signer;
        if (!fields) return extra.store(now, now_keys);
        let packed = extra.pack(now, now_keys);
        for (let name, value in packed) fields[name] = value;
        return !!packed;
    };
}

// An edited file can have the same reference as the incoming copy, e.g. if
// the edited version was too long to fit in the store. Tell uf-keep to apply
// the copy even then. Only replace a reference after the save was confirmed.
function prepare_files(fields) {
    let good = true, mark = 'restore\n';
    for (let name in files) {
        let note = '/etc/uf-keep/' + name, part = note + '.restore';
        if (!fs.stat(note)) continue;
        let code = fields[name] ?? '';
        if (name !== 'system' && fs.readfile(note) !== digest.sha256(code) + '\n') continue;
        if (fs.writefile(part, mark) === length(mark) && fs.readfile(part) === mark && fs.rename(part, note)) continue;
        fs.unlink(part);
        system(['logger', '-t', 'uf-keep', '-p', 'daemon.err', 'restore_reference_failed', 'file=' + name]);
        good = false;
    }
    return good;
}

// What the file does not have is erased, so that the router ends up exactly
// as it was. uf-settings checks all of it before it writes anything.
function restore() {
    if (http.formvalue('sure') !== 'yes') return [false, _('Tick the confirmation to replace the settings.')];
    let fields = open_file(http.formvalue('file'));
    if (type(fields) == 'string') return [false, fields + ' ' + _('Nothing was changed.')];
    delete fields.saved;	// The router writes down its own time
    let lock = locks();
    let done = lock?.(fields) ? saved.save(fields) : false;
    if (done === null) return [false, _('The router could not confirm the save. Check the settings before trying again.')];
    if (!done) return [false, _('The router refused this file. Nothing was changed.')];
    if (!prepare_files(fields)) return [false, _('The settings were saved, but the router could not prepare all files for the restart. Restore the copy again before restarting.')];
    return [true, restart.later(_('Settings restored. Restart the router now to use them. The panel password is then the one from when the copy was made.'))];
}

// The flash holds the last two saves. What is in use at once needs no restart.
const labels = {
    serial: () => _('Serial number'), mac: () => _('MAC address'), slid: () => _('Provider password (SLID)'), user: () => _('Internet user'), secret: () => _('Internet password'),
    vlan: () => _('Internet VLAN'), priority: () => _('VLAN priority'), label: () => _('VLAN name'), vlans: () => _('Other VLANs'), wireless: () => 'Wi-Fi', system: () => _('System settings'),
    luci: () => _('Panel settings'), packages: () => _('Your programs'), panel: () => _('Panel password'), devices: () => _('Devices'), forwards: () => _('Port forwarding'), dns: () => _('Name servers'),
    restart: () => _('Planned restart'), guide: () => _('First steps list'), six: () => 'IPv6', guard: () => _('Protections'), known: () => _('Allowed devices'), extras: () => _('More options'), keys: () => _('Keys of more options')
};

function date(seconds) {
    if (seconds === 'none') return null;
    let t = localtime(+seconds);
    return sprintf(_('%1$04d-%2$02d-%3$02d, %4$02d:%5$02d'), t.year, t.mon, t.mday, t.hour, t.min);
}

function before(raw) {
    // Exit 1 without a diagnostic means there is no older record. An I/O
    // error also exits 1, but carries a diagnostic on stderr.
    let from = fs.popen('uf-settings previous 2>&1', 'r'), text = from?.read('all') ?? '';
    let status = from?.close();
    if (status === 1 && text === '') return null;
    let x = match(text, /^previous=v1 generation=([1-9][0-9]{0,9}) saved=(none|[0-9]{10}) before=(none|[0-9]{10}) changes=([a-z,+-]*)\n$/);
    if (status !== 0 || !x) {
        system(['logger', '-t', 'uf-saved', '-p', 'daemon.err', 'action=previous', 'result=unavailable']);
        return { problem: _('The router could not read the previous settings. Try again.') };
    }
    let changes = map(x[4] === '' ? [] : split(x[4], ','), item => {
        let sign = match(item, /^[+-]/)?.[0] ?? '', name = substr(item, length(sign));
        if (raw) return { name, sign };
        return { name, sign, label: labels[name]?.() ?? name, text: { '+': _('comes back'), '-': _('is removed') }[sign] ?? _('as it was before') };
    });
    if (raw) return { seen: x[1], changes };
    return { seen: x[1], saved: date(x[2]), before: date(x[3]), changes };
}

function undo() {
    if (http.formvalue('sure') !== 'yes') return [false, _('Tick the confirmation to go back.')];
    let old = before(true);
    if (old?.problem) return [false, old.problem, old];
    if (!old || http.formvalue('seen') !== old.seen) return [false, _('Something else was saved in the meantime. Look at the list again. Nothing was changed.')];
    let lock = locks();
    let undone = lock ? saved.undo(old.seen) : false;
    if (undone === null) return [false, _('The router could not confirm the save. Check the settings before trying again.')];
    if (!undone) return [false, _('Could not go back. The current settings were kept.')];
    let kept = lock();
    let changed = {}, wait = false, run = (command) => { if (system(command)) wait = true; };
    for (let item in old.changes) changed[item.name] = item.sign || '=';
    if (changed.devices || changed.forwards || changed.dns || changed.guard || changed.known) run(['/usr/libexec/uf-lan']);
    if (changed.restart) run(['/etc/init.d/uf-restart', 'restart']);
    if (changed.vlans && changed.vlans !== '-') run(['/usr/libexec/uf-saved', 'vlans']);
    else if (changed.vlans) wait = true;
    for (let name in changed) if (index(['devices', 'forwards', 'dns', 'guard', 'known', 'restart', 'vlans', 'guide', 'label'], name) < 0) wait = true;
    let done = _('The settings from before the last save are back.');
    if (!kept) return [false, done + ' ' + _('Two-step sign-in or your key for updates could not be kept. Look at both now.')];
    return [true, wait ? restart.later(done + ' ' + _('The router uses all of them after a restart.')) : done];
}

function download() {
    let problem = access.refused(http.formvalue('password'), _('The password does not match.'));
    if (problem) return [false, problem];
    problem = copy_problem();
    if (problem) return [false, problem];
    let text = everything();
    if (text == null) return [false, _('Router memory not responding.')];
    if (text === '') return [false, _('Nothing is saved on the router yet.')];
    text = first + '\n' + text;
    http.header('Content-Disposition', 'attachment; filename="uf-wifi-settings.txt"');
    http.header('Cache-Control', 'no-store');
    http.header('X-Content-Type-Options', 'nosniff');
    http.prepare_content('text/plain; charset=UTF-8');
    http.write(text + seal(text));
}

return {
    before, copy_problem,
    apply: function() {
        let action = http.formvalue('action');
        let feedback = action === 'download' ? download() : action === 'restore' ? restore() :
            action === 'undo' ? undo() : [false, _('Invalid option.')];
        if (feedback) include('backup', { feedback });
    }
};
