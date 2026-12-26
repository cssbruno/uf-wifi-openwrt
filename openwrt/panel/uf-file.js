// SPDX-License-Identifier: GPL-2.0-only
'use strict';
// Put a chosen settings file in the text field. Without this script the owner pastes it.
(function() {
	const pick = document.getElementById('pick'), text = document.getElementById('file');
	document.getElementById('uf-pick').hidden = false;
	pick.addEventListener('change', async () => {
		const file = pick.files[0];
		text.value = file && file.size <= 32768 ? await file.text() : '';
		text.setCustomValidity(file && file.size > 32768 ? _('This file is too large.') : '');
	});
	text.addEventListener('input', () => text.setCustomValidity(''));
})();
