// SPDX-License-Identifier: GPL-2.0-only
'use strict';
// Put a chosen settings file in the text field. Without this script the owner pastes it.
(function() {
	const pick = document.getElementById('pick'), text = document.getElementById('file');
	let change = 0;
	document.getElementById('uf-pick').hidden = false;
	pick.addEventListener('change', async () => {
		const current = ++change, file = pick.files[0];
		text.value = '';
		text.setCustomValidity(file && file.size > 32768 ? _('This file is too large.') : '');
		if (!file || file.size > 32768) return;
		try {
			const body = await file.text();
			if (current === change) text.value = body;
		} catch {
			if (current === change) text.setCustomValidity(_('Choose a file or paste its contents.'));
		}
	});
	text.addEventListener('input', () => {
		change++;
		text.setCustomValidity('');
	});
})();
