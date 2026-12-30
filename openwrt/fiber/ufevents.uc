// SPDX-License-Identifier: GPL-2.0-only
// The history of the fiber connection, in RAM until the next power-on. The
// services append lines to "new", see uf-note. This sorts them into "history",
// which keeps the last events and the sums. Times are seconds since power-on:
// the clock jumps when the internet first sets it.
const fs = require('fs');
const place = '/tmp/uf-events', folder = place + '/';
// Bound each pending batch at the same size that triggers overflow rotation.
const most = 200, size = 48000, unread = 131072;
const day = 86400, packAt = 512, block = 128;
// /proc/uptime and every line in "new" have two decimal places.
const ticks = (seconds) => int(seconds * 100 + 0.5);

function uptime() {
    let sample = match(fs.readfile('/proc/uptime') ?? '', /^([0-9]{1,9}[.][0-9]{2})[ \t]/);
    return sample ? +sample[1] : null;
}

function ready() {
    let own = fs.lstat(place);
    if (own?.type == 'directory') return !own.uid;
    if (own) fs.unlink(place);
    return !!fs.mkdir(place, 0700);
}

// Fixed diagnostics only, never the event text. Do not use note() to log a
// failure of the history itself. The shell writer shares the same marker.
const report = (message) => system([ 'logger', '-t', 'uf-events', message ]);
// A full /tmp can also prevent creating the marker. In that case still
// report once in this process. Never write into a directory we don't own.
const unmarked = {};
function warnOnce(name, message, own) {
    if (own && !fs.mkdir(folder + name, 0700) && fs.stat(folder + name)?.type == 'directory') return;
    if (!unmarked[name]) report(message);
    unmarked[name] = true;
}

function recovered(name, message) {
    if (fs.rmdir(folder + name) || unmarked[name]) report(message);
    delete unmarked[name];
}

function note(...words) {
    let ok = ready(), now = uptime(), sent = false;
    // Lock the directory before opening "new". The collector needs the
    // exclusive lock only for a rename, never while sorting or publishing.
    let gate = ok && now != null ? fs.open(place, 'r') : null;
    if (gate?.lock('sn') || gate?.lock('sn')) {
        let out = fs.open(folder + 'new', 'a', 0600);
        if (out) {
            let text = sprintf('\n%.2f %s .', now, join(' ', words));
            sent = out.write(text) === length(text) && out.flush();
            sent = out.close() && sent;
        }
    }
    gate?.close();
    if (!sent) warnOnce('incomplete', 'event=append_failed history=incomplete', ok);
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
        if (type(g) != 'array' || (length(g) != 4 && length(g) != 5)) return false;
        for (let i = 0; i < 4; i++) if (!number(g[i])) return false;
        if (length(g) == 5 && (type(g[3]) != 'int' || g[3] < 2 || g[3] > block ||
            type(g[4]) != 'string' || length(g[4]) > 26 * block || !match(g[4], /^[0-9,]+$/))) return false;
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
    s.counted = why != 'stop' && t - s.asked > 90 && (!number(s.changing) || t - s.changing > 90);
    // A new address from the provider takes a moment. That is no interruption,
    // unless the moment gets long.
    s.renewing = s.counted && why == 'renew';
    if (s.renewing) s.beforeRenew = s.since;
    s.since = t;
    if (s.renewing) return;
    if (s.counted) s.drops++;
    add(s, t, 'down', [ why, ...args ]);
}

// Times come from /proc/uptime. Compare centiseconds so a full minute
// (e.g. 100.01 through 160.01) is never rounded down to a quick renewal.
const quickRenewal = (s, t) => ticks(t) - ticks(s.since) < 6000;

