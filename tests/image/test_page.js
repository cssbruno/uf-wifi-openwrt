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
		const form = { querySelector: () => button, addEventListener: (name, fn) => { events[name] = fn; } };
		const ids = { 'uf-image': form, 'uf-upload-needed': warning, image: { addEventListener() {} } };
		const document = { getElementById: id => ids[id] };
		new Script(source('uf-update.js')).runInNewContext({ document, FormData: class {},
			XMLHttpRequest: supported ? class {} : undefined });
		assert.equal(button.disabled, !supported);
		assert.equal(warning.hidden, supported);
		assert.equal(!!events.submit, supported);
	}
}

async function updateFailures() {
	const work = { dataset: {} };
	let next, left = 0, calls = 0;
	const away = { hidden: true, dispatchEvent: event => {
		assert.equal(event.type, 'uf-away');
		left++;
	} };
	const document = { getElementById: id => id === 'uf-writing' ? work : null,
		querySelector: selector => selector === '[data-restart]' ? away : { dataset: { pageUrl: '/' } } };
	new Script(source('uf-update.js')).runInNewContext({ document,
		Event: class { constructor(type) { this.type = type; } },
		setTimeout: fn => { next = fn; },
		fetch: async () => {
			calls++;
			return { status: 500, ok: false, text: async () => 'error' };
		},
		DOMParser: class { parseFromString() { return { getElementById: () => null }; } }
	});
	for (let i = 1; i <= 3; i++) {
		const poll = next;
		next = null;
		await poll();
		assert.equal(calls, i);
		assert.equal(left, i === 3 ? 1 : 0);
	}
	assert.equal(next, null);
	assert.equal(work.hidden, true);
	assert.equal(away.hidden, false);
}

function panel(ids, dataset = {}, { legacy, traffic, away, online } = {}) {
	const tiles = traffic ? Array.from({ length: 4 }, () => ({ hidden: true, lastElementChild: {} })) : [];
	const events = {}, parts = {}, page = { dataset: { pageUrl: '/', ...dataset },
		querySelector: selector => selector === '[data-restart]' ? away : null,
		querySelectorAll: selector => selector === '[data-traffic] > div' ? tiles : [] };
	for (const id of ids)
		parts[id] = { id, contains: () => false, querySelector: () => null };
	const document = {
		querySelector: () => page, getElementById: () => null,
		querySelectorAll: selector => selector === '[data-live][id]' ? Object.values(parts) : [],
		addEventListener: (name, fn) => { events[name] = fn; }
	};
	const state = { parts, events, document, tiles, calls: 0, live: true, text: 'Starting' };
	script.runInNewContext({
		document, window: document, navigator: { onLine: online },
		location: { pathname: '/', assign: href => { state.destination = href; } },
		setInterval: fn => (state.poll = fn),
		clearInterval: fn => { if (state.poll === fn) state.poll = null; },
		setTimeout: fn => (state.resume = fn),
		clearTimeout: fn => { if (state.resume === fn) state.resume = null; },
		AbortSignal: legacy ? undefined : { timeout: ms => ({ ms }) },
		L: { require: async () => ({ declare: ({ method }) => method === 'traffic' ? traffic : () => state.text }) },
		fetch: async (url, options) => {
			state.calls++;
			state.signal = options.signal;
			if (state.pause) await state.pause;
			return { ok: true, text: async () => state.text };
		},
		DOMParser: class {
			parseFromString(text) {
				return { getElementById: () => ({ innerHTML: text, dataset: state.live ? { live: '' } : {} }) };
			}
		}
	});
	return state;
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
	assert.equal(rates.tiles[0].hidden, true);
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
