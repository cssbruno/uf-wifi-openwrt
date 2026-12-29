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
    let x = match(fs.readfile(work + 'state') ?? '', /^(writing|refused|broken|unknown|unreadable|done)( ([0-9]{1,10}))?\n$/);
    if (!x) return null;
    return x[1] === 'writing' && !alive(x[3] ?? '0') ? 'broken' : x[1];
}

// A restart needs a confirmed image in flash.
const held = () => state() in [ 'writing', 'broken', 'unknown', 'unreadable' ];

function percent() {
    let x = match(fs.readfile(work + 'progress') ?? '', /([0-9]{1,4}) ([1-9][0-9]{0,3})\n$/);
    // The last block precedes the full readback. Only 'done' earns 100%.
    return x ? min(99, int(x[1] * 100 / x[2])) : 0;
}

// Keep the restart block in place until its replacement is complete.
function publish(name, text) {
    let part = work + name + '.new';
    return fs.writefile(part, text) === length(text) && fs.readfile(part) === text && fs.rename(part, work + name);
}

// An interrupted write may already have erased its own header. Outside that
// case only a recognized header with damaged contents permits repair here.
function hold(status) {
    let now = state();
    if (now === 'broken') return true;
    if (now in [ 'writing', 'done', 'unknown' ]) return false;
    fs.unlink(work + 'running');
    return publish('state', status + '\n') && status === 'broken';
}