function found(s, t, args) {
    if (s.online) return;
    // What the owner asked for ends here. The next interruption counts again.
    s.asked = s.stopped = -day;
    delete s.changing;
    let quick = s.renewing && quickRenewal(s, t);
    if (s.renewing && !quick) {
        s.drops++;
        add(s, s.since, 'down', [ 'renew' ]);
    }
    if (s.counted && !quick) {
        let elapsed = ticks(t) - ticks(s.since);
        s.offline = (ticks(s.offline) + elapsed) / 100.0;
        // A gap that ends before the last day can only affect the lifetime
        // totals above. Keep the others separate so the moving cutoff can
        // fall in the online time between two interruptions.
        while (length(s.gaps) && ticks(s.gaps[0][1]) <= ticks(t) - day * 100) shift(s.gaps);
        push(s.gaps, [ s.since, t, elapsed / 100.0, 1 ]);
    }
    s.online = s.ever = true;
    s.counted = s.renewing = false;
    // A quick renewal does not count as a new connection. Keep the same
    // start time across history reads, even if older entries have rotated.
    s.since = quick && number(s.beforeRenew) && s.beforeRenew >= s.from && s.beforeRenew <= s.since ?
        s.beforeRenew : t;
    delete s.beforeRenew;
    if (!quick) add(s, t, 'up', args);
}

