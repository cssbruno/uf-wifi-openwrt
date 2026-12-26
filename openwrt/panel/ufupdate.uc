// SPDX-License-Identifier: GPL-2.0-only
// The Update page: a new image from the owner's computer. cgi-upload puts it
// in RAM, in parts. uf-image checks it, and uf-update writes it in the background.
// With a key of the owner, only images that sign.py signed with it go on. Their
// signature is the end of the file: "UF-SIGNED", 100 letters, each on a line.
const fs = require('fs');
const extra = require('luci.ufextra');
const tail = 111;
const work = '/tmp/uf-update/', file = work + 'image', worker = '/usr/libexec/uf-update';

function tool(words, errors) {
    let from = fs.popen('uf-image ' + words + ' 2>' + (errors ?? '/dev/null') + ' 9>&-', 'r');
    let text = from?.read('all') ?? '';
    return from?.close() === 0 ? text : null;
}

const said = () => fs.readfile(work + 'error') ?? '';

// Whether the program behind "writing" is still there. Until it has written
// down its own number there is a 0.
function alive(id) {
    if (id === '0') return time() - (fs.stat(work + 'state')?.mtime ?? 0) < 15;
    return fs.readfile('/proc/' + int(id) + '/comm') === 'uf-update\n';
}

// null, or one of the words of uf-update.
function state() {
    let x = match(fs.readfile(work + 'state') ?? '', /^(writing|refused|broken|done)( ([0-9]{1,10}))?\n$/);
    if (!x) return null;
    return x[1] === 'writing' && !alive(x[3] ?? '0') ? 'broken' : x[1];
}

// While this is true the flash holds no whole image, or soon will not.
const held = () => state() in [ 'writing', 'broken' ];

function percent() {
    let x = match(fs.readfile(work + 'progress') ?? '', /([0-9]{1,4}) ([1-9][0-9]{0,3})\n$/);
    return x ? min(100, int(x[1] * 100 / x[2])) : 0;
}

// The checksum of the image in flash. It takes the router a few seconds, so
// only once after each start. cgi-upload also needs the folder.
function running() {
    fs.mkdir('/tmp/uf-update', 0700);
    let known = fs.readfile(work + 'running');
    if (!match(known ?? '', /^[0-9a-f]{8}$/)) {
        known = match(tool('running') ?? '', /^image=v1 flash=([0-9a-f]{8})\n$/)?.[1] ?? '';
        if (known) fs.writefile(work + 'running', known);
    }
    return known || null;
}

function reason(text) {
    if (match(text, /not signed/)) return _('This image does not have the signature of your key. Sign it on your computer with openwrt/sign.py.');
    if (match(text, /not an image|no file/)) return _('This is not an image of this router. Choose the file UF-WIFI-FIBER-BANK1.uImage.');
    if (match(text, /too large/)) return _('The file is too large.');
    if (match(text, /incomplete/)) return _('The file is incomplete or damaged. Copy it again and try once more.');
    if (match(text, /already holds/)) return _('The router already has this image.');
    if (match(text, /changed in the meantime/)) return _('The file is not the one from before. Choose it again.');
    return _('The flash did not answer as expected. Restart the router and try again.');
}

// The file that waits: its checksum, its size and what it would replace.
function waiting() {
    let x = match(tool('check ' + file, work + 'error') ?? '', /^image=v1 file=([0-9a-f]{8}) size=([0-9]+) flash=([0-9a-f]{8}|broken)( bank=0)?\n$/);
    return x ? { first: !!x[4], crc: x[1], size: sprintf(_('%.1f MB'), x[2] / 1048576.0), old: x[3] === 'broken' ? null : x[3] } : null;
}

// null, or why the owner's key does not allow this file. "again" is for a flash
// without an image: the file is then one that was allowed before.
function unsigned() {
    let o = extra.load();
    if (o == null) return 'no answer';
    if (!o.signer) return null;
    fs.writefile(work + 'key', 'untrusted comment: UF-WIFI\n' + o.signer + '\n');
    return system(`usign -V -q -m ${file} -p ${work}key -x ${work}sign > /dev/null 2>&1 9>&-`) === 0 ? null : 'not signed';
}

