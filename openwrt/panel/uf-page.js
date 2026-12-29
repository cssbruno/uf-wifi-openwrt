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
		bar.append(...tabs);
		bar.addEventListener('keydown', ev => {
			const step = { ArrowRight: 1, ArrowLeft: -1 }[ev.key], next = tabs[(tabs.indexOf(ev.target) + step + tabs.length) % tabs.length];
			if (step) { next.click(); next.focus(); }
		});
		parts[0].before(bar);
		open(parts.find(part => 'open' in part.dataset) ?? named() ?? parts[0]);
		window.addEventListener('hashchange', () => { if (named()) open(named()); });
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
	const scale = (value, units, step) => {
		let i = 0;
		while (value >= step && i < units.length - 1) { value /= step; i++; }
		return value.toFixed(i && value < 100 ? 1 : 0) + ' ' + units[i];
	};
	// A counter of 32 bits starts again after 4 GB. After any other step back
	// the difference says nothing.
	const more = (now, old) => now >= old ? now - old : old < 2 ** 32 && old - now > 2 ** 31 ? now - old + 2 ** 32 : null;
	let old = null, asking = false;
	async function measure(traffic) {
		if (asking) return;
		if (paused()) { old = null; return; }
		asking = true;
		try {
			const now = await traffic();
			if (paused()) { old = null; return; }
			if (!now || ![now.rx, now.tx, now.time].every(Number.isFinite)) throw Error();
			const time = old ? now.time - old.time : 0;
			// Two successful replies may be on opposite sides of a restart.
			if (!old || time < 0) {
				tiles[0].lastElementChild.textContent = tiles[1].lastElementChild.textContent = '–';
			}
			if (time >= 1) [ 'rx', 'tx' ].forEach((way, i) => {
				const bytes = more(now[way], old[way]);
				tiles[i].hidden = false;
				tiles[i].lastElementChild.textContent = bytes === null ? '–' : scale(bytes * 8 / time, [ 'bit/s', 'kbit/s', 'Mbit/s', 'Gbit/s' ], 1000);
			});
			[ 'rx', 'tx' ].forEach((way, i) => {
				tiles[i + 2].lastElementChild.textContent = scale(now[way], [ 'B', 'kB', 'MB', 'GB', 'TB' ], 1000);
			});
			if (!old || time < 0 || time >= 1) old = now.time > 0 ? now : null;
		} catch (e) {
			old = null;
			if (!paused()) for (const tile of tiles) tile.lastElementChild.textContent = '–';
		}
		finally { asking = false; }
	}
	L.require('rpc').then(rpc => {
		const traffic = rpc.declare({ object: 'uf-panel', method: 'traffic', reject: true });
		measure(traffic);
		setInterval(() => measure(traffic), 3000);
	});
})();
