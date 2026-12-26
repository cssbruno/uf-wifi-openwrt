'use strict';
// SPDX-License-Identifier: GPL-2.0-only
// The Wi-Fi page: the picture to join, a copy, the printed card and a password
// from the browser's own random numbers. The page also works without this.
(function() {
	document.querySelectorAll('[data-code]').forEach(place => L.require('uqr').then(uqr => {
		const picture = new DOMParser().parseFromString(uqr.renderSVG(place.dataset.code, { ecc: 'M', border: 4, pixelSize: 4 }), 'image/svg+xml').documentElement;
		picture.setAttribute('viewBox', '0 0 ' + picture.getAttribute('width') + ' ' + picture.getAttribute('height'));
		picture.setAttribute('role', 'img');
		picture.setAttribute('aria-label', _('QR code to join this network'));
		place.replaceChildren(document.importNode(picture, true));
		place.hidden = false;
	}));

	document.querySelectorAll('[data-print]').forEach(button => {
		button.hidden = false;
		button.addEventListener('click', () => print());
	});

	document.querySelectorAll('[data-copy]').forEach(button => {
		const word = document.getElementById(button.dataset.copy);
		const label = button.textContent;
		let reset;
		button.hidden = false;
		button.addEventListener('click', async () => {
			let done = true;
			try { await navigator.clipboard.writeText(word.textContent); }
			catch (e) {
				getSelection().selectAllChildren(word);
				done = document.execCommand('copy');
			}
			button.textContent = done ? _('Copied') : _('Select it and copy');
			clearTimeout(reset);
			reset = setTimeout(() => { button.textContent = label; }, 3000);
		});
	});

	// The same kind of password as strong() in ufwifi.uc.
	const letters = 'abcdefghjkmnpqrstuvwxyz23456789';
	function strong() {
		let out = '';
		while (out.length < 19) {
			const byte = crypto.getRandomValues(new Uint8Array(1))[0];
			if (byte >= 248) continue;
			out += letters[byte % 31];
			if (out.length < 19 && out.length % 5 === 4) out += '-';
		}
		return out;
	}
	document.querySelectorAll('[data-suggest]').forEach(button => button.addEventListener('click', ev => {
		const field = document.getElementById(button.dataset.suggest), eye = field.nextElementSibling;
		ev.preventDefault();
		field.value = strong();
		// To write it down before it is saved.
		if (field.type === 'password') eye.click();
		field.focus();
	}));
})();
