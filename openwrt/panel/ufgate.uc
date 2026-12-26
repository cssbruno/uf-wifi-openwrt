// SPDX-License-Identifier: GPL-2.0-only
// Slow down whoever guesses the panel's password. dispatcher.uc asks before it
// looks at a password, see "gated" in panel.py, and so does the page that
// changes it. Every attempt counts as a wrong one until it proved right, so
// that many at once are no way around it.
//
// - An address has 5 attempts. Then it waits 5 seconds, and twice as long after
//   each further one, up to 15 minutes.
// - All of them together have 20, and then wait up to 30 seconds. Another
//   address is easy to take, and this counts then too.
// - A browser that signed in before has a count of its own. Nobody else can
//   make the owner wait there. It proves that with the cookie of a session,
//   even of one that ended.
//
// Nobody stays locked out. All of it is in RAM and ends with a restart, and an
// hour without a wrong password also clears a count.
const fs = require('fs');
const digest = require('digest');
const place = '/tmp/uf-luci/gate';
const own = { free: 5, most: 900 }, all = { free: 20, most: 30 };
const memory = 3600, browsers = 16;

const uptime = () => +match(fs.readfile('/proc/uptime') ?? '', /^[0-9.]+/)?.[0] || 0;
const mark = (sid) => match(sid ?? '', /^[0-9a-f]{32}$/) ? substr(digest.sha256(sid), 0, 32) : null;

function load() {
    let kept = null;
    try { kept = json(fs.readfile(place, 65536)); } catch (e) { }
    if (type(kept) != 'object') kept = {};
    for (let name in [ 'from', 'known', 'last' ])
        if (type(kept[name]) != 'object') kept[name] = {};
    kept.wrong = int(kept.wrong) || 0;
    return kept;
}

// One change at a time, and never half of one.
function change(work) {
    let lock = fs.open(place + '.lock', 'w', 0600);
    if (!lock?.lock('x')) return null;
    let kept = load(), answer = work(kept, uptime()), text = sprintf('%J', kept);
    let good = fs.writefile(place + '.new', text) === length(text) && fs.rename(place + '.new', place);
    lock.close();
    return good ? answer : null;
}

const fresh = (count, now) => count && now - count.at < memory ? count : { n: 0, at: now, until: 0 };

function charge(count, now, rule) {
    let over = ++count.n - rule.free;
    count.at = now;
    count.until = over < 0 ? 0 : now + (over > 8 ? rule.most : min(5 * (1 << over), rule.most));
    return count;
}

const refund = (count) => { if (count?.n) { count.n--; count.until = 0; } };

let left = 0, key = null;

// Whether this attempt may go on. If not, "left" says for how many seconds.
function enter(http) {
    let sid = mark(http.getcookie('sysauth_https')), from = http.getenv('REMOTE_ADDR') ?? '?';
    let wait = change((kept, now) => {
        let known = sid && kept.known[sid] != null;
        key = known ? sid : from;
        let mine = fresh(kept.from[key], now), others = fresh(kept.from.all, now);
        let until = max(mine.until, known ? 0 : others.until);
        if (until > now) return int(until - now) + 1;
        kept.from[key] = charge(mine, now, own);
        if (!known) kept.from.all = charge(others, now, all);
        kept.wrong++;
        kept.before = kept.last;
        kept.last = { at: now, from };
        for (let name, count in kept.from)
            if (now - count.at >= memory) delete kept.from[name];
        return 0;
    });
    // Without a place to count, every attempt takes a while instead.
    if (wait == null) sleep(3000);
    left = wait ?? 0;
    return !left;
}

// The password was right. A new session makes its browser a known one.
function passed(session) {
    change((kept, now) => {
        if (key == null) return;
        if (kept.known[key] == null) refund(kept.from.all);
        delete kept.from[key];
        kept.wrong = max(kept.wrong - 1, 0);
        kept.last = kept.before ?? {};
        let sid = mark(session);
        if (!sid) return;
        kept.known[sid] = now;
        while (length(kept.known) > browsers) {
            let oldest = null;
            for (let id, at in kept.known)
                if (oldest == null || at < kept.known[oldest]) oldest = id;
            delete kept.known[oldest];
        }
    });
    key = null;
}

function span(seconds) {
    return seconds < 100 ? sprintf(_('%d seconds'), seconds) : sprintf(_('%d minutes'), int((seconds + 59) / 60));
}

return {
    enter, passed,
    // What the owner reads instead of an answer, or null.
    refused: () => left ? sprintf(_('Too many wrong passwords. Try again in %s.'), span(left)) : null,
    // For the page of the password.
    wrong: function() {
        let kept = load();
        return kept.wrong ? { count: kept.wrong, from: kept.last.from ?? '?', ago: span(max(uptime() - (kept.last.at ?? 0), 0)) } : null;
    }
};