// The checksum of the image in flash. It takes the router a few seconds, so
// only once after each start. cgi-upload also needs the folder.
function running() {
    fs.mkdir('/tmp/uf-update', 0700);
    // After a refused write and a failed read the cached value is too old.
    let recheck = state() === 'unreadable';
    let known = recheck ? null : fs.readfile(work + 'running');
    if (!match(known ?? '', /^[0-9a-f]{8}$/)) {
        known = match(tool('running') ?? '', /^image=v1 flash=([0-9a-f]{8}|broken|unknown)\n$/)?.[1] ?? '';
        if (known in [ 'broken', 'unknown' ]) {
            hold(known);
            return null;
        }
        if (known) {
            fs.writefile(work + 'running', known);
            if (recheck && state() === 'unreadable') publish('state', 'refused\n');
        }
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
    if (match(text, /Could not read the file/)) return _('The router could not read the file. Send it again.');
    if (match(text, /previous image is intact/)) return _('The write failed. The previous image is intact.');
    if (held()) return _('Router memory not responding.');
    return _('The flash did not answer as expected. Keep the router on and try again.');
}

// The file that waits: its checksum, its size and what it would replace.
function waiting(dir) {
    let x = match(tool('check ' + (dir ?? work) + 'image', work + 'error') ?? '', /^image=v1 file=([0-9a-f]{8}) size=([0-9]+) flash=([0-9a-f]{8}|broken|unknown)( bank=0)?\n$/);
    if (!x) return null;
    let damaged = x[3] in [ 'broken', 'unknown' ];
    if (damaged && !hold(x[3])) return null;
    return { first: !!x[4], crc: x[1], size: sprintf(_('%.1f MB'), x[2] / 1048576.0), old: damaged ? null : x[3] };
}

// Once the first sector has been erased, a stopped write may leave neither
// header nor marker for uf-settings. Remember the policy in RAM at confirmation
// for precisely this image. Even then a required signature is checked anew.
function unsigned(crc, confirm, dir) {
    dir ??= work;
    const file = dir + 'image';
    let key = extra.load()?.signer, sum;
    let saved = state() === 'broken' ? match(fs.readfile(work + 'policy') ?? '',
        /^([0-9a-f]{8}) ([0-9a-f]{64}) (off|RW[A-Za-z0-9+\/]{54})\n$/) : null;
    // A failed field read followed by a successful status check can look
    // like an empty setting. It cannot cancel a key during a retry.
    if (saved && saved[3] !== 'off' && !key) key = null;
    if (confirm || key == null) {
        sum = require('digest').sha256_file(file);
        if (!match(sum ?? '', /^[0-9a-f]{64}$/)) return 'no answer';
    }
    if (key == null) {
        if (!saved || saved[1] !== crc || saved[2] !== sum) return 'no answer';
        key = saved[3] === 'off' ? '' : saved[3];
    }
    if (key) {
        if (!publish('key', 'untrusted comment: UF-WIFI\n' + key + '\n')) return 'no answer';
        if (system(`usign -V -q -m ${file} -p ${work}key -x ${dir}sign > /dev/null 2>&1 9>&-`) !== 0) return 'not signed';
    }
    if (confirm && !publish('policy', crc + ' ' + sum + ' ' + (key || 'off') + '\n')) return 'no answer';
    return null;
}

function checked(dir) {
    let found = waiting(dir), wrong = found ? unsigned(found.crc, false, dir) : null;
    if (wrong) {
        return { feedback: [false, reason(wrong) + ' ' + _('Nothing was changed.')] };
    }
    if (state() === 'refused') fs.unlink(work + 'state');
    if (!found) {
        return { feedback: [false, reason(said()) + ' ' + _('Nothing was changed.')] };
    }
    if (found.crc === found.old && state() !== 'broken') {
        return { feedback: [true, reason('already holds') + ' ' + _('Nothing was changed.')] };
    }
    return { found };
}

// The parts in their order, each one gone once it is in the file. The last bytes
// wait, because they may be a signature.
function join_parts(count, dir) {
    let good = count > 0 && count <= 20, held = '', total = 0;
    let out = good ? fs.open(dir + 'image', 'w', 0600) : null;
    good = !!out;
    fs.unlink(dir + 'sign');
    for (let i = 0; i < 100; i++) {
        let part = sprintf('%spart%02d', work, i), text = good && i < count ? fs.readfile(part) : null;
        fs.unlink(part);
        if (i >= count || !good) continue;
        let size = length(text ?? '');
        total += size;
        if (!size || size > 524288 || total > 10223727) {
            good = false;
            continue;
        }
        text = held + text;
        let go = max(length(text) - tail, 0);
        held = substr(text, go);
        if (go && out.write(substr(text, 0, go)) != go) good = false;
        gc();
    }
    let sign = match(held, /^UF-SIGNED\n([A-Za-z0-9+\/=]{100})\n$/);
    if (sign) {
        let body = 'untrusted comment: UF-WIFI\n' + sign[1] + '\n';
        if (fs.writefile(dir + 'sign', body) !== length(body)) good = false;
    }
    else if (length(held) && out?.write(held) != length(held)) good = false;
    return out?.close() && good;
}

// Keep the last usable file until its replacement has passed every check.
function replace(dir) {
    let side = work + 'sign', saved = work + 'previous', had = !!fs.stat(side);
    if (had && !fs.rename(side, saved)) return false;
    if ((!fs.stat(dir + 'sign') || fs.rename(dir + 'sign', side)) && fs.rename(dir + 'image', file)) {
        fs.unlink(saved);
        return true;
    }
    if (had) fs.rename(saved, side);
    else fs.unlink(side);
    return false;
}

function check() {
    let retry = state() === 'broken', dir = retry ? work + 'next/' : work;
    if (retry) fs.mkdir(work + 'next', 0700);
    let result = join_parts(int(http.formvalue('parts') ?? 0), dir) ? checked(dir) : null;
    if (result?.found && (!retry || replace(dir))) return result;
    fs.unlink(dir + 'image');
    fs.unlink(dir + 'sign');
    if (result?.feedback) return result;
    return { feedback: [false, _('The file did not arrive. Check the connection to the router and try again.')] };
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
    if (!fs.stat(file)) return { feedback: [false, _('The file is not the one from before. Choose it again.')] };
    let wrong = unsigned(crc, true);
    if (wrong) return { feedback: [false, wrong === 'no answer' ? _('Router memory not responding.') : reason(wrong)] };
    if (system(`command -v setsid >/dev/null && test -x ${worker}`) !== 0 || !publish('state', 'writing 0\n'))
        return { feedback: [false, _('The update did not begin. Try again.')] };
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
    if (!extra.store(o)) return [false, require('luci.controller.ufmore').unsaved(o)];
    fs.unlink(work + 'policy');
    return [true, key ? _('On. This page now takes only images that you signed.') : _('Off. This page takes every image of this router.')];
}

function update() {
    let action = http.formvalue('action');
    if (state() in [ 'writing', 'unknown', 'unreadable', 'done' ]) return {};
    if (action === 'signer' || action === 'signer-off') return held() ? {} : { feedback: signer() };
    return action === 'check' ? check() : action === 'write' ? write() : { feedback: [false, _('Invalid option.')] };
}

return {
    state, held, percent, running, waiting,
    problem: () => reason(said()), signer: () => extra.load()?.signer,
    apply: function() { include('update', update()); }
};
