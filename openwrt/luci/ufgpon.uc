// LuCI controller. No shell, user-selected path, arbitrary UCI or remote ubus.
const fs = require('fs');
const pon = '/sys/class/net/pon0/';
const secret = '/tmp/uf-luci/slid';
const settings = '/tmp/uf-luci/vlans';
const busy = 'The GPON lane is not available for editing. Check the driver state.';
function read(name) {
    return trim(fs.readfile(pon + name) ?? '');
}
// These counters stop at U32_MAX. Keep raw samples for the driver reports.
function count_text(value) {
    return value === '4294967295' ? '>=' + value : value;
}
function count_labels(sample) {
    return sample ? map(sample, count_text) : null;
}
function write(name, value) {
    return fs.writefile(pon + name, value) == length(value);
}
function optical_profile() {
    let sample = match(read('onu_optics'), /^europa_v1 state=([a-z]+) calibration=unverified$/);
    switch (sample ? sample[1] : '') {
    case 'matched': return 'Two copies verified in RAM';
    case 'missing': return 'Copy missing';
    case 'invalid': return 'Integrity failure';
    case 'mismatch': return 'Copies differ';
    case 'unsupported': return 'Unsupported format';
    default: return 'Reading unavailable';
    }
}
// A recorded trip can belong to an earlier attempt in the same boot.
// Display only the driver's closed set of codes, never the raw line.
function guard() {
    let unknown = { state: 'No reading', last: 'No reading' };
    let x = match(read('onu_guard'), /^guard=(idle|prepared|running|blocked) last=([a-z]+) phase=([0-7]) trips=(0|[1-9][0-9]{0,9})$/);
    if (!x || +x[4] > 4294967295 || (x[2] == 'none') != (x[4] == '0') ||
        (x[2] == 'none' && (x[3] != '0' || x[1] == 'blocked')))
        return unknown;
    let states = {
        idle: 'No active supervision', prepared: 'Waiting to start',
        running: 'Supervision active', blocked: 'Restart blocked · Shutdown not confirmed'
    };
    let reasons = {
        timeout: 'Start time limit reached', supply: 'Transceiver power',
        activation: 'TO1 activation time limit reached', irq: 'GPON interrupt',
        watchdog: 'Supervision time limit reached',
        inhibit: 'TX block', profile: 'Optical profile transfer',
        lane: 'Lane preparation', qualify: 'Lane conditions',
        signal: x[3] == '0' || x[3] == '6' ? 'GPON synchronization failed' : 'Optical alarm',
        frame: 'Frame counter', isolation: 'Switch isolation',
        dma: 'GPON DMA check failed', omcc: 'OMCC channel', data: 'Data service',
        shutdown: 'Transceiver shutdown not confirmed'
    };
    if (x[2] == 'none')
        return { state: states[x[1]], last: 'None recorded' };
    if (index(keys(reasons), x[2]) < 0)
        return unknown;
    let phase = x[3] == '0' ? 'outside a session' : 'O' + x[3];
    x[4] = count_text(x[4]);
    return { state: states[x[1]], last: reasons[x[2]] + ' · ' + phase + ' · Total ' + x[4] };
}
// Show a coherent digital snapshot only. Never infer optical power or
// registration from the MAC state, overrides or the software TX flag.
function preflight(s) {
    let unknown = { lane: 'No reading', reset: 'No reading', controls: 'No reading' };
    if (!s)
        return unknown;
    let rows = split(read('onu_preflight'), '\n');
    let lane = s[3] == '0x1f' ? 'off' : s[3] == '0x08' ? 'gpon' : 'other';
    let reset = s[5] == '1' ? 'asserted' : s[4] == '1' ? 'complete' : 'unconfirmed';
    if (length(rows) != 4 ||
        rows[0] != sprintf('serial=%s mac=%s lane=%s mode=%s reset=%s', s[1], s[2], lane, s[3], reset) ||
        rows[3] != sprintf('clock_lock=unverified physical_tx=unknown driver_tx=%s registration=%s', s[6], s[7]))
        return unknown;
    let digi = match(rows[1], /^clock_stop=([01]) override125=([01]) burst_override=([01])$/);
    let expected = lane != 'other' && reset != 'asserted';
    if ((expected && !digi) || (!expected && rows[1] != 'digital_controls=unavailable'))
        return unknown;
    let sampled = expected && lane == 'gpon' && reset == 'complete' && digi[1] == '0';
    if (sampled ? !match(rows[2], /^controller_state_code=([0-9]|1[0-5])$/) :
        rows[2] != 'controller_state_code=unavailable')
        return unknown;
    let overrides = [];
    if (digi) {
        if (digi[1] == '1') push(overrides, 'clock stop selected');
        if (digi[2] == '1') push(overrides, '125 MHz override');
        if (digi[3] == '1') push(overrides, 'burst override');
    }
    return {
        lane: lane == 'off' ? 'Off' : lane == 'gpon' ? 'GPON mode selected' : 'Other mode',
        reset: reset == 'asserted' ? 'In reset' : reset == 'complete' ? 'Complete' : 'Not confirmed',
        controls: !digi ? 'Unavailable' : length(overrides) ? join(', ', overrides) : 'No stop or override selected'
    };
}
function customer_vid(id) {
    return match(id, /^[1-9][0-9]{0,3}$/) && +id <= 4083;
}
function vlan_list(ids, limit) {
    let seen = [];
    if (length(ids) > limit) return false;
    for (let id in ids) {
        if (!customer_vid(id) || index(seen, id) >= 0) return false;
        push(seen, id);
    }
    return true;
}
// onu_offers walks the whole VID bitmap in ascending order, including
// numbers reserved by the switch. This is a report, never a grant.
function offered_vlans(text) {
    if (text === '-') return [];
    let ids = split(text, ','), last = 0;
    for (let id in ids) {
        if (!match(id, /^[1-9][0-9]{0,3}$/) || +id <= last || +id > 4094) return null;
        last = +id;
    }
    return ids;
}
// Only a complete inventory can distinguish zero lost ports from a failed
// read. The driver lists distinct GEM ports, in no particular order.
function offers() {
    let x = match(fs.readfile(pon + 'onu_offers', 4096) ?? '',
        /^offers=v1 connections=(0|[1-9][0-9]?) open=(0|[1-9][0-9]?) vlans=([-0-9,]+) lost=([-0-9,]+)\n$/);
    if (!x || +x[1] > 12 || +x[2] > 48) return null;
    let vlans = offered_vlans(x[3]), ports = [];
    if (vlans == null || (!+x[1] && (+x[2] || length(vlans)))) return null;
    if (x[4] != '-') for (let id in split(x[4], ',')) {
        if (!match(id, /^(0|[1-9][0-9]{0,3})$/) || +id > 4095 || index(ports, id) >= 0 ||
            length(ports) >= 8 || length(ports) + 1 >= +x[1]) return null;
        push(ports, id);
    }
    return { connections: +x[1], open: +x[2], vlans, lost: length(ports) };
}
function observed_vlans(sample) {
    if (sample == 'live=0 untagged=0 other=0')
        return 'Waiting for GPON service';
    let x = match(sample, /^live=1 untagged=(0|[1-9][0-9]{0,9}) other=(0|[1-9][0-9]{0,9})(( [1-9][0-9]{0,3}=[1-9][0-9]{0,9}){0,17})$/);
    if (!x || +x[1] > 4294967295 || +x[2] > 4294967295)
        return 'No reading';
    if (!x[3] && !+x[2]) return 'No VLAN identified';
    let ids = [], tags = [];
    for (let item in x[3] ? split(trim(x[3]), ' ') : []) {
        let pair = split(item, '=');
        if (+pair[1] > 4294967295) return 'No reading';
        push(ids, pair[0]);
        push(tags, pair[0] + ' (' + count_text(pair[1]) + ')');
    }
    if (+x[2]) push(tags, 'Frames on other VLANs' + ' (' + count_text(x[2]) + ')');
    return vlan_list(ids, 17) ? join(', ', tags) : 'No reading';
}
// Only display a stable, complete grant from the same active generation.
function binding(line, extended) {
    let config = match(line, / olt_config=([01])$/);
    if (config) line = substr(line, 0, length(line) - length(config[0]));
    let x = match(line, /^binding=v1 epoch=([1-9][0-9]{0,19}) revision=([1-9][0-9]{0,9}) generation=([1-9][0-9]{0,9}) state=5 onu_id=([0-9]{1,3}) omcc_gem=([0-9]{1,4}) alloc_id=([0-9]{1,4}) tcont=([0-9]{1,5}) gem=([0-9]{1,4}) queue_us=([0-9]{1,5}) queue_ds=([0-9]{1,5}) omci=(basic|extended) encrypted=([01?]) untagged=([01]) vlans=([-0-9,]{1,84})$/);
    if (!x || (length(x[1]) == 20 && x[1] > '18446744073709551615') ||
        +x[2] > 4294967295 || +x[3] > 4294967295 || +x[4] > 253 ||
        +x[5] > 4095 || +x[6] > 4095 || +x[7] > 65535 || +x[8] > 4095 ||
        +x[9] > 65535 || +x[10] > 65535 || +x[5] == +x[8] ||
        (+x[6] < 256 && +x[6] != +x[4]) || (!extended && x[11] == 'extended'))
        return null;
    if (config && x[12] != '?') return null;
    for (let i = 4; i <= 10; i++)
        if (match(x[i], /^0[0-9]/)) return null;
    let vids = x[14] == '-' ? [] : split(x[14], ',');
    if (length(vids) > 17 || (!length(vids) && !+x[13])) return null;
    let last = 0;
    for (let v in vids) {
        if (!customer_vid(v) || +v <= last) return null;
        last = +v;
    }
    if (+x[13]) push(vids, 'untagged');
    return {
        gem: +x[8],
        ids: 'ONU-ID ' + x[4] + ' · Management GEM ' + x[5] + ' · Data GEM ' + x[8],
        path: 'T-CONT ' + x[7] + ' · Alloc-ID ' + x[6],
        queues: 'Send ' + x[9] + ' · Receive ' + x[10],
        format: x[11] == 'extended' ? 'Extended OMCI' : 'Basic OMCI',
        generation: +x[3], wan600: index(vids, '600') >= 0,
        olt_config: config ? +config[1] : null,
        encryption_pending: x[12] == '?' && !config,
        encryption: config ? (+config[1] ? 'Enabled by the OLT, checked on the chip' : 'Disabled by the OLT, checked on the chip') :
            x[12] == '?' ? 'Not confirmed' : +x[12] ? 'Active' : 'Inactive',
        vlans: join(', ', vids)
    };
}
// The controller reports its own service state, never optical power or
// registration at the far end. Reject torn snapshots and unknown text.
function service(raw) {
    let unknown = { omcc: 'No reading', queues: 'No reading', data: 'No reading' };
    let before = match(raw, / driver_tx=enabled /) ? read('onu_binding') : null;
    let line = read('onu_service');
    if (line == 'service=detached' && match(raw, / driver_tx=disabled registration=unsupported$/))
        return { omcc: 'No controller attached', queues: 'Inactive', data: 'No service', live: false };
    let x = match(line, /^service=(configured|waiting|fault) phase=([0-7]) omcc=([01]) ext=([01]) sync=(0|[1-9][0-9]{0,2}) rx=([0-8]) tx=([0-8]) tcont=([01]) gem=([01]) iw=([01]) lock=([01]) live=([01])$/);
    if (!x || +x[5] > 255 || !match(raw, / driver_tx=(enabled|disabled) registration=managed$/))
        return unknown;
    let ready = x[1] == 'configured', live = x[12] == '1';
    if (ready != (x[3] == '1') || (ready && x[2] != '5') ||
        (!ready && (+x[4] || +x[5] || +x[8] || +x[9] || +x[10] || +x[11])) ||
        (live != !!match(raw, / driver_tx=enabled /)) || (+x[10] && !+x[9]) ||
        (live && (!ready || !+x[8] || !+x[9] || +x[11])))
        return unknown;
    let stage = x[1] == 'fault' ? 'Session failure' :
        x[2] == '0' ? 'Waiting for activation' : 'O' + x[2] + ' · ' +
        (x[2] == '5' ? 'Waiting for OMCC' : x[2] == '6' ? 'Recovering the GPON connection' :
         x[2] == '7' ? 'Blocked by the provider' : 'Registration in progress');
    if (ready)
        stage = 'O5 · ' + (x[4] == '1' ? 'Basic and extended OMCI' : 'Basic OMCI') + ' · MIB ' + x[5];
    // A selected GEM can outlive its allocation or precede the T-CONT Set.
    let unassigned = ready && !+x[11] && !+x[8];
    let no_path = unassigned && x[9] == '0', waiting_tcont = unassigned && x[9] == '1';
    let data = !ready ? 'No service' : +x[11] ? 'Administrative lock' :
        no_path ? 'No data path selected' : waiting_tcont ? 'Waiting for T-CONT assignment' :
        !+x[9] ? 'Waiting for GEM' :
        live ? 'Data interface active' : 'GEM configured, interface inactive';
    let grant = live && before == read('onu_binding') ? binding(before, +x[4]) : null;
    return { omcc: stage, queues: 'RX ' + x[6] + '/8 · TX ' + x[7] + '/8', phase: +x[2], data, live, grant,
        mib: ready ? +x[5] : null, fault: x[1] == 'fault',
        no_path, waiting_tcont };
}
function counters(x) {
    if (!x)
        return null;
    for (let n in slice(x, 1))
        if (!match(n, /^(0|[1-9][0-9]{0,9})$/) || +n > 4294967295)
            return null;
    return x;
}
// One complete, validated sample for GPON, Connection and both downloads.
function channel_sample() {
    let raw = read('onu_channel');
    if (raw == 'channel=unavailable') return [raw];
    // The channel snapshot carries a 4-bit controller code (not the
    // registration stage), a 30-bit superframe and single-bit flags.
    let x = match(raw, /^channel=sampled state=([0-9]|1[0-5]) superframe=(0|[1-9][0-9]{0,9}) los=([01]) lof=([01]) lom=([01]) fec=([01]) rx_crc=([01]) tx_checks=[01] us_fec=[01] normal_empty=[01] urgent_empty=[01] suppression=[01]$/);
    return x && +x[2] <= 0x3fffffff ? x : null;
}
function gtc_counts() {
    return counters(match(read('onu_gtc'), /^gtc=v1 o5=([0-9]+) to1=([0-9]+) polled=([0-9]+) irq_faults=([0-9]+)$/));
}
function gtc() {
    let x = count_labels(gtc_counts());
    if (!x) return { phases: 'No reading', events: 'No reading' };
    return {
        phases: 'Entries into O5 ' + x[1] + ' · TO1 timeouts ' + x[2],
        events: 'GTC polling cycles ' + x[3] + ' · Interrupt faults ' + x[4]
    };
}
function dma_counts() {
    return counters(match(read('onu_dma'), /^dma=v1 rx=([0-9]+) tx=([0-9]+) stalled=([0-9]+) stale=([0-9]+) recovered=([0-9]+) expired=([0-9]+)$/));
}
function dma() {
    let x = count_labels(dma_counts());
    if (!x) return { totals: 'No reading', events: 'No reading' };
    return {
        totals: 'RX accepted ' + x[1] + ' · OMCI replies transmitted ' + x[2],
        events: 'Queue full ' + x[3] + ' · Stale frames dropped ' + x[4] +
                ' · Resumed ' + x[5] + ' · Expired ' + x[6]
    };
}
function data_counts() {
    let x = counters(match(read('onu_data'), /^data=v1 posted=([0-9]+) completed=([0-9]+) discarded=([0-9]+) pending=([0-9]+) busy=([0-9]+) faults=([0-9]+)$/));
    // The ring has at most 2048 slots and must always leave one free.
    if (!x || +x[4] >= 2048 || min(4294967295, +x[2] + +x[3] + +x[4]) != +x[1])
        return null;
    return x;
}
function data_tx() {
    let x = count_labels(data_counts());
    if (!x) return { totals: 'No reading', events: 'No reading' };
    return {
        totals: 'Posted ' + x[1] + ' · Completed ' + x[2] + ' · Pending ' + x[4],
        events: 'Discarded ' + x[3] + ' · Queue full ' + x[5] + ' · Faults ' + x[6]
    };
}
function ingress_counts() {
    return counters(match(read('onu_ingress'), /^ingress=v1 accepted=([0-9]+) stale=([0-9]+) inactive=([0-9]+) rejected=([0-9]+)$/));
}
function ingress() {
    let x = count_labels(ingress_counts());
    if (!x) return { totals: 'No reading', drops: 'No reading' };
    return {
        totals: 'Accepted ' + x[1] + ' · Rejected ' + x[4],
        drops: 'Previous session ' + x[2] + ' · Service inactive ' + x[3]
    };
}
function wan(grant) {
    let x = counters(match(read('onu_wan'), /^wan=v2 vid=600 ifindex=([0-9]+) generation=([0-9]+) allowed=([01]) up=([01]) carrier=([01]) ipv4=([0-9]+) stale=([01])$/));
    if (!x || +x[1] > 2147483647 || (!+x[1] && (+x[4] || +x[5] || +x[6])) ||
        (!+x[4] && +x[5]) || (!+x[2] && +x[3]) || (+x[7] && (+x[4] || !+x[6])) ||
        (grant && (grant.generation != +x[2] || grant.wan600 != !!+x[3])))
        return 'No reading';
    if (!+x[1]) return 'Interface missing';
    if (+x[7]) return 'Reopening blocked · IPv4 from the previous session';
    if (!+x[3] || !+x[5])
        return +x[6] ? 'IPv4 kept while the VLAN is inactive' :
            !+x[3] ? 'Service not authorized' : !+x[4] ? 'Interface disabled' : 'No link';
    if (!grant) return 'No reading';
    return +x[6] ? 'IPv4 addresses on the interface · ' + x[6] : 'No IPv4 address';
}
function status() {
    let raw = read('onu_status');
    let mode = read('onu_profile');
    let storage = match(read('onu_storage'), /^profile_v1 state=(loaded|fallback) generation=([1-9][0-9]{0,9})$/);
    let channel = channel_sample();
    let sample = read('onu_vlans');
    let sample_status = match(raw, /^rtl9607c-onu-v1 serial=(configured|unset) mac=(configured|random) mode=(0x[01][0-9a-f]) rst_done=([01]) soft_rst=([01]) driver_tx=(disabled|enabled) registration=(unsupported|managed)$/);
    let current = service(sample_status ? raw : '');
    let policy = split(trim(fs.readfile(settings) ?? 'auto'), ' ');
    let devices = split(trim(fs.readfile('/tmp/uf-luci/active') ?? ''), ' ');
    let extra = slice(policy, 1);
    let valid = (policy[0] == 'manual' || policy[0] == 'auto') &&
                vlan_list(extra, 8) && index(extra, '600') < 0;
    return {
        manual: policy[0] == 'manual', extra: valid ? join(', ', extra) : '',
        devices: valid && devices[0] == '600' && vlan_list(devices, 17) ?
            join(', ', devices) : 'Waiting for confirmation',
        ready: !!match(raw, /^rtl9607c-onu-v1 serial=(configured|unset) mac=(configured|random) mode=0x1f rst_done=0 soft_rst=0 driver_tx=disabled registration=unsupported$/),
        sn: !!match(raw, / serial=configured /), mac: !!match(raw, / mac=configured /),
        optics: optical_profile(),
        guard: guard(),
        gtc: gtc(),
        dma: dma(),
        data_tx: data_tx(),
        ingress: ingress(),
        startup: preflight(sample_status),
        service: current, wan: wan(current.grant),
        mode, profile: storage && +storage[2] <= 4294967295 ? storage[1] : null,
        rx: !channel ? 'No reading' : length(channel) == 1 ? 'Channel unavailable' : 'Sample available',
        tx_enabled: sample_status?.[6] == 'enabled',
        tx: sample_status ? (sample_status[6] == 'enabled' ? 'Enabled' : 'Disabled') : 'No reading',
        vlan: !!match(fs.readfile('/proc/net/vlan/config') ?? '', /(^|\n)pon0\.600\s*\|\s*600\s*\|\s*pon0(\n|$)/),
        observed: observed_vlans(sample),
        slid: fs.stat(secret)?.size == 10
    };
}

