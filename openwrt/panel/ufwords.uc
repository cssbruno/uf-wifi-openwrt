// SPDX-License-Identifier: GPL-2.0-only
// The texts of the panel are in English in the sources, and LuCI gives its
// pages "_" and "N_" with the language that the owner chose. Here are the ways
// for whoever works without a page: the laser's service, rpcd and the tests.
const place = '/usr/lib/lua/luci/i18n';
const plain = (text) => text;
const counted = (n, one, many) => n == 1 ? one : many;

// Without LuCI around everything stays in English.
global._ ??= plain;
global.N_ ??= counted;

// rpcd answers pages in any language, so each question brings its own.
function speak(lang) {
    if (lang !== 'pt-br') {
        global._ = plain;
        global.N_ = counted;
        return;
    }
    const core = require('luci.core');
    core.load_catalog(lang, place);
    core.change_catalog(lang);
    global._ = (text) => core.translate(text) ?? text;
    global.N_ = (n, one, many) => core.ntranslate(n, one, many) ?? (n == 1 ? one : many);
}

// A text that waits for its reader, with its values. The laser's service
// writes some of them down before a page in another language shows them.
const say = (...text) => text;
const read = (text) => type(text) == 'array' ? sprintf(_(text[0]), ...slice(text, 1)) : text;
const english = (text) => type(text) == 'array' ? sprintf(...text) : text;

// Such a text back from a file.
function kept(file) {
    let text = null;
    file = trim(file ?? '');
    try { text = json(file); } catch (e) { }
    return type(text) == 'array' && type(text[0]) == 'string' ? read(text) : file;
}

return { speak, say, read, english, kept };
