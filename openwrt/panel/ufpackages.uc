// SPDX-License-Identifier: GPL-2.0-only
// The Software page: programs from the OpenWrt servers. uf-packages does the
// work in the background and writes down how it went.
const fs = require('fs');
const work = '/tmp/uf-packages/', home = '/etc/uf-packages/', worker = '/usr/libexec/uf-packages';
const restart = require('luci.controller.ufrestart');
const shown = 40;

function parsed(text) {
    try { return json(text); } catch (e) { return null; }
}

function query(...words) {
    let from = fs.popen('apk query --format json --fields ' + join(' ', words) + ' 2>/dev/null </dev/null 9>&-', 'r');
    let found = parsed(from?.read('all') ?? '');
    from?.close();
    return type(found) == 'array' ? found : [];
}

const wanted = () => filter(split(trim(fs.readfile(home + 'wanted') ?? ''), '\n'), line => length(line));

// Without the file system in flash nothing is installed, see uf-root.
const ready = () => trim(fs.readfile('/etc/uf-files') ?? '') === 'flash';

function size(bytes) {
    return bytes < 1048576 ? sprintf(_('%d kB'), max(1, bytes / 1024)) : sprintf(_('%.1f MB'), bytes / 1048576.0);
}

function reason(why) {
    switch (why?.[0]) {
    case 'kernel': return _('It needs a kernel module, and the kernel of this router cannot load any.');
    case 'part': return _('It is already a part of the router.');
    case 'file': return sprintf(_('It would replace a file of the router: %s.'), why[1]);
    case 'unknown': return _('The OpenWrt servers do not have it. Look for it again.');
    case 'signature': return _('The signature of OpenWrt on it does not match.');
    case 'version': return _('It needs other versions of programs that are part of the router.');
    case 'network': return _('The OpenWrt servers did not answer. Check the internet and try again.');
    case 'space': return +why[1] ? sprintf(_('It needs about %s of flash, and only %s is free.'), size(+why[1]), size(+why[2])) : _('It did not fit in the flash. Remove another program first.');
    case 'restart': return _('The router first needs a restart, because you brought back or erased settings.');
    }
    return why?.[1] ?? '';
}

// The programs are in flash. This is about the store that a copy is made from.
const names_only = () => _('The settings of your programs are too long for a copy of the settings. A copy only has the names of the programs.');

function state() {
    let now = parsed(fs.readfile(work + 'state'));
    if (!now) return { busy: false, text: null };
    let good = now.result === 'done', busy = now.result === 'busy', bad = type(now.result) == 'array', name = now.name, text;
    switch (now.order) {
    case 'update': text = busy ? _('Getting the list of programs…') : good ? _('The list of programs is here. Now look for one.') : _('Could not get the list of programs.'); break;
    case 'install': text = sprintf(busy ? _('Installing %s…') : good ? _('%s is installed. If it has a page of its own, sign out and in again to see it in the menu.') : _('%s was not installed.'), name); break;
    case 'remove': text = sprintf(busy ? _('Removing %s…') : good ? _('%s is no longer on the router.') : _('%s was not removed.'), name); break;
    case 'restore': text = busy ? _('Getting your programs again…') : good ? null : _('Your programs come back when the OpenWrt servers answer.'); break;
    }
    if (bad) text += ' ' + reason(now.result);
    if (!busy && parsed(fs.readfile(home + 'field'))?.saved === 'names') text = (text ? text + ' ' : '') + names_only();
    return { busy, bad, text, failed: now.failed ?? {} };
}

function own(now) {
    let names = wanted(), here = {};
    now ??= state();
    if (length(names)) for (let item in query('name,version,description,installed-size --from installed', ...names)) here[item.name] = item;
    return map(names, name => ({ name, version: here[name]?.version, says: here[name]?.description ?? '',
        size: here[name] ? size(here[name]['installed-size'] ?? 0) : '',
        state: here[name] ? '' : now.failed?.[name] ? reason(now.failed[name]) : _('Comes back once the internet works.') }));
}

