// SPDX-License-Identifier: GPL-2.0-only
// The Update page: a new image from the owner's computer. cgi-upload puts it
// in RAM, in parts. uf-image checks it, and uf-update writes it in the background.
const fs = require('fs');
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
    if (match(text, /not an image|no file/)) return _('This is not an image of this router. Choose the file UF-WIFI-FIBER-BANK1.uImage.');
    if (match(text, /too large/)) return _('The file is too large.');
    if (match(text, /incomplete/)) return _('The file is incomplete or damaged. Copy it again and try once more.');
    if (match(text, /already holds/)) return _('The router already has this image.');
    if (match(text, /changed in the meantime/)) return _('The file is not the one from before. Choose it again.');
    return _('The flash did not answer as expected. Restart the router and try again.');
}

// The file that waits: its checksum, its size and what it would replace.
function waiting() {
    let x = match(tool('check ' + file, work + 'error') ?? '', /^image=v1 file=([0-9a-f]{8}) size=([0-9]+) flash=([0-9a-f]{8}|broken)\n$/);
    return x ? { crc: x[1], size: sprintf(_('%.1f MB'), x[2] / 1048576.0), old: x[3] === 'broken' ? null : x[3] } : null;
}

function checked() {
    let found = waiting();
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

// The parts in their order, each one gone once it is in the file.
function join_parts(count) {
    let out = fs.open(file, 'w', 0600), good = !!out && count > 0 && count <= 20;
    for (let i = 0; i < 100; i++) {
        let part = sprintf('%spart%02d', work, i), text = good && i < count ? fs.readfile(part) : null;
        if (i < count && (text == null || out?.write(text) != length(text))) good = false;
        fs.unlink(part);
    }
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
    if (!fs.stat(file)) return { feedback: [false, _('The file is not the one from before. Choose it again.')] };
    if (!fs.writefile(work + 'state', 'writing 0\n')) return { feedback: [false, _('The update did not begin. Try again.')] };
    fs.unlink(work + 'progress');
    // It keeps the lock of this request, so that no other order comes between.
    system(`setsid ${worker} write ${crc}${again ? ' again' : ''} </dev/null >/dev/null 2>&1 &`);
    return {};
}

function update() {
    let action = http.formvalue('action');
    if (state() in [ 'writing', 'done' ]) return {};
    return action === 'check' ? check() : action === 'write' ? write() : { feedback: [false, _('Invalid option.')] };
}

return {
    state, held, percent, running, waiting,
    problem: () => reason(said()),
    apply: function() { include('update', update()); }
};