function checked() {
    let found = waiting(), wrong = found ? unsigned() : null;
    if (wrong) {
        fs.unlink(file);
        return { feedback: [false, reason(wrong) + ' ' + _('Nothing was changed.')] };
    }
    if (state() === 'refused') fs.unlink(work + 'state');
    if (!found) {
        fs.unlink(file);
        return { feedback: [false, reason(said()) + ' ' + _('Nothing was changed.')] };
    }
    if (found.crc === found.old) {
        fs.unlink(file);
        return { feedback: [true, reason('already holds') + ' ' + _('Nothing was changed.')] };
    }
    return { found };
}

// The parts in their order, each one gone once it is in the file. The last bytes
// wait, because they may be a signature.
function join_parts(count) {
    let out = fs.open(file, 'w', 0600), good = !!out && count > 0 && count <= 20, held = '';
    fs.unlink(work + 'sign');
    for (let i = 0; i < 100; i++) {
        let part = sprintf('%spart%02d', work, i), text = good && i < count ? fs.readfile(part) : null;
        fs.unlink(part);
        if (i >= count) continue;
        text = held + (text ?? '');
        let go = max(length(text) - tail, 0);
        held = substr(text, go);
        if (length(text) == 0 || (go && out?.write(substr(text, 0, go)) != go)) good = false;
        gc();
    }
    let sign = match(held, /^UF-SIGNED\n([A-Za-z0-9+\/=]{100})\n$/);
    if (sign) fs.writefile(work + 'sign', 'untrusted comment: UF-WIFI\n' + sign[1] + '\n');
    else if (length(held) && out?.write(held) != length(held)) good = false;
    return out?.close() && good;
}

function check() {
    if (!join_parts(int(http.formvalue('parts') ?? 0))) {
        fs.unlink(file);
        return { feedback: [false, _('The file did not arrive. Check the connection to the router and try again.')] };
    }
    return checked();
}

function write() {
    let crc = http.formvalue('crc') ?? '', again = state() === 'broken';
    if (!match(crc, /^[0-9a-f]{8}$/)) return { feedback: [false, _('Invalid option.')] };
    if (http.formvalue('sure') !== 'yes') {
        let result = checked();
        result.feedback ??= [false, _('Tick the confirmation to update.')];
        return result;
    }
    // An abandoned file could have another one's name by now. The program
    // compares the checksum with the one that the page showed.
    if (!fs.stat(file) || unsigned()) return { feedback: [false, _('The file is not the one from before. Choose it again.')] };
    if (!fs.writefile(work + 'state', 'writing 0\n')) return { feedback: [false, _('The update did not begin. Try again.')] };
    fs.unlink(work + 'progress');
    // It keeps the lock of this request, so that no other order comes between.
    system(`setsid ${worker} write ${crc}${again ? ' again' : ''} </dev/null >/dev/null 2>&1 &`);
    return {};
}

// The owner's key. To change it or to do without takes the panel password.
function signer() {
    let o = extra.load(), key = null;
    if (o == null) return [false, _('Router memory not responding. Nothing was changed.')];
    if (http.formvalue('action') === 'signer') {
        for (let line in split(http.formvalue('key') ?? '', '\n')) if (match(trim(line), /^RW[A-Za-z0-9+\/]{54}$/)) key = trim(line);
        if (!key) return [false, _('This is not a public key. Paste the contents of the file that ends in “.pub”.')];
    }
    let problem = require('luci.controller.ufaccess').refused(http.formvalue('password'), _('The password does not match.'));
    if (problem) return [false, problem];
    o.signer = key ?? '';
    if (!extra.store(o)) return [false, _('Could not save. The previous settings were kept.')];
    return [true, key ? _('On. This page now takes only images that you signed.') : _('Off. This page takes every image of this router.')];
}

function update() {
    let action = http.formvalue('action');
    if (action === 'signer' || action === 'signer-off') return { feedback: signer() };
    if (state() in [ 'writing', 'done' ]) return {};
    return action === 'check' ? check() : action === 'write' ? write() : { feedback: [false, _('Invalid option.')] };
}

return {
    state, held, percent, running, waiting,
    problem: () => reason(said()), signer: () => extra.load()?.signer,
    apply: function() { include('update', update()); }
};