function space() {
    let from = fs.popen('df -k /overlay 2>/dev/null 9>&-', 'r'), x = match(from?.read('all') ?? '', / ([0-9]+) +[0-9]+% /);
    from?.close();
    return x ? size(x[1] * 1024) : null;
}

const known = () => !!fs.stat(work + 'lists');

// Names first, then what the descriptions say. Without the ones that cannot
// work here and the ones that only builders need.
function search(term) {
    let seen = {}, list = [], count = 0;
    for (let item in query("name --from installed '*'")) seen[item.name] = true;
    for (let field in [ 'name', 'description' ])
        for (let item in query(`name,version,description,installed-size,depends --from repositories --match ${field} '*${term}*'`)) {
            let name = item.name;
            if (seen[name] || match(name, /^kmod-|^kernel$|-dev$|-src$/) ||
                (match(name, /^luci-i18n-/) && !match(name, /-pt-br$/))) continue;
            seen[name] = true;
            count++;
            // Count every distinct match, but keep details only for the first page.
            let first = field === 'name' ? (name === term ? 0 : 1) : 2;
            let lo = 0, hi = length(list);
            if (hi === shown && (first > list[-1].first || (first === list[-1].first && name > list[-1].name))) continue;
            while (lo < hi) {
                let mid = (lo + hi) >> 1, other = list[mid];
                if (first < other.first || (first === other.first && name < other.name)) hi = mid;
                else lo = mid + 1;
            }
            splice(list, lo, 0, { name, first, version: item.version, says: item.description ?? '', size: size(item['installed-size'] ?? 0),
                module: length(filter(item.depends ?? [], need => match(need, /^(kmod-|kernel)/))) > 0 });
            if (length(list) > shown) pop(list);
        }
    return { term, count, list };
}

function begin(...order) {
    // Without the lock of this request, and in a session of its own.
    let words = join(' ', order);
    if (state().busy) return [false, _('The router is still working on another program. Wait until it is done.')];
    if (order[0] === 'install' && length(wanted()) >= 24) return [false, _('The router keeps up to 24 programs. Remove one first.')];
    let mark = sprintf('%J', { order: order[0], name: order[1], result: 'busy' });
    // The worker may also fail before taking the lock and publishing its own state.
    if (fs.writefile(work + 'state', mark) !== length(mark) ||
        system(`command -v setsid >/dev/null && test -x ${worker} || exit 1; (setsid ${worker} ${words} || rm -f ${work}state) </dev/null >/dev/null 2>&1 9>&- &`) !== 0) {
        fs.unlink(work + 'state');
        return [false, _('The operation did not start. Try again.')];
    }
    return null;
}

function update() {
    let action = http.formvalue('action'), name = trim(http.formvalue('name') ?? '');
    if (action === 'erase') {
        if (ready() || http.formvalue('sure') !== 'yes') return { feedback: [false, _('Invalid option.')] };
        if (system(['/usr/libexec/uf-root', 'erase'])) return { feedback: [false, _('The flash did not answer. Restart the router and try again.')] };
        return { feedback: [true, restart.later(_('Your programs and files are erased with the next restart.'))] };
    }
    if (!ready()) return { feedback: [false, _('Without your space in flash no program can be installed.')] };
    if (action === 'update') return { feedback: begin('update') };
    if (action === 'search') {
        let term = lc(trim(http.formvalue('term') ?? ''));
        if (!match(term, /^[a-z0-9][a-z0-9+._-]*$/) || length(term) < 2 || length(term) > 40)
            return { term, feedback: [false, _('Type one word with 2 to 40 letters or digits, without accents.')] };
        if (!known()) return { term, feedback: [false, _('Get the list of programs first.')] };
        return { term, found: search(term) };
    }
    if (action !== 'install' && action !== 'remove') return { feedback: [false, _('Invalid option.')] };
    if (!match(name, /^[A-Za-z0-9][A-Za-z0-9+._-]*$/) || length(name) > 64) return { feedback: [false, _('Invalid option.')] };
    if (action === 'remove' && index(wanted(), name) < 0) return { feedback: [false, _('This program is not one of yours.')] };
    return { feedback: begin(action, name) };
}

return {
    state, own, known, space, ready,
    apply: function() { include('packages', update()); }
};
