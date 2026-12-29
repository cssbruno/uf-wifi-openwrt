// Fiber image only. Two orders reach the driver, both through its own file.
const fs = require('fs');
const node = '/sys/kernel/debug/uf_fiber';

// A fresh read of the shared Ethernet rings. Older drivers only give the
// result. Never include an address or an unknown field in a download.
function gmac() {
    let paths = fs.glob('/sys/class/net/*/uf_gmac_rings');
    if (length(paths) != 1) return null;
    let line = trim(fs.readfile(paths[0], 4096) ?? '');
    if (match(line, /^gmac=v1 shared=(matched|waiting_rx|down|layout|unavailable|mismatch( field=(rx_base|tx_base))?)$/)) return line;
    return match(line, /^gmac=v1 shared=mismatch field=(io_cmd1?|cmd|cputagcr|rx_size|rx_num) seen=[0-9a-f]{8} expected=[0-9a-f]{8}$/) ? line : null;
}

// "last" is what stopped the line last. A driver without it is fine.
function status() {
    let m = match(fs.readfile(node) ?? '', /^fiber=v1 state=([a-z]+) error=(-?[0-9]{1,4}) ended=(-?[0-9]{1,4}) restarts=([0-9]{1,10}) releases=([0-9]{1,10}) registration=([0-7])( last=([a-z0-9_]+))?\n$/);
    if (!m) return null;
    let text = {
        off: 'Off',
        waiting: 'Waiting for the next attempt',
        receiving: 'Receiving. Checking the fiber signal',
        running: +m[6] == 5 ? 'Registered with the OLT' : +m[6] == 6 ? 'Recovering the GPON connection' :
            +m[6] == 7 ? 'Blocked by the provider' : 'Receiving. Registration in progress',
        ended: 'Attempts ended. Laser blocked',
        stuck: 'Stop not confirmed. Laser blocked. Turn it off again or reboot the ONU'
    }[m[1]];
    return text ? { on: m[1] != 'off', state: m[1], text, error: +m[2], ended: +m[3], restarts: +m[4], releases: +m[5], phase: +m[6], cause: m[8] || null } : null;
}

// The provider writes the password as text or as the ten bytes in hexadecimal.
function password(text) {
    if (match(text, /^[0-9A-Fa-f]{20}$/)) return lc(text);
    if (!match(text, /^[!-~]{1,10}$/)) return null;
    let out = '';
    for (let i = 0; i < 10; i++) out += sprintf('%02x', i < length(text) ? ord(text, i) : 0);
    return out;
}

function order(action, vid, secret, ready, priority) {
    let line = 'laser-off\n';
    if (action === 'laser-on') {
        if (ready !== 'yes') return [false, 'Confirm that the provider fiber is connected.'];
        vid ??= '';
        if (type(vid) != 'string' || (vid !== '' && (!match(vid, /^[1-9][0-9]{0,3}$/) || +vid > 4083)))
            return [false, 'Enter a VLAN from 1 to 4083, or leave the field empty.'];
        let key = '';
        if (type(secret) == 'string' && secret !== '') {
            key = password(secret);
            if (!key) return [false, 'The GPON password has up to 10 characters or 20 hex digits.'];
            key = ' password=' + key;
        }
        if (priority && !match(priority, /^[1-7]$/)) return [false, 'The priority is a number from 0 to 7.'];
        line = 'laser-on vlan=' + (vid === '' ? '0' : vid) + (priority ? ' priority=' + priority : '') + key + '\n';
    } else if (action !== 'laser-off') {
        return [false, 'Invalid order.'];
    }
    let sent = fs.writefile(node, line);
    // The driver takes the order at once, and then does not answer for a
    // moment while it raises or lowers the supply.
    let now = status();
    for (let i = 0; sent && !now && i < 30; i++) {
        sleep(100);
        now = status();
    }
    if (!now) return [false, 'Fiber driver busy or unavailable. Refresh the page.'];
    // Another order came first. The laser is on, as asked.
    if (action === 'laser-on' && now.error == -16) {
        if (now.state == 'off') return [false, 'A resource is busy (error 16). GPON has not started. The router will retry automatically.'];
        if (now.state != 'ended' && now.state != 'stuck') return [true, 'The laser is already on.'];
    }
    if (action === 'laser-on' && now.state == 'off' && now.error == -11 && gmac() == 'gmac=v1 shared=waiting_rx')
        return [false, 'Waiting for the first Ethernet frame. Connect a device to a LAN port. The router will retry automatically.'];
    // ESTALE on MIPS can have other causes. Require a matching GMAC reading.
    if (action === 'laser-on' && now.state == 'off' && now.error == -151 && match(gmac() ?? '', / shared=mismatch( |$)/))
        return [false, 'Ethernet controller settings do not match the driver (error 151). Laser blocked before GPON registration.'];
    if (now.error) return [false, 'The driver refused the order (error ' + -now.error + '). Laser blocked.'];
    if (action === 'laser-off')
        return now.on ? [false, 'Stop not confirmed.'] : [true, 'Laser off, checked on the chip.'];
    return now.on ? [true, 'Order accepted. Registration with the OLT can take a few seconds.'] : [false, 'The laser is still off.'];
}

return { status, order, gmac };
