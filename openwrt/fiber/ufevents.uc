// SPDX-License-Identifier: GPL-2.0-only
// The history of the fiber connection, in RAM until the next power-on. The
// services append lines to "new", see uf-note. This sorts them into "history",
// which keeps the last events and the sums. Times are seconds since power-on:
// the clock jumps when the internet first sets it.
const fs = require('fs');
const place = '/tmp/uf-events', folder = place + '/';
const most = 200, size = 48000, unread = 65536;
const day = 86400;

const uptime = () => +match(fs.readfile('/proc/uptime') ?? '', /^[0-9.]+/)?.[0] || 0;

function ready() {
    let own = fs.lstat(place);
    if (own?.type == 'directory') return !own.uid;
    if (own) fs.unlink(place);
    return !!fs.mkdir(place, 0700);
}

function note(...words) {
    if (!ready()) return;
    let out = fs.open(folder + 'new', 'a', 0600);
    if (!out) return;
    out.write(sprintf('\n%.2f %s .', uptime(), join(' ', words)));
    out.close();
}

// "from" is where the history begins: the power-on, or later if it was lost.
const fresh = (from) => ({
    v: 1, from, list: [ { first: from, last: from, n: 1, code: from ? 'lost' : 'boot', args: [] } ],
    laser: false, registered: false, online: false, ever: false, since: from, counted: false, renewing: false,
    asked: -day, stopped: -day, trips: 0, drops: 0, offline: 0, gaps: []
});

const number = (v) => type(v) == 'int' || type(v) == 'double';

// A damaged file must never break a page.
function valid(s) {
    if (type(s) != 'object' || s.v !== 1 || type(s.list) != 'array' || type(s.gaps) != 'array' || !length(s.list)) return false;
    for (let name, v in fresh(0))
        if (type(v) != type(s[name]) && !(number(v) && number(s[name]))) return false;
    for (let e in s.list)
        if (type(e) != 'object' || !number(e.first) || !number(e.last) || !number(e.n) ||
            type(e.code) != 'string' || type(e.args) != 'array') return false;
    for (let g in s.gaps) {
        if (type(g) != 'array' || length(g) != 4) return false;
        for (let value in g) if (!number(value)) return false;
    }
    return true;
}

// The same event again is one line with a counter.
function add(s, t, code, args, n) {
    let at = length(s.list);
    while (at && s.list[at-1].first > t) at--;
    let last = at ? s.list[at-1] : null;
    if (last?.code === code && join(' ', last.args) === join(' ', args)) {
        last.last = max(last.last, t);
        last.n += n ?? 1;
        return;
    }
    splice(s.list, at, 0, { first: t, last: t, n: n ?? 1, code, args });
    if (length(s.list) > most) shift(s.list);
}

// An interruption that the owner asked for is not the provider's fault. It
// stays in the list, but not in the sums.
function lost(s, t, why, args) {
    if (!s.online) return;
    s.online = false;
    s.since = t;
    s.counted = why != 'stop' && t - s.asked > 90;
    // A new address from the provider takes a moment. That is no interruption,
    // unless the moment gets long.
    s.renewing = s.counted && why == 'renew';
    if (s.renewing) return;
    if (s.counted) s.drops++;
    add(s, t, 'down', [ why, ...args ]);
}

function found(s, t, args) {
    if (s.online) return;
    // What the owner asked for ends here. The next interruption counts again.
    s.asked = -day;
    let quick = s.renewing && t - s.since < 60;
    if (s.renewing && !quick) {
        s.drops++;
        add(s, s.since, 'down', [ 'renew' ]);
    }
    if (s.counted && !quick) {
        s.offline += t - s.since;
        push(s.gaps, [ s.since, t, t - s.since, 1 ]);
        if (length(s.gaps) > 100) {
            let a = shift(s.gaps), b = s.gaps[0];
            s.gaps[0] = [ a[0], b[1], a[2] + b[2], a[3] + b[3] ];
        }
    }
    s.online = s.ever = true;
    s.counted = s.renewing = false;
    s.since = t;
    if (!quick) add(s, t, 'up', args);
}

// Two services see the same change, one every second and one every ten. The
// first line counts, the second one says nothing new.
function take(s, t, words) {
    let what = shift(words), x;
    switch (what) {
    case 'owner':
        s.asked = t;
        // The laser goes off and on again, often between two looks at the line.
        if (words[0] == 'save' || words[0] == 'erase') s.registered = false;
        return add(s, t, what, words);
    case 'laser':
        if (words[0] == 'on') {
            if (!s.laser) add(s, t, what, words);
            s.laser = true;
            return;
        }
        if (words[0] != 'refused') s.laser = s.registered = false;
        return add(s, t, what, words);
    case 'stop':
        x = match(join(' ', words), /^last=([a-z]+) phase=([0-7]) trips=([0-9]+)$/);
        if (!x || +x[3] <= s.trips) return;
        add(s, t, what, [ x[1], x[2] ], +x[3] - s.trips);
        s.trips = +x[3];
        s.stopped = t;
        s.registered = false;
        return;
    case 'line':
        if (length(words) != 1 || (words[0] != 'up' && words[0] != 'down')) return;
        if (words[0] == (s.registered ? 'up' : 'down')) return;
        s.registered = words[0] == 'up';
        return add(s, t, what, words);
    case 'up':
        return found(s, t, words);
    case 'down':
        // Without light the client only sees that its service is gone.
        if (words[0] == 'line') words[0] = t - s.stopped < 15 ? 'light' : 'service';
        return lost(s, t, shift(words), words);
    case 'clear':
        return lost(s, t, 'crash', words);
    case 'net':
        return add(s, t, what, words);
    case 'restart':
        // It comes with the clock, minutes after the start that it explains.
        if (s.list[0].code == 'boot') s.list[0].args = words;
        return;
    }
}

