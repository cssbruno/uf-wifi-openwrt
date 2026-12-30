'use strict';
// The UF-WIFI pages: state that refreshes by itself, fields that depend on
// the connection type, passwords to show and a question before data is erased.
(function() {
	const page = document.querySelector('.uf[data-page-url]');
	if (!page) return;
	const url = page.dataset.pageUrl;

	// The answer to a form lives at another address. Reloading must not send it again.
	if (location.pathname !== url) history.replaceState(null, '', url + location.hash);

	// The parts of a page are tabs, so that there is one to look at instead of a
	// pile. The address names the open one, also after a form was sent. A part
	// that waits for the owner comes first. Without this all of them are there.
	const parts = [...page.querySelectorAll('section[data-part]')];
	const tabFor = new Map();
	function nameTab(tab, title) {
		const state = title.querySelector('.label');
		tab.textContent = state ? title.firstChild.textContent : title.textContent;
		if (state) tab.append(state.cloneNode(true));
	}
	if (parts.length > 1) {
		const bar = document.createElement('div');
		const tabs = parts.map(part => {
			const tab = document.createElement('button'), title = part.querySelector('h3');
			tab.type = 'button';
			tab.id = part.id + '-tab';
			tabFor.set(title, tab);
			nameTab(tab, title);
			tab.setAttribute('role', 'tab');
			tab.setAttribute('aria-controls', part.id);
			part.setAttribute('role', 'tabpanel');
			part.setAttribute('aria-labelledby', tab.id);
			tab.addEventListener('click', () => { open(part); history.replaceState(null, '', '#' + part.id); });
			return tab;
		});
		const open = part => parts.forEach((other, i) => {
			other.hidden = other !== part;
			tabs[i].setAttribute('aria-selected', other === part);
			tabs[i].tabIndex = other === part ? 0 : -1;
			if (other === part) bar.scrollLeft = tabs[i].offsetLeft - 40;
		});
		const named = () => parts.find(part => '#' + part.id === location.hash);
		bar.className = 'uf-tabs';
		bar.setAttribute('role', 'tablist');
		bar.setAttribute('data-count', parts.length);
		bar.append(...tabs);
		bar.addEventListener('keydown', ev => {
			const step = { ArrowRight: 1, ArrowLeft: -1 }[ev.key];
			const next = ev.key === 'Home' ? tabs[0] : ev.key === 'End' ? tabs[tabs.length - 1] :
				step && tabs[(tabs.indexOf(ev.target) + step + tabs.length) % tabs.length];
			if (next) { ev.preventDefault(); next.click(); next.focus(); }
		});
		parts[0].before(bar);
		open(parts.find(part => 'open' in part.dataset) ?? named() ?? parts[0]);
		window.addEventListener('hashchange', () => {
			const part = named() ?? (!location.hash && parts[0]);
			if (part) { open(part); bar.scrollIntoView({ block: 'start' }); }
		});
		parts.forEach(part => part.addEventListener('submit', ev => {
			const to = ev.target.getAttribute('action') || '';
			if (!to.includes('#')) ev.target.setAttribute('action', to + '#' + part.id);
		}));
	}

	// The router is away. Count down, then go back to the panel. It has a new
	// certificate by then, so only a whole new page can ask for it.
	const away = page.querySelector('[data-restart]');
	const leave = () => {
		const end = Date.now() + away.dataset.restart * 1000;
		const [ text, lost ] = [ '[data-left]', '[data-away]' ].map(name => away.querySelector(name));
		const count = setInterval(() => {
			const left = Math.max(0, Math.ceil((end - Date.now()) / 1000));
			text.hidden = !left;
			text.lastElementChild.textContent = Math.floor(left / 60) + ':' + ('' + left % 60).padStart(2, '0');
			lost.hidden = left > 0 || navigator.onLine;
			if (left) return;
			clearInterval(count);
			const back = () => location.assign(away.querySelector('a').href);
			if (navigator.onLine) back();
			else window.addEventListener('online', back, { once: true });
		}, 500);
	};
	// The Update page shows this part only at the end, see uf-update.js.
	if (away?.hidden) away.addEventListener('uf-away', leave, { once: true });
	else if (away) leave();

	const access = document.getElementById('access');
	function fit() {
		document.querySelectorAll('[data-only]').forEach(part => {
			const off = part.dataset.only !== access.value;
			part.hidden = off;
			part.querySelectorAll('input').forEach(field => { field.disabled = off; });
		});
	}
	if (access) { access.addEventListener('change', fit); fit(); }

	// A password can be read before it is sent.
	page.querySelectorAll('input[type=password]').forEach(field => {
		const eye = document.createElement('button'), name = field.labels[0].textContent;
		const show = on => {
			field.type = on ? 'text' : 'password';
			eye.textContent = on ? _('Hide') : _('Show');
			eye.setAttribute('aria-label', eye.textContent + ' ' + name);
		};
		eye.type = 'button';
		eye.className = 'uf-eye ic i-eye';
		eye.addEventListener('click', () => show(field.type === 'password'));
		field.form.addEventListener('submit', () => show(false));
		show(false);
		field.after(eye);
	});

	document.querySelectorAll('form[data-sure]').forEach(form =>
		form.addEventListener('submit', ev => { if (!confirm(form.dataset.sure)) ev.preventDefault(); }));

	// Filter only the visible client list. Bulk actions always cover the full
	// list on the router, so leave them out while a subset is being shown.
	const finder = page.querySelector('.uf-filter');
	if (finder) {
		const field = finder.querySelector('input'), buttons = finder.querySelectorAll('button');
		const table = page.querySelector('#uf-clients'), empty = page.querySelector('.uf-empty');
		const plain = s => s.toLowerCase().normalize('NFD').replace(/[\u0300-\u036f]/g, '');
		const rows = [...table.rows].slice(1).map(row => ({
			row, text: plain([...row.cells].slice(0, 4).map(cell => cell.textContent).join(' ')),
			mac: row.cells[2].textContent.replace(/:/g, '').toLowerCase(),
			online: row.querySelector('[data-presence=online]'),
			paused: row.querySelector('[value=resume]'), new: row.querySelector('.uf-new')
		}));
		const group = table.parentNode.querySelectorAll('form.uf-action');
		let mode = 'all';
		function filter() {
			const terms = plain(field.value).trim().split(/\s+/);
			let found = 0;
			for (const item of rows) {
				const hit = terms.every(term => item.text.includes(term) ||
					/^[a-f0-9][a-f0-9:-]+$/.test(term) && item.mac.includes(term.replace(/[:-]/g, '')));
				item.row.hidden = !(hit && (mode === 'all' || item[mode]));
				if (!item.row.hidden) found++;
			}
			table.hidden = !found;
			empty.hidden = !!found;
			finder.querySelector('[role=status]').textContent = found + ' / ' + rows.length;
			for (const form of group) form.hidden = found !== rows.length;
			for (const button of buttons) button.setAttribute('aria-pressed', mode === button.value);
		}
		for (const button of buttons) button.addEventListener('click', () => { mode = button.value; filter(); });
		field.addEventListener('input', filter);
		field.addEventListener('keydown', ev => {
			if (ev.key === 'Escape') { field.value = ''; mode = 'all'; filter(); }
		});
		filter();
		finder.hidden = false;
	}

	// These previews stay in this tab. Only the actual form submits a change.
	const blink = page.querySelector('#blink'), sample = page.querySelector('.uf-tempo');
	if (blink && sample) {
		for (const option of blink.options) option.label = option.dataset.short;
		function pace() {
			sample.querySelector('i').classList.toggle('fast', blink.value === 'fast');
			sample.querySelector('small').textContent = blink.selectedOptions[0].textContent;
		}
		blink.addEventListener('change', pace);
		pace();
		sample.hidden = false;
	}
	const trial = page.querySelector('.uf-trial');
	if (trial) {
		const strip = trial.querySelector('.uf-lamps');
		const selects = [...trial.closest('form').querySelectorAll('select[name^=lamp]')];
		function pattern() {
			const names = selects.map((select, i) => {
				strip.children[i].className = ({ 0: 'off', 1: 'on', 2: 'blink', 3: 'blink fast' })[select.value] ?? 'own';
				return select.labels[0].textContent + ' · ' + select.selectedOptions[0].textContent;
			});
			strip.title = names.join(', ');
			strip.setAttribute('aria-label', strip.title);
		}
		for (const select of selects) select.addEventListener('change', pattern);
		pattern();
		trial.hidden = false;
	}

	// A touch or an arrow key selects a day. Keep the same date selected
	// across the five-second refresh, even when the month changes.
	let picked;
	function daily() {
		const panel = page.querySelector('.uf-daily');
		if (!panel) return;
		const svg = panel.querySelector('svg'), days = [...svg.querySelectorAll('g')];
		const output = panel.querySelector('output');
		const index = days.findIndex(g => g.textContent.startsWith(picked + ' '));
		const last = days.length - 1;
		function show(n) {
			const point = days[Math.max(0, Math.min(last, n))];
			if (!point) return;
			for (const day of days) day.classList.toggle('uf-picked', day === point);
			output.textContent = point.textContent;
			picked = point.textContent.split(' ')[0];
			svg.setAttribute('aria-valuenow', days.indexOf(point) + 1);
			svg.setAttribute('aria-valuetext', point.textContent);
		}
		const at = ev => {
			const box = svg.getBoundingClientRect();
			show(Math.floor((ev.clientX - box.left) * days.length / box.width));
		};
		svg.setAttribute('role', 'slider');
		svg.setAttribute('aria-valuemin', 1);
		svg.setAttribute('aria-valuemax', days.length);
		svg.setAttribute('tabindex', 0);
		svg.addEventListener('pointerdown', at);
		svg.addEventListener('pointermove', at);
		svg.addEventListener('keydown', ev => {
			const i = +svg.getAttribute('aria-valuenow') - 1;
			const next = { Home: 0, End: last, ArrowLeft: i - 1, ArrowDown: i - 1, ArrowRight: i + 1, ArrowUp: i + 1 }[ev.key];
			if (typeof next !== 'number') return;
			ev.preventDefault();
			show(next);
		});
		show(index < 0 ? last : index);
	}
	daily();

	// Leave a part alone while its owner is using it.
	const inUse = part => part.contains(document.activeElement) || part.querySelector('input:checked');
	const live = new Set(document.querySelectorAll('[data-live][id]'));
	let busy = false, refreshing = false, seen = null, skipped = 0;
	// A page that shows only the summary is fetched again only when that
	// changes. The router answers this question without starting a program. With
	// no answer, as after the session ends, the page itself is fetched.
	const summary = 'summary' in page.dataset ? L.require('rpc').then(rpc =>
		rpc.declare({ object: 'uf-panel', method: 'summary', reject: true })) : null;
	const ask = async () => {
		try { return JSON.stringify(await (await summary)()); } catch (e) { return null; }
	};
	// A page with times on it is also fetched after so many questions.
	const most = +page.dataset.summary || Infinity;
	// A second press must not send an order again while the first one runs. A
	// download leaves the page where it is, and so does the browser's stop button.
	let sent = false, release;
	document.addEventListener('submit', ev => {
		if (ev.defaultPrevented) return;
		if (sent) { ev.preventDefault(); return; }
		const file = 'file' in ev.target.dataset;
		sent = true;
		if (!file) busy = true;
		release = setTimeout(() => { sent = false; if (!file) busy = false; }, file ? 3000 : 30000);
	});
	// Back to this page as it was left.
	window.addEventListener('pageshow', ev => {
		if (!ev.persisted) return;
		clearTimeout(release);
		busy = sent = false;
	});

	// A form can be sent while a refresh is still waiting for an answer.
	const paused = () => busy || document.hidden;
	const indicator = page.dataset.stale && document.getElementById('uf-state');
	function stale() {
		if (!indicator || paused()) return;
		// Keep the last samples for comparison. Retry even if the summary
		// did not change, so a successful response restores the indicator.
		seen = null;
		indicator.className = 'uf-pill busy';
		indicator.textContent = page.dataset.stale;
	}
	async function refresh() {
		if (refreshing || paused()) return;
		refreshing = true;
		try {
			const now = summary ? await ask() : null;
			if (paused()) return;
			if (now !== null && now === seen && ++skipped < most) return;
			skipped = 0;
			const reply = await fetch(url, { credentials: 'same-origin', cache: 'no-store', signal: globalThis.AbortSignal?.timeout?.(30000) });
			if (paused()) return;
			if (reply.status === 403) { location.assign(url); return; }
			if (!reply.ok) return stale();
			const body = await reply.text();
			if (paused()) return;
			const next = new DOMParser().parseFromString(body, 'text/html');
			if (indicator && !next.getElementById(indicator.id)) return stale();
			let all = true;
			live.forEach(part => {
				const fresh = next.getElementById(part.id);
				if (!fresh || inUse(part)) { all = false; return; }
				part.className = fresh.className;
				if (part.innerHTML !== fresh.innerHTML) {
					part.innerHTML = fresh.innerHTML;
					if (part.id === 'uf-data') daily();
					if (tabFor.has(part)) nameTab(tabFor.get(part), part);
				}
				// A guest timer may outlast Wi-Fi startup.
				if (!('live' in fresh.dataset)) live.delete(part);
				else part.dataset.live = fresh.dataset.live;
			});
			schedule();
			seen = all ? now : null;
		} catch (e) { stale(); }
		finally { refreshing = false; }
	}
	// A numeric data-live asks for a slower check. Use a single timer even
	// when several labels on a page have to change together.
	let timer, seconds = 0;
	function schedule() {
		const next = live.size ? Math.min(...Array.from(live, part => Math.max(5, +part.dataset.live || 5))) : 0;
		if (next === seconds) return;
		if (seconds) clearInterval(timer);
		seconds = next;
		if (seconds) timer = setInterval(refresh, seconds * 1000);
	}
	schedule();
	document.addEventListener('visibilitychange', () => {
		if (!document.hidden && seconds > 5) refresh();
	});

	// The speed is the difference of two sums. Nothing is asked while the page
	// is not in view, and the router keeps no list.
	const tiles = page.querySelectorAll('[data-traffic] > div');
	if (tiles.length !== 4) return;
	const decimal = document.documentElement.lang === 'pt-BR' ? ',' : '.';
	const scale = (value, units, step) => {
		let i = 0;
		while (value >= step && i < units.length - 1) { value /= step; i++; }
		return value.toFixed((i || value < 1) && value < 100 && !Number.isInteger(value) ? 1 : 0).replace('.', decimal) + ' ' + units[i];
	};
	// A counter of 32 bits starts again after 4 GB. After any other step back
	// the difference says nothing.
	const more = (now, old) => now >= old ? now - old : old < 2 ** 32 && old - now > 2 ** 31 ? now - old + 2 ** 32 : null;
	const speed = bits => scale(bits, [ 'bit/s', 'kbit/s', 'Mbit/s', 'Gbit/s' ], 1000);
	const plot = page.querySelector('.uf-plot'), graph = plot.querySelector('.uf-graph');
	const message = plot.firstElementChild, waiting = message.textContent;
	const lines = graph.querySelectorAll('path'), axis = graph.querySelector('.uf-axis');
	const cursor = graph.querySelector('.uf-cursor'), readout = cursor.firstElementChild.children;
	const samples = [];
	let selected = null;
	// Follow one measured sample as it moves left. There are no estimates
	// between readings and no points before the tab was opened.
	function inspect(sample) {
		const last = samples[samples.length - 1];
		if (!last) return;
		selected = sample;
		cursor.hidden = !selected;
		const point = selected ?? last;
		const age = Math.round(last.time - point.time);
		const when = age ? '−' + age + ' s' : graph.querySelector('.uf-time').lastElementChild.textContent;
		const values = point.rates.map((rate, i) => (i ? 'TX' : 'RX') + ' ' + speed(rate));
		graph.setAttribute('aria-valuenow', samples.indexOf(point));
		graph.setAttribute('aria-valuetext', [when, ...values].join(', '));
		if (!selected) return;
		cursor.style.left = (100 * (1 - age / 60)) + '%';
		cursor.classList.toggle('uf-left', age < 30);
		[when, ...values].forEach((text, i) => { readout[i].textContent = text; });
	}
	function pointAt(ev) {
		if (samples.length < 2) return;
		const box = graph.getBoundingClientRect();
		const time = samples[samples.length - 1].time - 60 * (1 - (ev.clientX - box.left) / box.width);
		if (time < samples[0].time - 1) return inspect(null);
		inspect(samples.reduce((a, b) => Math.abs(a.time - time) < Math.abs(b.time - time) ? a : b));
	}
	graph.addEventListener('pointermove', pointAt);
	graph.addEventListener('pointerdown', pointAt);
	graph.addEventListener('pointerleave', ev => { if (ev.pointerType === 'mouse') inspect(null); });
	graph.addEventListener('blur', () => inspect(null));
	graph.addEventListener('keydown', ev => {
		const last = samples.length - 1, i = selected ? samples.indexOf(selected) : last;
		const next = { Home: 0, End: last, ArrowLeft: i - 1, ArrowDown: i - 1, ArrowRight: i + 1, ArrowUp: i + 1 }[ev.key];
		if (ev.key === 'Escape') inspect(null);
		if (typeof next !== 'number') return;
		ev.preventDefault();
		inspect(samples[Math.max(0, Math.min(last, next))]);
	});
	let old = null, asking = false;
	plot.hidden = false;
	for (const tile of tiles) tile.hidden = false;

	// Share the time and speed scales. Only draw the part of the last minute
	// actually observed in this tab. A restarted counter cannot bridge a gap.
	function clearPlot(failed) {
		old = null;
		selected = null;
		samples.length = 0;
		graph.hidden = true;
		message.textContent = failed ? message.dataset.failed : waiting;
		message.hidden = false;
		for (let i = 0; i < (failed ? 4 : 2); i++) tiles[i].lastElementChild.textContent = '–';
	}
	function draw(time, rates) {
		samples.push({ time, rates });
		while (samples[0].time < time - 60) samples.shift();
		if (samples.length < 2) return;
		const peak = Math.max(2, ...samples.map(s => Math.max(...s.rates)));
		const unit = 10 ** Math.floor(Math.log10(peak));
		const top = [ 1, 2, 5, 10 ].find(n => n * unit >= peak) * unit;
		axis.children[0].textContent = speed(top);
		axis.children[1].textContent = speed(top / 2);
		const x = s => Math.round(10 * (60 + s.time - time));
		for (let i = 0; i < 2; i++) {
			const d = 'M' + samples.map(s => x(s) + ',' + (120 - 120 * s.rates[i] / top).toFixed(2)).join(' L');
			lines[i + 1].setAttribute('d', d);
			if (!i) lines[0].setAttribute('d', d + ' V120 H' + x(samples[0]) + ' Z');
		}
		message.hidden = true;
		graph.hidden = false;
		graph.setAttribute('aria-valuemax', samples.length - 1);
		inspect(samples.includes(selected) ? selected : null);
	}
	async function measure(traffic) {
		if (asking || paused()) return;
		asking = true;
		try {
			const now = await traffic();
			if (paused()) { clearPlot(false); return; }
			if (!now || ![now.rx, now.tx, now.time].every(n => Number.isFinite(n) && n >= 0)) throw Error();
			const time = old ? now.time - old.time : 0;
			if (!old || time < 0 || time > 9) clearPlot(false);
			else if (time >= 1) {
				const rates = [ 'rx', 'tx' ].map(way => {
					const bytes = more(now[way], old[way]);
					return bytes === null ? null : bytes * 8 / time;
				});
				if (rates.includes(null)) clearPlot(false);
				else draw(now.time, rates);
				rates.forEach((rate, i) => {
					tiles[i].lastElementChild.textContent = rate === null ? '–' : speed(rate);
				});
			}
			[ 'rx', 'tx' ].forEach((way, i) => {
				tiles[i + 2].lastElementChild.textContent = scale(now[way], [ 'B', 'kB', 'MB', 'GB', 'TB' ], 1000);
			});
			if (!old || time >= 1) old = now.time > 0 ? now : null;
		} catch (e) {
			clearPlot(!paused());
		}
		finally { asking = false; }
	}
	document.addEventListener('visibilitychange', () => {
		if (document.hidden) clearPlot(false);
	});
	L.require('rpc').then(rpc => {
		const traffic = rpc.declare({ object: 'uf-panel', method: 'traffic', reject: true });
		measure(traffic);
		setInterval(() => measure(traffic), 3000);
	});
})();
