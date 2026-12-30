// SPDX-License-Identifier: GPL-2.0-only
// Exercise the panel's polling loop without a browser, network or real timers.
'use strict';
const assert = require('assert').strict;
const { Script } = require('vm');
const source = file => require('fs').readFileSync(require('path').join(__dirname, '../../openwrt/panel', file), 'utf8');
const script = new Script(source('uf-page.js'));

async function login() {
	const template = source('sysauth.ut');
	assert.match(template, /<section id="uf-signin">/);
	assert.match(template, /<form method="post"[^>]*id="uf-login"/);
	assert.match(template, /<button form="uf-login" type="submit"/);
	const start = new Script(template.match(/<script>([\s\S]*?)<\/script>/)[1]);
	for (const failure of ['missing', 'ui', 'view', 'empty', null]) {
		const button = { type: 'submit' }, section = { querySelector: () => button };
		const view = { hidden: true };
		const document = { getElementById: id => id === 'view' ? view : section };
		const L = { require: async () => {
			if (failure === 'ui') throw Error('UI unavailable');
			return { instantiateView: async () => {
				if (failure === 'view') throw Error('View unavailable');
				return failure === 'empty' ? undefined : {};
			} };
		} };
		start.runInNewContext(failure === 'missing' ? { document } : { document, L });
		await new Promise(setImmediate);
		assert.equal(button.type, failure ? 'submit' : 'button');
		assert.equal(section.hidden, !failure);
		assert.equal(view.hidden, !!failure);
	}
}

function menuSearch() {
	const handlers = {}, item = { append: () => {} };
	const field = { setAttribute() {}, addEventListener: (name, fn) => { handlers[name] = fn; } };
	const entries = ['network/wifi', 'network/wan'].map(path => ({
		pathname: '/admin/' + path, closest: () => null, textContent: path, parentNode: {}
	}));
	const menu = { firstElementChild: {}, prepend() {}, addEventListener() {},
		querySelectorAll: rule => rule.includes('ul a') ? entries : [] };
	let opened = 0, focused = 0;
	field.focus = () => { focused++; };
	field.getClientRects = () => [];
	const document = { getElementById: () => menu, addEventListener: (name, fn) => { handlers[name] = fn; },
		querySelector: () => ({ click: () => { opened++; } }),
		createElement: tag => tag === 'li' ? item : field };
	let translations = 0;
	new Script(source('uf-menu.js')).runInNewContext({ document, _: text => {
		if (text.startsWith('wi-fi wifi')) { translations++; return 'Conexão sem fio'; }
		return text;
	} });
	for (const term of ['wifi connectionless', 'wifi conexao', 'wifi conexão senha', 'wifi password', '']) {
		field.value = term;
		handlers.input();
		assert.equal(entries[0].parentNode.hidden, /connectionless|senha/.test(term));
		assert.equal(entries[1].parentNode.hidden, !!term);
	}
	assert.equal(translations, 1);
	handlers.keydown({ key: '/', target: {}, preventDefault() {} });
	field.checkVisibility = () => true;
	handlers.keydown({ key: '/', target: {}, preventDefault() {} });
	assert.equal(opened, 1);
	assert.equal(focused, 2);
}

function uploadReady() {
	assert.match(source('update.ut'), /<button [^>]*disabled>.*Send and check/);
	for (const supported of [false, true]) {
		const events = {}, button = { disabled: true }, warning = { hidden: false };
		const form = { dataset: { most: '10223727' }, querySelector: () => button, addEventListener: (name, fn) => { events[name] = fn; } };
		const image = { addEventListener: (name, fn) => { events[name] = fn; }, setCustomValidity: text => { image.error = text; } };
		const ids = { 'uf-image': form, 'uf-upload-needed': warning, image };
		const document = { getElementById: id => ids[id] };
		new Script(source('uf-update.js')).runInNewContext({ document, FormData: class {},
			XMLHttpRequest: supported ? class {} : undefined, _: x => x });
		assert.equal(button.disabled, !supported);
		assert.equal(warning.hidden, supported);
		assert.equal(!!events.submit, supported);
		if (supported) for (const size of [0, 10223727, 10223728, 524288]) {
			image.files = [{ size }];
			events.change();
			assert.equal(!!image.error, size === 0 || size > 10223727);
		}
	}
}