function store_slid(value) {
    if (type(value) != 'string' || !match(value, /^([!-~]{10}|[0-9a-fA-F]{20})$/))
        return false;
    let bytes = length(value) == 20 ? hexdec(value) : value;
    let tmp = secret + '.new';
    if (length(bytes) == 10 && fs.writefile(tmp, bytes) == 10 &&
        fs.chmod(tmp, 0600) && fs.readfile(tmp) === bytes && fs.rename(tmp, secret))
        return true;
    fs.unlink(tmp);
    return false;
}

function configure_vlans(mode, extra) {
    if ((mode !== 'auto' && mode !== 'manual') || type(extra) != 'string' || length(extra) > 100)
        return [false, 'Invalid VLAN option.'];
    let ids = [];
    for (let id in split(replace(trim(extra), /[, ]+/g, ' '), ' ')) {
        if (!length(id) || id == '600')
            continue;
        if (!customer_vid(id))
            return [false, 'Use numbers from 1 to 4083. The switch reserves IDs 4084 to 4094.'];
        if (index(ids, id) < 0)
            push(ids, id);
    }
    if (length(ids) > 8)
        return [false, 'Add up to eight extra VLANs.'];
    let data = join(' ', [mode, ...ids]) + '\n';
    if (fs.writefile(settings + '.new', data) != length(data) ||
        !fs.rename(settings + '.new', settings))
        return [false, 'Could not store the list in RAM.'];
    return [true, 'List received. Click Refresh in five seconds to check the interfaces.'];
}

