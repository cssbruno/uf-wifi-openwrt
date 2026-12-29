// SPDX-License-Identifier: GPL-2.0-only
'use strict';
// The Update page: send the file with a progress bar, then follow the work of
// the router until it restarts.
(function() {
	const fill = (bar, part) => {
		bar.title = part + '%';
		bar.firstElementChild.style.width = part + '%';
	};

	const form = document.getElementById('uf-image');
	if (form && typeof FormData === 'function' && typeof XMLHttpRequest === 'function') {
		const pick = document.getElementById('image'), sent = document.getElementById('uf-sent'), lost = document.getElementById('uf-lost');
		const button = form.querySelector('button');
		// The server ends a program after 25 seconds, so a slow connection could
		// never bring all of it at once.
		const step = 524288;
		// The order of the fields counts: the router reads the file as it comes.
		const put = (number, piece, seen) => new Promise((done, failed) => {
			const body = new FormData(), to = new XMLHttpRequest();
			body.append('sessionid', L.env.sessionid);
			body.append('filename', '/tmp/uf-update/part' + ('' + number).padStart(2, '0'));
			body.append('filemode', '0600');
			body.append('filedata', piece);
			to.upload.addEventListener('progress', now => seen(Math.min(now.loaded, piece.size)));
			to.addEventListener('error', failed);
			to.addEventListener('abort', failed);
			to.addEventListener('timeout', failed);
			to.addEventListener('load', () => {
				let size = -1;
				try { size = JSON.parse(to.responseText).size; } catch (e) { /* An answer without JSON is a refusal. */ }
				if (to.status === 200 && size === piece.size) done();
				else failed();
			});
			to.open('POST', '/cgi-bin/cgi-upload');
			to.timeout = 30000;
			to.send(body);
		});
		pick.addEventListener('change', () => {
			const size = pick.files[0]?.size;
			pick.setCustomValidity(size === 0 ? _('The file is incomplete or damaged. Copy it again and try once more.') :
				size > form.dataset.most ? _('This file is too large.') : '');
		});
		form.addEventListener('submit', async ev => {
			ev.preventDefault();
			const file = pick.files[0], bar = sent.firstElementChild, parts = Math.ceil(file.size / step);
			button.disabled = true;
			lost.hidden = true;
			sent.hidden = false;
			fill(bar, 0);
			for (let i = 0; i < parts; i++) {
				const piece = file.slice(i * step, (i + 1) * step);
				for (let left = 3; left;) {
					try {
						await put(i, piece, now => fill(bar, Math.floor((i * step + now) * 100 / file.size)));
						break;
					} catch (e) { left--; }
					if (!left) {
						button.disabled = false;
						sent.hidden = true;
						lost.hidden = false;
						return;
					}
				}
			}
			form.elements.parts.value = parts;
			form.submit();
		});
		document.getElementById('uf-upload-needed').hidden = true;
		button.disabled = false;
	}

	const work = document.getElementById('uf-writing');
	if (!work) return;
	const url = document.querySelector('.uf[data-page-url]').dataset.pageUrl;
	let silent = 0;
	const lost = document.getElementById('uf-status-lost');
	// A lost connection can happen at any block, even before verification.
	// Start the restart countdown only when the writer has confirmed readback.
	function leave() {
		work.hidden = true;
		const away = document.querySelector('[data-restart]');
		away.hidden = false;
		away.dispatchEvent(new Event('uf-away'));
	}
	async function look() {
		try {
			const reply = await fetch(url, { credentials: 'same-origin', cache: 'no-store', signal: globalThis.AbortSignal?.timeout?.(8000) });
			if (reply.status === 403) { location.assign(url); return; }
			if (!reply.ok) throw Error(String(reply.status));
			const next = new DOMParser().parseFromString(await reply.text(), 'text/html').getElementById('uf-writing');
			if (!next) { location.assign(url); return; }
			fill(work.querySelector('.cbi-progressbar'), parseInt(next.querySelector('.cbi-progressbar').title, 10));
			silent = 0;
			lost.hidden = true;
			if (next.dataset.state === 'done') { leave(); return; }
		} catch (e) {
			if (++silent >= 3) lost.hidden = false;
		}
		setTimeout(look, silent >= 3 ? 5000 : 2000);
	}
	if (work.dataset.state === 'done') leave();
	else setTimeout(look, 2000);
})();