async function updateFailures() {
	const bar = { title: '38%', firstElementChild: { style: {} } }, lost = { hidden: true };
	const work = { hidden: false, dataset: { state: 'writing' }, querySelector: () => bar };
	let next, left = 0, calls = 0, reply = 'error';
	const away = { hidden: true, dispatchEvent: event => {
		assert.equal(event.type, 'uf-away');
		left++;
	} };
	const document = { getElementById: id => ({ 'uf-writing': work, 'uf-status-lost': lost })[id],
		querySelector: selector => selector === '[data-restart]' ? away : { dataset: { pageUrl: '/' } } };
	new Script(source('uf-update.js')).runInNewContext({ document,
		Event: class { constructor(type) { this.type = type; } },
		setTimeout: fn => { next = fn; },
		fetch: async () => {
			calls++;
			if (reply === 'timeout') throw Error('timeout');
			return { status: reply === 'error' ? 500 : 200, ok: reply !== 'error', text: async () => reply };
		},
		DOMParser: class { parseFromString(state) {
			return { getElementById: () => ({ dataset: { state },
				querySelector: () => ({ title: state === 'done' ? '100%' : '78%' }) }) };
		} }
	});
	for (let i = 1; i <= 4; i++) {
		if (i > 2) reply = 'timeout';
		const poll = next;
		next = null;
		await poll();
		assert.equal(calls, i);
		assert.equal(left, 0);
		assert.equal(work.hidden, false);
		assert.equal(lost.hidden, i < 3);
		assert.equal(bar.title, '38%');
	}
	reply = 'writing';
	await next();
	assert.equal(lost.hidden, true);
	assert.equal(bar.title, '78%');
	assert.equal(away.hidden, true);
	reply = 'done';
	const finish = next;
	next = null;
	await finish();
	assert.equal(left, 1);
	assert.equal(bar.title, '100%');
	assert.equal(next, null);
	assert.equal(work.hidden, true);
	assert.equal(away.hidden, false);
}

function panel(ids, dataset = {}, { legacy, traffic, away, online, delay = '', controls = {} } = {}) {
	const tiles = traffic ? Array.from({ length: 4 }, () => ({ hidden: true, lastElementChild: {} })) : [];
	const axes = { children: [{}, {}] };
	const graph = { querySelectorAll: () => [], setAttribute() {}, addEventListener() {},
		querySelector: name => name === '.uf-axis' ? axes : { firstElementChild: { children: [] } } };
	const plot = { firstElementChild: { dataset: { failed: 'missing' } }, querySelector: () => graph };
	const sections = [], tabs = [];
	const events = {}, parts = {}, page = { dataset: { pageUrl: '/', ...dataset },
		querySelector: selector => selector === '[data-restart]' ? away : selector === '.uf-plot' ? plot : controls[selector] ?? null,
		querySelectorAll: selector => selector === '[data-traffic] > div' ? tiles : selector === 'section[data-part]' ? sections : [] };
	for (const id of ids)
		parts[id] = { id, dataset: { live: delay }, contains: () => false, querySelector: () => null };
	const guest = parts['uf-guest-state'];
	if (guest) {
		guest.firstChild = { textContent: 'Guest network' };
		guest.innerHTML = 'Starting';
		guest.querySelector = name => name === '.label' ? { cloneNode: () => ({ textContent: guest.innerHTML }) } : null;
		for (const id of ['uf-home', 'uf-guests'])
			sections.push({ id, dataset: {}, before() {}, addEventListener() {}, setAttribute() {},
				querySelector: () => id === 'uf-guests' ? guest : { textContent: 'Home', querySelector: () => null } });
	}
	const document = {
		documentElement: { lang: 'en' }, querySelector: () => page, getElementById: id => parts[id] ?? null,
		querySelectorAll: selector => selector === '[data-live][id]' ? Object.values(parts) : [],
		createElement: tag => {
			const node = { setAttribute() {}, addEventListener() {}, append(item) { this.badge = item; } };
			if (tag === 'button') tabs.push(node);
			return node;
		},
		addEventListener: (name, fn) => { events[name] = fn; }
	};
	const state = { parts, events, document, tabs, tiles, calls: 0, live: true, text: 'Starting' };
	script.runInNewContext({
		document, window: document, navigator: { onLine: online },
		location: { pathname: '/', assign: href => { state.destination = href; } },
		setInterval: (fn, ms) => { state.ms = ms; return state.poll = fn; },
		clearInterval: fn => { if (state.poll === fn) state.poll = null; },
		setTimeout: fn => (state.resume = fn),
		clearTimeout: fn => { if (state.resume === fn) state.resume = null; },
		AbortSignal: legacy ? undefined : { timeout: ms => ({ ms }) },
		L: { require: async () => ({ declare: ({ method }) => method === 'traffic' ? traffic : () => state.summary ?? state.text }) },
		fetch: async (url, options) => {
			state.calls++;
			state.signal = options.signal;
			if (state.pause) await state.pause;
			return { ok: !state.failed, text: async () => state.text };
		},
		DOMParser: class {
			parseFromString(text) {
				return { getElementById: id => state.incomplete ? null : state.next?.[id] ??
					({ innerHTML: text, className: 'uf-pill good', dataset: state.live ? { live: '' } : {} }) };
			}
		}
	});
	return state;
}

