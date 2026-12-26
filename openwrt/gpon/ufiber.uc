// SPDX-License-Identifier: GPL-2.0-only
// Local, on-demand queries. No network listener or ONU configuration.
import * as ubus from 'ubus';
import * as uloop from 'uloop';
import * as fs from 'fs';

function sample() {
	let mac = fs.readfile('/sys/kernel/debug/uf_ports');
	if (!mac)
		return null;
	let gtc = fs.readfile('/sys/kernel/debug/uf_gtc');
	if (!gtc)
		return null;

	let lines = split(gtc, '\n');
	if (pop(lines) !== '')
		return null;
	let m = match(mac, /^active=0x([a-f0-9]{2}) link=0x([a-f0-9]{2}) forced=0x([a-f0-9]{2})\n$/);
	let v = match(lines[0], /^version=0x([a-f0-9]{8}) ready=([01]) valid=([01])$/);
	if (!m || !v)
		return null;
	let result = {
		board: 'UF-WIFI', mode: 'native-gtc-monitor',
		active_mask: int(m[1], 16), link_mask: int(m[2], 16), forced_mask: int(m[3], 16),
		version: v[1], ready: v[2] == '1', valid: v[3] == '1'
	};
	if ((result.active_mask | result.link_mask | result.forced_mask) & ~0x2f)
		return null;
	if (v[1] != '11110320')
		return length(lines) == 1 && !result.ready && !result.valid ? result : null;

	if (length(lines) != (result.valid ? 5 : 2))
		return null;
	let reset = match(lines[1], /^rst_done=([01]) soft_rst=([01])$/);
	if (!reset)
		return null;
	result.rst_done = int(reset[1]);
	result.soft_rst = int(reset[2]);
	if (result.ready != (result.rst_done == 1 && result.soft_rst == 0) || result.valid != result.ready)
		return null;
	if (!result.valid)
		return result;

	let s = match(lines[2], /^state_code=([0-9]{1,2}) superframe=([0-9]{1,10}) filter=([01])$/);
	let o = match(lines[3], /^opt_raw=([01]) opt_en=([01]) opt_pol=([01])$/);
	let c = match(lines[4], /^cdr_raw=([01]) cdr_en=([01]) cdr_pol=([01])$/);
	if (!s || !o || !c || int(s[1]) > 15 || int(s[2]) > 1073741823)
		return null;
	result.state_code = int(s[1]);
	result.superframe = int(s[2]);
	result.filter = int(s[3]);
	result.opt_raw = int(o[1]);
	result.opt_en = int(o[2]);
	result.opt_pol = int(o[3]);
	result.cdr_raw = int(c[1]);
	result.cdr_en = int(c[2]);
	result.cdr_pol = int(c[3]);
	return result;
}

function diagnose(s) {
	printf('GPON MAC 0x%s\n', s.version);
	printf('Switch port 5   active=%d link=%d forced=%d\n',
	       (s.active_mask >> 5) & 1, (s.link_mask >> 5) & 1, (s.forced_mask >> 5) & 1);
	if (s.version != '11110320') {
		print('Unknown MAC revision. Reset and downstream fields unavailable.\n');
		return;
	}
	printf('RST_DONE=%d SOFT_RST=%d\n', s.rst_done, s.soft_rst);
	if (!s.valid) {
		print(s.soft_rst ? 'Software reset is active.\n' : 'MAC reset completion is unconfirmed.\n');
		print('Downstream fields were not read.\n');
		return;
	}
	printf('State code %d   Superframe %d   Filter %d\n', s.state_code, s.superframe, s.filter);
	printf('Optical loss   raw=%d enabled=%d polarity=%d\n', s.opt_raw, s.opt_en, s.opt_pol);
	printf('Clock recovery raw=%d enabled=%d polarity=%d\n', s.cdr_raw, s.cdr_en, s.cdr_pol);
	print('A single reading cannot establish synchronization or registration.\n');
}

// This opt-in check is separate from status and the local ubus service.
if (ARGV[0] == 'init-check') {
	let line = fs.readfile('/sys/kernel/debug/uf_startup');
	let m = line && match(line, /^sds0_mode=0x([01][0-9a-f]) rst_done=([01]) soft_rst=([01])\n$/);
	if (!m) {
		warn('Missing or inconsistent startup reading.\n');
		exit(1);
	}
	let mode = int(m[1], 16);
	printf('%s', line);
	if (mode != 8)
		print(mode == 31 ? 'SerDes lane 0 is off.\n' : 'GPON mode is not selected on lane 0.\n');
	else
		print('GPON mode selected on lane 0.\n');
	if (m[3] == '1')
		print('Software reset is asserted.\n');
	else if (m[2] == '0')
		print('MAC reset completion is unconfirmed.\n');
	else
		print('MAC reset completion observed.\n');
	print('Read only. Clock, transmitter and optical service remain unverified.\n');
	exit(mode == 8 && m[2] == '1' && m[3] == '0' ? 0 : 2);
}

if (ARGV[0] == 'diagnose' || ARGV[0] == 'snapshot') {
	let s = sample();
	if (!s) {
		warn('Incomplete or inconsistent driver response.\n');
		exit(1);
	}
	if (ARGV[0] == 'diagnose')
		diagnose(s);
	else
		printf('%J\n', s);
	exit(s.valid ? 0 : 2);
}

if (ARGV[0] != 'serve')
	die('Expected diagnose, snapshot or serve');
uloop.init();
let bus = ubus.connect();
if (!bus) die('ubus unavailable');
let object = bus.publish('ufiber', {
	status: { args: {}, call: function(req) {
		return sample() ?? ubus.STATUS_UNKNOWN_ERROR;
	} }
});
if (!object) die('ufiber unavailable');
uloop.run();