// Two services see the same change, one every second and one every ten. The
// first line counts, the second one says nothing new.
function take(s, t, words) {
    let what = shift(words), x;
    switch (what) {
    case 'owner':
        // Keep the in-flight hangup separate from a confirmed settings change.
        // A refused stop must not cancel an earlier, unrelated owner request.
        if (words[0] == 'changing') {
            s.changing = t;
            return;
        }
        delete s.changing;
        if (words[0] == 'cancel') return;
        s.asked = t;
        // The laser goes off and on again, often between two looks at the line.
        if (words[0] == 'save' || words[0] == 'erase' || words[0] == 'stopped') s.registered = false;
        if (words[0] == 'stopped') return; // Confirmed stop, unsuccessful write.
        return add(s, t, what, words);
    case 'laser':
        if (words[0] == 'on') {
            if (!s.laser) add(s, t, what, words);
            s.laser = true;
            return;
        }
        // A read or order failure says nothing about the actual laser state.
        if (words[0] == 'off' || words[0] == 'ended' || words[0] == 'stuck')
            s.laser = s.registered = false;
        return add(s, t, what, words);
    case 'stop':
        x = match(join(' ', words), /^last=([a-z]+) phase=([0-7]) trips=([0-9]+)$/);
        if (!x || +x[3] <= s.trips) return;
        // The driver reports the cause and phase of only the last trip.
        if (+x[3] > s.trips + 1) add(s, t, 'unreported', [], +x[3] - s.trips - 1);
        add(s, t, what, [ x[1], x[2] ]);
        s.trips = +x[3];
        // A failed shutdown does not confirm that the laser stopped.
        s.stopped = x[1] == 'shutdown' ? -day : t;
        s.registered = false;
        return;
    case 'line':
        if (length(words) != 1 || (words[0] != 'up' && words[0] != 'down')) return;
        if (words[0] == (s.registered ? 'up' : 'down')) return;
        s.registered = words[0] == 'up';
        if (s.registered) s.stopped = -day;
        return add(s, t, what, words);
    case 'up':
        return found(s, t, words);
    case 'down':
        // Without light the client only sees that its service is gone.
        if (words[0] == 'line') words[0] = t >= s.stopped && t - s.stopped < 15 ? 'light' : 'service';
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

function tail(path, batch) {
    let from = fs.open(path, 'r');
    if (!from) return null;
    let long = (fs.stat(path)?.size ?? 0) > unread;
    if (long) {
        batch.truncated = true;
        from.seek(-unread, 2);
    }
    let text = from.read(unread);
    from.close();
    // The first line may have lost its beginning.
    if (!long || !text) return text;
    let start = index(text, '\n');
    return start < 0 ? '' : substr(text, start + 1);
}

// Keep the four totals of a v1 row, plus its exact alternating offline and
// online durations in hundredths. Only the block crossing the cutoff is read
// back in detail. A regular sequence needs just one pair of durations.
function pack(gaps) {
    let first = 0;
    while (first < length(gaps) && gaps[first][3] > 1) first++;
    let n = min(block, length(gaps) - first);
    if (n < 2) return false;
    let widths = [], last, offline = 0, regular = true;
    for (let i = first; i < first + n; i++) {
        let g = gaps[i], a = ticks(g[0]), b = ticks(g[1]);
        if (b < a || (i > first && a < last)) return false;
        if (i > first) push(widths, a - last);
        push(widths, b - a);
        if (b - a != widths[0] || (i > first && a - last != widths[1])) regular = false;
        last = b;
        offline += b - a;
    }
    splice(gaps, first, n, [ gaps[first][0], gaps[first+n-1][1], offline / 100.0, n,
        join(',', regular ? slice(widths, 0, 2) : widths) ]);
    return true;
}

function store(s) {
    while (length(s.gaps) > packAt)
        if (!pack(s.gaps)) break;
    let text = sprintf('%J', s);
    while (length(text) > size) {
        if (!pack(s.gaps)) {
            // Preserve the recent event list and each block's totals. At
            // capacity only the oldest remaining detail has to go.
            let i = 0;
            while (i < length(s.gaps) && length(s.gaps[i]) == 4) i++;
            if (i < length(s.gaps)) pop(s.gaps[i]);
            else if (length(s.gaps) > 1) {
                let a = shift(s.gaps), b = s.gaps[0];
                s.gaps[0] = [ a[0], b[1], a[2] + b[2], a[3] + b[3] ];
            } else if (length(s.list) > 1)
                s.list = slice(s.list, length(s.list) / 4 + 1);
            else return false;
        }
        text = sprintf('%J', s);
    }
    let path = folder + 'history.new';
    fs.unlink(path);
    let out = fs.open(path, 'wx', 0600);
    // Without "flush" a full disk is no error for a short text.
    let done = out?.write(text) === length(text) && out.flush(), closed = out?.close();
    if (done && closed && fs.rename(path, folder + 'history')) return true;
    fs.unlink(path);
    return false;
}

function load(now) {
    let s = null;
    let text = fs.readfile(folder + 'history', size + 1);
    try { s = json(text); } catch (e) { s = null; }
    return valid(s) && (now == null || s.since <= now) ? s : null;
}

// Shell and ucode writers hold a shared lock from before open to after
// close. If someone is appending, leave the batch for the next collection.
function rotate(name, overflow) {
    let gate = fs.open(place, 'r');
    if (gate?.lock('xn')) {
        if (overflow || !fs.rename(folder + 'overflow', folder + name))
            fs.rename(folder + 'new', folder + name);
    }
    gate?.close();
}

// The history up to now. If it cannot be stored, the new lines stay where they
// are for the next time.
function read() {
    if (!ready()) {
        warnOnce('incomplete', 'event=history_unavailable history=incomplete', false);
        return { ...fresh(uptime() ?? 0), incomplete: true };
    }
    let lock = fs.open(folder + 'lock', 'w', 0600), mine = false;
    if (!lock) warnOnce('no-lock', 'event=lock_failed retry=pending', true);
    for (let i = 0; i < 20 && lock && !mine; i++) {
        mine = !!lock.lock('xn');
        if (!mine) sleep(50);
    }
    // Sample after the lock wait: the previous collector can have committed
    // events during that wait. A missing clock must not erase its history.
    let now = uptime();
    if (now == null) {
        warnOnce('no-time', 'event=uptime_unavailable retry=pending', true);
        mine = false;
    } else recovered('no-time', 'event=uptime_recovered');
    if (mine) {
        recovered('no-lock', 'event=lock_recovered');
        for (let name in [ 'history', 'taken', 'taken-next', 'overflow', 'new' ]) plain(folder + name);
    }
    // Alternate two batch names. The history rename publishes both the
    // sums and the name already counted. After a crash the other name alone
    // can contain new work, even if unlink of the published one never ran.
    let s = load(now);
    let done = s?.published == 'taken' ? 'taken' : s?.published == 'taken-next' ? 'taken-next' : null;
    let pending = done == 'taken' || (!done && fs.stat(folder + 'taken-next')) ? 'taken-next' : 'taken';
    if (mine && done && fs.stat(folder + done) && !fs.unlink(folder + done)) {
        warnOnce('no-cleanup', 'event=batch_cleanup_failed retry=pending', true);
        mine = false;
    }
    if (mine) {
        recovered('no-cleanup', 'event=batch_cleanup_recovered');
        if (!fs.stat(folder + pending)) rotate(pending, false);
    }
    let batch = {}, taken = tail(folder + pending, batch), overflow = tail(folder + 'overflow', batch), rest = tail(folder + 'new', batch);
    let news = lines(taken), later = lines(overflow == null ? rest : overflow + '\n' + (rest ?? ''));
    if (!s) {
        let first = news[0]?.t ?? later[0]?.t ?? now ?? 0;
        let from = min(first, now ?? first);
        s = fresh(fs.stat(folder + 'history') || from > 600 ? from : 0);
    }
    let truncated = batch.truncated && !s.truncated;
    if (truncated) s.truncated = true;
    for (let item in news) take(s, item.t, item.words);
    if (mine && (taken != null || !fs.stat(folder + 'history') || truncated)) {
        if (taken != null) s.published = pending;
        if (store(s)) {
            if (taken != null && !fs.unlink(folder + pending))
                warnOnce('no-cleanup', 'event=batch_cleanup_failed retry=pending', true);
            if (truncated) report('event=input_truncated history=incomplete retained_bytes=' + unread);
            recovered('deferred', 'event=store_recovered');
        } else {
            warnOnce('deferred', 'event=store_failed retry=pending', true);
        }
    }
    for (let item in later) take(s, item.t, item.words);
    // Keep the latest overflow while an unsaved batch blocks rotation.
    // Rename so a concurrent writer never appends to a discarded copy of "new".
    if (mine && (fs.stat(folder + 'new')?.size ?? 0) > unread && fs.stat(folder + pending))
        rotate('overflow', true);
    if (lock) lock.close();
    // A change of the address that takes long is an interruption already. The
    // file only learns of it at the end, see "found".
    if (s.renewing && now != null && !quickRenewal(s, now)) {
        s.renewing = false;
        s.drops++;
        add(s, s.since, 'down', [ 'renew' ]);
    }
    s.incomplete = now == null || !!s.truncated || !!unmarked.incomplete || !!fs.stat(folder + 'incomplete');
    return s;
}

// Count starts in the day and time inside it, including an ongoing outage.
function sums(s, now) {
    let start = ticks(now) - day * 100, drops = 0, offline = 0;
    let moreDrops = 0, moreTime = 0;
    for (let g in s.gaps) {
        let a = ticks(g[0]), b = ticks(g[1]);
        if (b <= start) continue;
        if (a >= start) {
            drops += g[3];
            offline += ticks(g[2]);
        } else if (g[3] == 1) {
            offline += b - start;
        } else if (length(g) == 4) {
            // A legacy or full history has only the block's bounds. The first
            // drop predates the cutoff. If the remaining interval exceeds all
            // its downtime, the last drop must have started after the cutoff.
            let total = ticks(g[2]), tail = b - start;
            if (total > b - a || total < 0 || g[3] < 2) return null;
            let least = max(0, total - (start - a)), known = total < tail ? 1 : 0;
            drops += known;
            offline += least;
            moreDrops += g[3] - 1 - known;
            moreTime += min(total, tail) - least;
        } else {
            let widths = split(g[4], ','), regular = length(widths) == 2;
            if (!regular && length(widths) != 2 * g[3] - 1) return null;
            for (let i = 0; i < g[3]; i++) {
                let j = regular ? 0 : 2 * i;
                if (i) a += +widths[regular ? 1 : j - 1];
                if (a >= start) drops++;
                let end = a + (+widths[j]);
                offline += max(0, end - max(a, start));
                a = end;
            }
            if (a != b) return null;
        }
    }
    if (!s.online && s.counted && !s.renewing) {
        let a = ticks(s.since);
        if (a >= start) drops++;
        offline += ticks(now) - max(start, a);
    }
    if (moreDrops || moreTime)
        return { minDrops: drops, maxDrops: drops + moreDrops,
            minSeconds: int(offline / 100), maxSeconds: int((offline + moreTime + 99) / 100) };
    return { drops, offline: offline / 100.0 };
}

function totals(s) {
    let now = uptime(), open = now != null && !s.online && s.counted && !s.renewing ? max(0, now - s.since) : 0;
    return {
        now, since: s.since, online: s.online, ever: s.ever, from: s.from, incomplete: now == null || !!s.incomplete,
        all: { drops: s.drops, offline: (ticks(s.offline) + ticks(open)) / 100.0 }, day: now == null ? null : sums(s, now)
    };
}

return { note, read, totals, uptime };