async function liveDetails() {
	const wan = source('net.ut');
	assert.match(wan, /<dd id="uf-six" data-live>{{ six\.text }}/);
	assert.doesNotMatch(wan, /<section [^>]*id="uf-provider"[^>]*data-live/);
	const internet = panel(['uf-six'], { summary: '' });
	for (const six of ['asking', 'active', 'failed']) {
		internet.summary = { headline: 'Connected', six };
		internet.text = six;
		await internet.poll();
		await internet.poll();
		assert.equal(internet.parts['uf-six'].innerHTML, six);
	}
	assert.equal(internet.calls, 3);

	const networks = source('networks.ut');
	assert.match(networks, /if \(now\.backup\).*<p id="uf-backup" data-live="15">/);
	assert.doesNotMatch(networks, /<(?:form|select|section) [^>]*data-live/);
	const spare = panel(['uf-spare-link', 'uf-backup'], {}, { delay: '15' });
	assert.equal(spare.ms, 15000);
	for (const label of ['Ready', 'In use', 'No signal']) {
		spare.next = { 'uf-backup': { innerHTML: label, dataset: { live: '15' } },
			'uf-spare-link': { innerHTML: label === 'No signal' ? 'LAN4' : 'LAN4 · in use', dataset: { live: '15' } } };
		await spare.poll();
		assert.equal(spare.parts['uf-backup'].innerHTML, label);
	}
	assert.equal(spare.parts['uf-spare-link'].innerHTML, 'LAN4');

	assert.match(source('usage.ut'), /id="uf-quota" data-live>\s*{% if \(now\.part >= 0\.8\).*\n.*now\.part >= 1.*\n{% endif %}\s*<\/div>/);
	const usage = panel(['uf-data', 'uf-quota']);
	for (const [total, alert] of [['79%', ''], ['81%', 'warning'], ['101%', 'error'], ['0%', '']]) {
		usage.text = total;
		usage.next = { 'uf-quota': { innerHTML: alert, dataset: { live: '' } } };
		await usage.poll();
		assert.equal(usage.parts['uf-data'].innerHTML, total);
		assert.equal(usage.parts['uf-quota'].innerHTML, alert);
	}
}

async function guestTimer() {
	const wifi = source('wifi.ut');
	assert.doesNotMatch(wifi, /<(?:form|input|select|section) [^>]*(?:guestLive|data-live)/);
	const ids = ['uf-guest-state', 'uf-guest-save', 'uf-guest-actions'];
	for (const id of ids) assert.ok(wifi.includes('id="' + id + '"{{ guestLive }}'));
	const guests = panel(['uf-state', ...ids]);
	assert.equal(guests.tabs[1].badge.textContent, 'Starting');
	assert.equal(guests.ms, 5000);
	const reply = (text, seconds) => {
		const dataset = seconds ? { live: String(seconds) } : {};
		guests.next = {
			'uf-state': { innerHTML: 'On', dataset: {} },
			'uf-guest-state': { innerHTML: text, dataset },
			'uf-guest-save': { innerHTML: seconds ? 'Save' : 'Turn on', dataset },
			'uf-guest-actions': { innerHTML: seconds ? 'Turn off' : '', dataset }
		};
	};
	reply('On for another 1 min', 40);
	await guests.poll();
	assert.equal(guests.ms, 40000);
	assert.equal(guests.tabs[1].badge.textContent, 'On for another 1 min');
	guests.document.hidden = true;
	await guests.poll();
	assert.equal(guests.calls, 1);
	guests.document.hidden = false;
	reply('Off', 0);
	guests.events.visibilitychange();
	await new Promise(setImmediate);
	assert.equal(guests.tabs[1].badge.textContent, 'Off');
	assert.equal(guests.parts['uf-guest-state'].innerHTML, 'Off');
	assert.equal(guests.parts['uf-guest-save'].innerHTML, 'Turn on');
	assert.equal(guests.parts['uf-guest-actions'].innerHTML, '');
	assert.equal(guests.poll, null);
}

function deviceFilters() {
	const field = { value: '', addEventListener(name, fn) { this[name] = fn; } };
	const buttons = ['all', 'online', 'paused', 'new'].map(value => ({
		value, addEventListener(name, fn) { this[name] = fn; }, setAttribute(name, state) { this[name] = state; }
	}));
	const count = {}, bulk = {}, empty = {};
	const device = (name, ip, mac, flag) => ({
		cells: [name, ip, mac, ''].map(textContent => ({ textContent })),
		querySelector: selector => selector === flag ? {} : null
	});
	const rows = [{}, device('Câmera', '192.168.58.20', '02:00:00:00:00:0a', '[data-presence=online]'),
		device('TV', '192.168.58.21', '02:00:00:00:00:0b', '[value=resume]')];
	const table = { rows, parentNode: { querySelectorAll: () => [bulk] } };
	panel([], {}, { controls: {
		'.uf-filter': { querySelector: s => s === 'input' ? field : count, querySelectorAll: () => buttons },
		'#uf-clients': table, '.uf-empty': empty
	} });
	assert.equal(count.textContent, '2 / 2');
	for (const text of ['camera 58.20', '02-00-00-00-00-0A', '02000000000a']) {
		field.value = text;
		field.input();
		assert.equal(count.textContent, '1 / 2');
		assert.equal(rows[1].hidden, false);
		assert.equal(bulk.hidden, true);
	}
	buttons[2].click();
	assert.equal(table.hidden, true);
	assert.equal(empty.hidden, false);
	field.keydown({ key: 'Escape' });
	assert.equal(field.value, '');
	assert.equal(buttons[0]['aria-pressed'], true);
	assert.equal(bulk.hidden, false);
	assert.equal(count.textContent, '2 / 2');
}

async function trafficRecovery() {
	for (const view of ['net.ut', 'connection.ut']) assert.match(source(view), /include\('uftraffic'\)/);
	const wan = source('uftraffic.ut');
	assert.doesNotMatch(wan, /if \(sum\):/);
	assert.match(wan, /data-traffic>[\s\S]*?totals \? conn\.amount\(totals.rx\) : '–'/);
	const data = [null, [3600, 0], [3603, 3000], [3, 1], [6, 2], [9, 3]];
	const rates = panel([], {}, { traffic: () => {
		const row = data.shift();
		return row && { time: row[0], rx: row[1], tx: row[1] };
	} });
	await new Promise(setImmediate);
	const values = () => rates.tiles.map(tile => tile.lastElementChild.textContent);
	assert.deepEqual(values(), ['–', '–', '–', '–']);
	await rates.poll();
	assert.deepEqual(values(), ['–', '–', '0 B', '0 B']);
	await rates.poll();
	assert.deepEqual(values(), ['8 kbit/s', '8 kbit/s', '3 kB', '3 kB']);
	await rates.poll();
	assert.deepEqual(values(), ['–', '–', '1 B', '1 B']);
	await rates.poll();
	assert.deepEqual(values(), ['3 bit/s', '3 bit/s', '2 B', '2 B']);

	// A reply received while hidden is not a baseline for the visible tab.
	const during = rates.poll();
	rates.document.hidden = true;
	rates.events.visibilitychange();
	await during;
	assert.deepEqual(values(), ['–', '–', '2 B', '2 B']);
	rates.document.hidden = false;
	data.push([12, 3003], [15, 6003]);
	await rates.poll();
	assert.deepEqual(values(), ['–', '–', '3.0 kB', '3.0 kB']);
	await rates.poll();
	assert.deepEqual(values(), ['8 kbit/s', '8 kbit/s', '6.0 kB', '6.0 kB']);
}

async function fiberReadings() {
	// The first render defines both the tabs and the set of live elements.
	const connection = source('connection.ut');
	const alarms = connection.match(/<section [^>]*id="uf-alarms"[^>]*>[\s\S]*?<\/section>/)[0];
	assert.match(alarms, /data-live data-part>[\s\S]*?if \(length\(line\)\)[\s\S]*?else[\s\S]*?Reading unavailable/);
	const summary = connection.match(/data-summary="(\d+)"/)[1];
	const page = panel(['uf-alarms'], { summary });
	page.summary = 'Connected';
	for (const text of ['Reading unavailable', 'Active now', 'Reading unavailable', 'Not active']) {
		page.text = text;
		for (let i = 0; i < Number(summary); i++) await page.poll();
		assert.equal(page.parts['uf-alarms'].innerHTML, text);
	}

	// Refresh the verified interfaces independently of unsaved VLAN edits.
	const gpon = source('gpon.ut');
	for (const template of [connection, gpon]) {
		assert.match(template, /data-stale=".*Readings may be out of date/);
		const readings = panel(['uf-state'], { stale: 'Old readings', summary: '2' });
		const badge = readings.parts['uf-state'];
		Object.defineProperty(badge, 'textContent', { set(text) { this.innerHTML = text; } });
		readings.text = 'Registered';
		await readings.poll();
		for (const problem of ['failed', 'incomplete', 'timeout']) {
			await readings.poll(); // cached summary
			if (problem === 'timeout') readings.pause = Promise.reject(Error('timed out'));
			else readings[problem] = true;
			await readings.poll();
			assert.equal(badge.className, 'uf-pill busy');
			assert.equal(badge.innerHTML, 'Old readings');
			readings.pause = readings[problem] = null;
			await readings.poll();
			assert.equal(badge.innerHTML, 'Registered');
			assert.equal(badge.className, 'uf-pill good');
		}
	}
	const verified = gpon.split('\n').find(line => line.includes('Verified interfaces'));
	assert.match(verified, /<p [^>]*id="[^"]+"[^>]*data-live>.*named\(state\.devices\).*<\/p>/);
	assert.doesNotMatch(gpon, /<section [^>]*id="uf-advanced"[^>]*data-live/);
}

async function backupFile() {
	const events = {};
	const listen = (name, fn) => { events[name] = fn; };
	const pick = { addEventListener: listen };
	const file = { addEventListener: listen, setCustomValidity: message => { file.error = message; } };
	const elements = { file, pick, 'uf-pick': {} };
	new Script(source('uf-file.js')).runInNewContext({ document: { getElementById: id => elements[id] }, _: s => s });
	function select(text, size = 12) {
		pick.files = [{ text, size }];
		return events.change();
	}
	let finish;
	const delayed = () => new Promise(resolve => { finish = resolve; });
	const first = select(delayed);
	await select(async () => 'newer');
	finish('stale');
	await first;
	assert.equal(file.value, 'newer');
	const second = select(delayed);
	assert.equal(file.value, '');
	file.value = 'pasted';
	events.input();
	finish('stale');
	await second;
	assert.equal(file.value, 'pasted');
	await select(async () => { throw Error('read failed'); });
	assert.ok(file.error);
	events.input();
	assert.equal(file.error, '');
	await select(() => assert.fail('oversized file was read'), 32769);
	assert.match(file.error, /too large/);
}

function automaticDarkMode() {
	const script = new Script(source('header.ut').match(/<script>([\s\S]*?)<\/script>/)[1]);
	for (const legacy of [false, true]) {
		let changed;
		const seen = [], document = { querySelector: () => ({ setAttribute: (_, value) => seen.push(value) }) };
		const media = legacy ? { addListener: fn => { changed = fn; } } : { addEventListener: (_, fn) => { changed = fn; } };
		script.runInNewContext({ document, window: { matchMedia: () => ({ ...media, matches: true }) } });
		changed({ matches: false });
		assert.deepEqual(seen, [true, false]);
	}
}

async function copyPassword() {
	let copy;
	const button = { textContent: 'Copy password', dataset: { copy: 'word' }, addEventListener: (_, fn) => { copy = fn; } };
	const timers = new Set();
	new Script(source('uf-wifi.js')).runInNewContext({
		document: { querySelectorAll: selector => selector === '[data-copy]' ? [button] : [],
			getElementById: () => ({ textContent: 'test' }) },
		navigator: { clipboard: { writeText: async () => {} } }, _: word => word,
		setTimeout: fn => { timers.add(fn); return fn; }, clearTimeout: fn => timers.delete(fn)
	});
	await copy();
	const [first] = timers;
	await copy();
	assert.equal(button.textContent, 'Copied');
	assert.equal(timers.size, 1);
	assert.equal(timers.has(first), false);
	[...timers][0]();
	assert.equal(button.textContent, 'Copy password');
}

async function test() {
	automaticDarkMode();
	deviceFilters();
	await fiberReadings();
	await liveDetails();
	await guestTimer();
	await trafficRecovery();
	await copyPassword();
	await backupFile();
	await login();
	menuSearch();
	uploadReady();
	await updateFailures();
	// An expired countdown waits for an online event without running a timer.
	for (const online of [false, true]) {
		const nodes = { '[data-left]': { lastElementChild: {} }, '[data-away]': {}, a: { href: '/' } };
		const away = { dataset: { restart: '0' }, querySelector: name => nodes[name] };
		const restart = panel([], {}, { away, online });
		restart.poll();
		assert.equal(restart.poll, null);
		assert.equal(nodes['[data-away]'].hidden, online);
		if (!online) {
			assert.equal(restart.destination, undefined);
			restart.events.online();
		}
		assert.equal(restart.destination, '/');
	}

	// wifi.ut removes data-live once the radio is ready.
	const wifi = panel(['status'], {}, { legacy: true });
	await wifi.poll();
	wifi.live = false;
	wifi.text = 'On';
	await wifi.poll();
	assert.equal(wifi.parts.status.innerHTML, 'On');
	assert.equal(wifi.poll, null, 'stop fetching the whole Wi-Fi page after startup');

	// A slow response cannot overwrite a pending form or let a new poll begin.
	const job = panel(['status']);
	let finish;
	job.pause = new Promise(resolve => { finish = resolve; });
	const pending = job.poll();
	await job.poll();
	assert.equal(job.calls, 1);
	assert.ok(job.signal.ms > 0);
	job.events.submit({ target: { dataset: {} } });
	finish();
	await pending;
	await job.poll();
	assert.equal(job.calls, 1);
	assert.equal(job.parts.status.innerHTML, undefined);
	job.resume();
	job.document.hidden = true;
	await job.poll();
	assert.equal(job.calls, 1);
	job.document.hidden = false;
	job.pause = Promise.reject(new Error('timed out'));
	await job.poll();
	assert.equal(job.calls, 2);
	job.pause = null;
	await job.poll();
	assert.equal(job.calls, 3);
	assert.equal(job.parts.status.innerHTML, 'Starting');
	job.events.submit({ target: { dataset: {} } });
	job.events.pageshow({ persisted: true });
	assert.equal(job.resume, null);
	job.events.submit({ target: { dataset: {} } });
	await job.poll();
	assert.equal(job.calls, 3);
	job.resume();

	// A temporary change updated only the unfocused part. Returning to the
	// previous summary must update it again, even if that summary was cached.
	const net = panel(['status', 'line'], { summary: '' });
	await net.poll();
	await net.poll();
	assert.equal(net.calls, 1);
	net.parts.line.contains = () => true;
	net.text = 'Up';
	await net.poll();
	assert.equal(net.parts.line.innerHTML, 'Starting');
	assert.equal(net.parts.status.innerHTML, 'Up');
	net.parts.line.contains = () => false;
	net.text = 'Starting';
	await net.poll();
	assert.equal(net.parts.status.innerHTML, 'Starting');

	// Hide the page between submitting a traffic request and receiving the
	// counters. The next visible sample must start a new measurement.
	let sample = 0;
	let unavailable = false;
	const rates = panel([], {}, { traffic: () => {
		if (unavailable) throw Error('Counters unavailable');
		return { time: ++sample, rx: sample, tx: sample };
	} });
	await new Promise(setImmediate);
	const reading = rates.poll();
	rates.document.hidden = true;
	await reading;
	assert.equal(rates.tiles[2].lastElementChild.textContent, '1 B');
	rates.document.hidden = false;
	await rates.poll();
	assert.equal(rates.tiles[0].hidden, false);
	assert.equal(rates.tiles[0].lastElementChild.textContent, '–');
	await rates.poll();
	assert.equal(rates.tiles[0].lastElementChild.textContent, '8 bit/s');
	unavailable = true;
	await rates.poll();
	for (const tile of rates.tiles) assert.equal(tile.lastElementChild.textContent, '–');
	unavailable = false;
	await rates.poll();
	assert.equal(rates.tiles[0].lastElementChild.textContent, '–');
	await rates.poll();
	assert.equal(rates.tiles[0].lastElementChild.textContent, '8 bit/s');
}

// An unresolved promise alone does not keep Node running.
const deadline = setTimeout(() => { throw new Error('Panel polling test stalled'); }, 15000);
test().catch(error => { console.error(error); process.exitCode = 1; })
	.finally(() => clearTimeout(deadline));
