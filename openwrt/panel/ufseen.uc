// SPDX-License-Identifier: GPL-2.0-only
// When each device was on the network, and which ones the owner knows. Only in
// RAM, so both start again at every power-on. rpcd looks every four minutes,
// before the bridge forgets a silent device, and so does the Devices page.
const fs = require('fs');
require('luci.ufwords');
const place = '/tmp/uf-devices', folder = place + '/';
const home = '/sys/class/net/br-lan/', guests = '/sys/class/net/br-guest/';
const most = 64;

const uptime = () => +match(fs.readfile('/proc/uptime') ?? '', /^[0-9.]+/)?.[0] || 0;
const plain = (mac) => replace(mac, /:/g, '');

function ready() {
    fs.mkdir(place, 0700);
    let own = fs.lstat(place);
    return own?.type == 'directory' && !own.uid;
}

function load(name) {
    let list = null;
    try { list = json(fs.readfile(folder + name, 65536)); } catch (e) { }
    return type(list) == 'object' ? list : {};
}

// Two writers at once cost one look at most, never a broken file.
function store(name, list) {
    let part = folder + name + '.' + (fs.readlink('/proc/self') ?? 'new'), text = sprintf('%J', list);
    if (ready() && fs.writefile(part, text) === length(text) && fs.stat(part)?.size === length(text) && fs.rename(part, folder + name)) return true;
    fs.unlink(part);
    system([ 'logger', '-t', 'uf-devices', 'event=write_failed file=' + name ]);
    return false;
}

// Who used a bridge in the last minutes, and through which port: 16 bytes
// each, with the port's number after the address, then a mark for its own and
// the hundredths of a second since then.
function present(bridge) {
    let ports = {}, found = {}, raw = fs.readfile(bridge + 'brforward') ?? '';
    for (let name in fs.lsdir(bridge + 'brif') ?? []) {
        let number = trim(fs.readfile(bridge + 'brif/' + name + '/port_no') ?? '');
        if (match(number, /^0x[0-9a-f]+$/)) ports[hex(number)] = match(name, /^phy/) ? 'Wi-Fi' : _('Cable');
    }
    for (let i = 0; i + 16 <= length(raw); i += 16)
        if (!ord(raw, i + 7)) found[hexenc(substr(raw, i, 6))] = { port: ports[ord(raw, i + 6)] ?? _('Local network'),
            ago: hex(hexenc(substr(raw, i + 8, 4))) / 100 };
    return found;
}

// Who changed from one network to the other is where it was heard last.
function everyone() {
    let found = present(home);
    for (let mac, entry in present(guests))
        if (!found[mac] || entry.ago < found[mac].ago) found[mac] = { ...entry, port: _('Guest Wi-Fi'), guest: true };
    return found;
}

// Addresses and names that the devices have now. Guests are here only while
// their network is on.
function leases() {
    let all = {};
    for (let line in split(fs.readfile('/proc/net/arp') ?? '', '\n')) {
        let x = match(line, /^192\.168\.58\.([0-9]+) .* 0x[0-9a-f]*[2367abef] +([0-9a-f:]{17}) .* br-lan$/);
        if (x) {
            (all[plain(x[2])] ??= {}).now = x[1];
            continue;
        }
        x = match(line, /^(192\.168\.59\.[0-9]+) .* 0x[0-9a-f]*[2367abef] +([0-9a-f:]{17}) .* br-guest$/);
        if (x) (all[plain(x[2])] ??= {}).guest = x[1];
    }
    for (let line in split(fs.readfile('/tmp/dhcp.leases') ?? '', '\n')) {
        let x = match(line, /^[0-9]+ ([0-9a-f:]{17}) 192\.168\.58\.([0-9]+) ([^ ]+) /);
        if (!x) continue;
        let d = all[plain(x[1])] ??= {};
        d.now ??= x[2];
        d.says = x[3] === '*' ? '' : x[3];
    }
    for (let line in split(fs.stat(guests) ? fs.readfile('/tmp/dhcp.guests') ?? '' : '', '\n')) {
        let x = match(line, /^[0-9]+ ([0-9a-f:]{17}) (192\.168\.59\.[0-9]+) ([^ ]+) /);
        if (!x) continue;
        let d = all[plain(x[1])] ??= {};
        d.guest ??= x[2];
        d.says ??= x[3] === '*' ? '' : x[3];
    }
    return all;
}

// One look. "own" has the devices with a name, which count without an address.
function look(own) {
    let here = everyone(), all = leases(), seen = load('seen'), now = uptime(), changed = false;
    for (let mac, entry in here) {
        if (!all[mac] && !own?.[mac] && !seen[mac]) continue;
        let old = seen[mac], last = max(now - entry.ago, old?.last ?? 0);
        // The time of day needs no more than this, and the file stays as it is.
        if (old && last - old.last < 30 && old.says === (all[mac]?.says ?? old.says)) continue;
        seen[mac] = { first: old?.first ?? last, last, says: all[mac]?.says ?? old?.says ?? '' };
        changed = true;
    }
    if (length(seen) > most) {
        for (let mac in slice(sort(keys(seen), (a, b) => seen[b].last - seen[a].last), most)) delete seen[mac];
        changed = true;
    }
    if (changed) store('seen', seen);
    return { here, all, seen, now, known: load('known') };
}

// The owner opened these.
function know(...macs) {
    let known = load('known'), changed = length(known) > 4 * most;
    if (changed) known = {};
    for (let mac in macs) if (!known[mac]) {
        known[mac] = 1;
        changed = true;
    }
    return !changed || store('known', known);
}

// What a device is, from the name that it or its owner uses. The first match counts.
const kinds = [
    [ 't', /tv([^a-z]|$)|[^a-z]tv[0-9]|roku|chromecast|bravia|webos|tizen|firestick|^aft[a-z]/i ],
    [ 'r', /printer|epson|brother|canon|laserjet|officejet|deskjet|lexmark|kyocera|xerox|^npi[0-9a-f]{6}|^hp[0-9a-f]{6}|^br[nw][0-9a-f]{12}/i ],
    [ 'g', /playstation|(^|[^a-z])ps[345]([^a-z0-9]|$)|xbox|nintendo|steamdeck/i ],
    [ 'a', /camera|webcam|(^|[^a-z])(ip)?cam([^a-z]|$)|hikvision|dahua|reolink|ezviz|(^|[^a-z])[nd]vr([^a-z]|$)/i ],
    [ 'p', /phone|ipad|android|galaxy|pixel|redmi|xiaomi|(^|[^a-z])poco|oneplus|moto(rola|[ _-])|tablet/i ],
    [ 'c', /desktop|laptop|notebook|macbook|imac|mac-?mini|thinkpad|computer|workstation|ubuntu|fedora|debian|windows|(^|[^a-z])pc([^a-z]|$)/i ]
];
// The pages translate these names, see "type_of" in uflan.uc.
const types = {
    p: [ 'Phone or tablet', 'phone' ], c: [ 'Computer', 'computer' ], t: [ 'TV', 'tv' ], r: [ 'Printer', 'printer' ],
    a: [ 'Camera', 'camera' ], g: [ 'Game console', 'console' ], o: [ 'Other', 'devices' ]
};

function guess(...names) {
    for (let name in names)
        for (let kind in kinds)
            if (match(name ?? '', kind[1])) return kind[0];
    return '';
}

return { look, know, guess, types };
