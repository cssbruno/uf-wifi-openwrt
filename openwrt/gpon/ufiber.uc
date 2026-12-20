// SPDX-License-Identifier: GPL-2.0-only
// Transient local ubus provider, no network listener. Never configure the ONU.
import * as ubus from 'ubus';
import * as uloop from 'uloop';
import * as fs from 'fs';

function sample() {
	let result = { board: 'UF-WIFI', mode: 'native-gtc-monitor', valid: false };
	let mac = fs.readfile('/sys/kernel/debug/uf_ports');
	let gtc = fs.readfile('/sys/kernel/debug/uf_gtc');
	if (!mac || !gtc)
		return result;
	let m = match(mac, /^active=0x([a-f0-9]+) link=0x([a-f0-9]+) forced=0x([a-f0-9]+)/);
	let v = match(gtc, /^version=0x([a-f0-9]{8}) ready=([01]) valid=([01])/);
	if (!m || !v)
		return result;
	result.active_mask = int(m[1], 16);
	result.link_mask = int(m[2], 16);
	result.forced_mask = int(m[3], 16);
	result.version = v[1];
	result.ready = v[2] == '1';
	if (v[1] != '11110320')
		return result;
	let reset = match(gtc, /rst_done=([01]) soft_rst=([01])/);
	if (!reset)
		return result;
	result.rst_done = int(reset[1]);
	result.soft_rst = int(reset[2]);
	if (!result.ready || v[3] != '1' || !result.rst_done || result.soft_rst)
		return result;
	let s = match(gtc, /state_code=([0-9]+) superframe=([0-9]+) filter=([01])/);
	let o = match(gtc, /opt_raw=([01]) opt_en=([01]) opt_pol=([01])/);
	let c = match(gtc, /cdr_raw=([01]) cdr_en=([01]) cdr_pol=([01])/);
	if (!s || !o || !c || int(s[1]) > 15 || int(s[2]) > 1073741823)
		return result;
	result.valid = true;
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

uloop.init();
let bus = ubus.connect();
if (!bus) die('ubus unavailable');
let object = bus.publish('ufiber', {
	status: { args: {}, call: function(req) { return sample(); } }
});
if (!object) die('ufiber unavailable');
uloop.run();