const known = /^([0-9]{1,9}[.][0-9]{2}) ((owner|laser|stop|line|up|down|clear|net|restart)( [a-z0-9=]{1,16}){0,4}) [.]$/;

function lines(text) {
    let out = [];
    for (let line in split(text ?? '', '\n')) {
        let x = match(line, known);
        if (x) push(out, { t: +x[1], i: length(out), words: split(x[2], ' ') });
    }
    return sort(out, (a, b) => a.t < b.t ? -1 : a.t > b.t ? 1 : a.i - b.i);
}

// Something else under this name would stay in the way for good.
function plain(path) {
    let found = fs.lstat(path);
    if (found && found.type != 'file' && !fs.unlink(path)) fs.rmdir(path);
}

function tail(path) {
    let from = fs.open(path, 'r');
    if (!from) return null;
    let long = (fs.stat(path)?.size ?? 0) > unread;
    if (long) from.seek(-unread, 2);
    let text = from.read(unread);
    from.close();
    // The first line may have lost its beginning.
    return long && text ? substr(text, index(text, '\n') + 1) : text;
}

function store(s) {
    let text = sprintf('%J', s);
    while (length(text) > size && length(s.list) > 1) {
        s.list = slice(s.list, length(s.list) / 4 + 1);
        text = sprintf('%J', s);
    }
    let path = folder + 'history.new';
    fs.unlink(path);
    let out = fs.open(path, 'wx', 0600);
    let done = out?.write(text), closed = out?.close();
    if (done === length(text) && closed && fs.rename(path, folder + 'history')) return true;
    fs.unlink(path);
    return false;
}

function load(news) {
    let s = null, now = uptime();
    let text = fs.readfile(folder + 'history', size + 1);
    try { s = json(text); } catch (e) { s = null; }
    if (valid(s) && s.since <= now) return s;
    // The services write from the first minutes on. Without a file and without
    // their early lines, part of the history is gone.
    let from = min(news[0]?.t ?? now, now);
    return fresh(text != null || from > 600 ? from : 0);
}

// The history up to now. If it cannot be stored, the new lines stay where they
// are for the next time.
function read() {
    if (!ready()) return fresh(uptime());
    let lock = fs.open(folder + 'lock', 'w', 0600), mine = false;
    for (let i = 0; i < 20 && lock && !mine; i++) {
        mine = !!lock.lock('xn');
        if (!mine) sleep(50);
    }
    // "taken" is left over only if the last time was cut short.
    if (mine) {
        for (let name in [ 'history', 'taken', 'overflow', 'new' ]) plain(folder + name);
        if (!fs.stat(folder + 'taken') && !fs.rename(folder + 'overflow', folder + 'taken'))
            fs.rename(folder + 'new', folder + 'taken');
    }
    let taken = tail(folder + 'taken'), overflow = tail(folder + 'overflow'), rest = tail(folder + 'new');
    let news = lines(taken), later = lines(overflow == null ? rest : overflow + '\n' + (rest ?? ''));
    let s = load(length(news) ? news : later);
    for (let item in news) take(s, item.t, item.words);
    if (mine && (taken != null || !fs.stat(folder + 'history')) && store(s)) fs.unlink(folder + 'taken');
    for (let item in later) take(s, item.t, item.words);
    // Keep the latest overflow while an unsaved batch blocks rotation.
    // Rename so a concurrent writer never appends to a discarded copy of "new".
    if (mine && (fs.stat(folder + 'new')?.size ?? 0) > 2 * unread && fs.stat(folder + 'taken'))
        fs.rename(folder + 'new', folder + 'overflow');
    if (lock) lock.close();
    return s;
}

// Interruptions since "start", with the one that lasts.
function sums(s, start, now) {
    let drops = 0, offline = 0;
    for (let g in s.online || !s.counted ? s.gaps : [ ...s.gaps, [ s.since, now, now - s.since, 1 ] ]) {
        if (g[1] <= start) continue;
        if (g[0] >= start) drops += g[3];
        offline += min(g[2], g[1] - max(g[0], start));
    }
    return { drops, offline };
}

function totals(s) {
    let now = uptime(), open = !s.online && s.counted ? now - s.since : 0;
    return {
        now, since: s.since, online: s.online, ever: s.ever, from: s.from,
        all: { drops: s.drops, offline: s.offline + open }, day: sums(s, now - day, now)
    };
}

return { note, read, totals, uptime };
