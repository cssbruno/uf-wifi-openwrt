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
// The second step is a code from an app on the owner's phone (TOTP, RFC 6238),
// if the owner wants one. It needs the right time, so until a time server has
// set the clock the password is enough. Each code works once.
//
// Nobody stays locked out. All of it is in RAM and ends with a restart, and an
// hour without a wrong password also clears a count.
const fs = require('fs');
const digest = require('digest');
const extra = require('luci.ufextra');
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
    let good = fs.writefile(place + '.new', text) === length(text) && fs.stat(place + '.new')?.size === length(text) && fs.rename(place + '.new', place);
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

const alphabet = 'ABCDEFGHIJKLMNOPQRSTUVWXYZ234567';

function unpack(secret) {
    let out = '', bits = 0, n = 0;
    for (let i = 0; i < length(secret); i++) {
        n = (n << 5 | index(alphabet, substr(secret, i, 1))) & 0xfff;
        if ((bits += 5) < 8) continue;
        bits -= 8;
        out += chr(n >> bits & 255);
    }
    return out;
}

// The secret for a new phone: 32 letters for 20 random bytes.
function new_secret() {
    let raw = fs.open('/dev/urandom', 'r')?.read(32), out = '';
    if (length(raw) != 32) return null;
    for (let i = 0; i < 32; i++) out += substr(alphabet, ord(raw, i) & 31, 1);
    return out;
}

function code_at(secret, step) {
    let key = unpack(secret), inner = '', outer = '', text = '';
    for (let i = 0; i < 64; i++) {
        let byte = i < length(key) ? ord(key, i) : 0;
        inner += chr(byte ^ 0x36);
        outer += chr(byte ^ 0x5c);
    }
    for (let i = 56; i >= 0; i -= 8) text += chr(step >> i & 255);
    let hash = hexdec(digest.sha1(outer + hexdec(digest.sha1(inner + text)))), at = ord(hash, 19) & 15, n = 0;
    for (let i = 0; i < 4; i++) n = n << 8 | ord(hash, at + i);
    return sprintf('%06d', (n & 0x7fffffff) % 1000000);
}

// Whether the code belongs to this secret now, or half a minute before or after.
function fits(secret, code) {
    code = replace(type(code) == 'string' ? code : '', / /g, '');
    if (!match(code, /^[0-9]{6}$/)) return false;
    let now = int(time() / 30), step = null;
    for (let i = -1; i <= 1; i++) if (code_at(secret, now + i) === code) step = now + i;
    if (step == null) return false;
    return change(kept => {
        if ((kept.step ?? 0) >= step) return false;
        kept.step = step;
        return true;
    }) === true;
}

// The secret, if this router asks for a code now.
function asks() {
    let o = extra.load();
    return o?.totp && fs.stat('/tmp/uf-clock') ? extra.keys()?.totp : null;
}

// The password was right. Without the code there is no session.
function second(http, session) {
    let secret = asks();
    if (!secret || fits(secret, http.formvalue('luci_code'))) return true;
    ubus.call('session', 'destroy', { ubus_rpc_session: session });
    return false;
}

function span(seconds) {
    return seconds < 100 ? sprintf(_('%d seconds'), seconds) : sprintf(_('%d minutes'), int((seconds + 59) / 60));
}

return {
    enter, passed, second, asks, fits, new_secret, code_at,
    // What the owner reads instead of an answer, or null.
    refused: () => left ? sprintf(_('Too many wrong passwords. Try again in %s.'), span(left)) : null,
    // For the page of the password.
    wrong: function() {
        let kept = load();
        return kept.wrong ? { count: kept.wrong, from: kept.last.from ?? '?', ago: span(max(uptime() - (kept.last.at ?? 0), 0)) } : null;
    }
};