function apply(http) {
    let action = http.formvalue('action');
    if (action === 'vlans')
        return configure_vlans(http.formvalue('policy'), http.formvalue('extra'));
    if (action === 'forget')
        return fs.unlink(secret) || !fs.stat(secret) ? [true, 'SLID removed.'] : [false, 'Could not erase the SLID.'];
    if (action !== 'identity' && action !== 'slid' && action !== 'mode')
        return [false, 'Unknown action.'];
    if (!status().ready)
        return [false, busy];
    if (action === 'slid') {
        if (!store_slid(http.formvalue('slid')))
            return [false, 'Check the SLID format. The previous value was kept.'];
        return [true, 'SLID stored in RAM until reboot. No data was sent to the OLT.'];
    }
    if (action === 'mode') {
        let mode = http.formvalue('mode');
        if ((mode !== 'auto' && mode !== 'bench') || !write('onu_profile', mode) || read('onu_profile') !== mode)
            return [false, 'The driver did not confirm the selected mode.'];
        return [true, 'OLT mode updated in RAM.'];
    }
    let sn = http.formvalue('sn'), mac = http.formvalue('mac');
    if (type(sn) != 'string' || type(mac) != 'string' || (!sn && !mac))
        return [false, 'Fill in at least one of the two fields.'];
    if (sn) {
        if (match(sn, /^[0-9A-Fa-f]{16}$/))
            sn = hexdec(substr(sn, 0, 8)) + substr(sn, 8);
        if (!match(sn, /^[a-zA-Z0-9]{4}[0-9A-Fa-f]{8}$/))
            return [false, 'Check the GPON serial.'];
        sn = substr(sn, 0, 4) + uc(substr(sn, 4));
    }
    if (mac) {
        mac = lc(replace(mac, '-', ':'));
        if (match(mac, /^[0-9a-f]{12}$/))
            mac = join(':', map(match(mac, /../g), pair => pair[0]));
        if (!match(mac, /^[a-f0-9][02468ace](:[a-f0-9]{2}){5}$/) || mac == '00:00:00:00:00:00')
            return [false, 'Use six hexadecimal pairs of a unicast MAC.'];
        for (let path in ['/root/.uf-id/lan-mac','/root/.uf-id/wan-mac','/root/.uf-id/ap-mac','/sys/class/ieee80211/phy0/macaddress'])
            for (let address in split(fs.readfile(path) ?? '', '\n'))
                if (mac == lc(address))
                    return [false, 'The MAC is already reserved by another interface.'];
    }
    let request = sn && mac ? 'both ' + sn + ' ' + mac : sn ? 'serial ' + sn : 'mac ' + mac;
    if (!write('onu_identity', request))
        return [false, 'The driver refused the change. Check whether the MAC is in use.'];
    let actual = split(read('onu_identity'), ' ');
    if (length(actual) != 2 || (sn && actual[0] != sn) || (mac && actual[1] != mac) || read('address') != actual[1])
        return [false, 'Not confirmed by the driver. Check the state before trying again.'];
    return [true, 'Data confirmed by the driver in RAM.'];
}

return {
    status,
    current_service: () => service(read('onu_status')),
    offers,
    offered_vlans,
    count_text,
    gtc_counts,
    counter_readers: { onu_channel: channel_sample, onu_gtc: gtc_counts, onu_dma: dma_counts, onu_data: data_counts, onu_ingress: ingress_counts },
    apply: function() {
        include('gpon', { feedback: apply(http) });
    },
    logout: function() {
        ubus.call('session', 'destroy', { ubus_rpc_session: ctx.authsession });
        http.header('Set-Cookie', 'sysauth_https=; Max-Age=0; Secure; HttpOnly; SameSite=Strict; Path=' + dispatcher.build_url());
        http.redirect(dispatcher.build_url());
    }
};
