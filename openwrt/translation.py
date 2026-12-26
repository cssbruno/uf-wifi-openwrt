# SPDX-License-Identifier: GPL-2.0-only
"""The languages of the panel, from texts to the two files that the image holds.

The texts are in English in the sources, and that is the default. The panel's own
ones are in panel/pt_BR.po. Those of LuCI's standard pages come from the pinned
source of LuCI, only the ones that a page of this image can show. One catalogue
is for the router's programs, in LuCI's binary format. The other one is a script
that the browser keeps, so no program runs for it.
"""
import functools
import hashlib
import json
from pathlib import Path
import re
import struct

from verify import check

HERE = Path(__file__).resolve().parent
LUCI = HERE.parent/'work/openwrt/feeds/luci/modules/luci-base/po'
# The name in the menu's settings, the name in LuCI, and the digest of the official texts.
LANGUAGE, CODE = 'pt_BR', 'pt-br'
DIGEST = 'd72314a7b791b2890ec7b07f59f182e1ed7d97e7488786d915ce029e07183532'
SOURCE = LUCI/LANGUAGE/'base.po'
OWN = HERE/'panel'/f'{LANGUAGE}.po'
CATALOGUE = f'usr/lib/lua/luci/i18n/uf.{CODE}.lmo'
SCRIPT = f'www/luci-static/resources/uf-{CODE}.js'


def parse(text):
    """The entries of a .po file: context, text, plural text, translations and places."""
    entries = []
    for block in re.split(r'\n\s*\n', text):
        entry, at = {'refs': []}, None
        for line in block.splitlines():
            if line.startswith('#:'):
                entry['refs'] += line[2:].split()
            elif line.startswith('#') or not line.strip():
                continue
            else:
                word, value = re.fullmatch(r'([a-z_]+(?:\[\d\])?)?\s*(".*")\s*', line).groups()
                at = word or at
                entry.setdefault(at, []).append(json.loads(value))
        if 'msgid' in entry:
            entries.append({k: parts if k == 'refs' else ''.join(parts) for k, parts in entry.items()})
    return entries


def tight(text):
    """LuCI looks a text up without regard to the space around and between words."""
    return re.sub(r'[ \t\r\n]+', ' ', text).strip(' ')


def digest(text):
    """The hash of LuCI's catalogues, "SuperFastHash" by Paul Hsieh."""
    data = text.encode()
    word, mask = lambda at: data[at] | data[at+1] << 8, 0xffffffff
    small = lambda at: data[at] - 256 if data[at] > 127 else data[at]
    value, whole = len(data), len(data) & ~3
    if not data:
        return 0
    for at in range(0, whole, 4):
        value = value + word(at) & mask
        value = (value << 16 ^ (word(at+2) << 11 ^ value)) & mask
        value = value + (value >> 11) & mask
    left = len(data) - whole
    if left == 3:
        value = value + word(whole) & mask
        value = (value ^ value << 16) & mask
        value = (value ^ small(whole+2) << 18) & mask
        value = value + (value >> 11) & mask
    elif left == 2:
        value = value + word(whole) & mask
        value = (value ^ value << 11) & mask
        value = value + (value >> 17) & mask
    elif left == 1:
        value = value + small(whole) & mask
        value = (value ^ value << 10) & mask
        value = value + (value >> 1) & mask
    for shift, left in ((3, 1), (5, 0), (4, 1), (17, 0), (25, 1), (6, 0)):
        value = (value ^ value << shift) & mask if left else value + (value >> shift) & mask
    return value


def words(entries):
    """What the catalogues hold: {hash: (number of the last form, translation)}."""
    out, names = {}, {}
    for entry in entries:
        if not entry['msgid']:
            continue
        name = tight(entry['msgid'])
        if 'msgctxt' in entry:
            name = tight(entry['msgctxt'])+'\1'+name
        forms = [(name, 0, entry.get('msgstr', ''))]
        if 'msgid_plural' in entry:
            forms = [(f'{name}\2{i}', 1, entry.get(f'msgstr[{i}]', '')) for i in (0, 1)]
        for name, number, text in forms:
            key = digest(name)
            check(names.setdefault(key, name) == name, 'Two texts with one hash')
            if text and text != entry['msgid']:
                out[key] = number, text
    return out


def pack(found, rule):
    """LuCI's binary catalogue: the translations, then a sorted index of them."""
    found = {0: (-1, rule), **found}
    body, index = bytearray(), bytearray()
    for key, (number, text) in sorted(found.items()):
        data = text.encode()
        index += struct.pack('>4I', key, number + 1, len(body), len(data))
        body += data+bytes(-len(data) % 4)
    return b''.join((body, index, struct.pack('>I', len(body))))


def place(ref):
    """Where the image has the file that a place in the .po file names."""
    path = re.sub(r':\d+$', '', ref).split('/', 2)[-1]
    for start, folder in (('htdocs/', 'www/'), ('ucode/', 'usr/share/ucode/luci/'), ('root/', '')):
        if path.startswith(start):
            return folder+path[len(start):]
    return ''


def official(shown):
    """LuCI's own entries for the files that 'shown' accepts, for the programs and for the scripts."""
    if not SOURCE.exists():
        return [], []		# Only tests work without the source, see required()
    body = SOURCE.read_bytes()
    check(hashlib.sha256(body).hexdigest() == DIGEST, 'The texts of LuCI differ from the pinned ones')
    found = [(entry, {path for path in map(place, entry['refs']) if shown(path)}) for entry in parse(body.decode())]
    return ([entry for entry, paths in found if any(not path.endswith('.js') for path in paths)],
            [entry for entry, paths in found if any(path.endswith('.js') for path in paths)])


def required():
    check(SOURCE.exists(), 'Missing the source of LuCI: '+str(SOURCE))


@functools.cache
def own():
    return parse(OWN.read_text())


def files(shown, scripts):
    """The two catalogues. 'scripts' has the texts of the own scripts and the menu, where a text of
    the own .po file between quotes is one that a browser needs. An own entry that names a file
    of LuCI is for its standard pages, in place of the official translation."""
    header, *mine = own()
    match = re.search(r'^Plural-Forms: (.+)$', header['msgstr'], re.M)
    if not match:
        raise ValueError('Missing Plural-Forms in catalogue')
    rule = match[1]
    programs, pages = official(shown)
    asked = [entry for entry in mine if entry['refs'] or any(quote+entry['msgid'].replace("'", "\\'")+quote in scripts for quote in '\'"')]
    table = {'00000000': rule, **{f'{key:08x}': text for key, (_, text) in sorted(words(pages+asked).items())}}
    return {CATALOGUE: pack(words(programs+mine), rule),
            SCRIPT: ('window.TR='+json.dumps(table, ensure_ascii=False, separators=(',', ':'))+';\n').encode()}


def marked(text):
    """A program that other images share, with its texts sent to the translation: every one
    between single quotes that the own .po file has. A word in small letters is a code of the
    program and not a text, and so is what something is compared with."""
    known = {entry['msgid'].replace("'", "\\'") for entry in own() if re.search('[A-Z ]', entry['msgid'])}

    def done(found):
        before, words = found.groups()
        return found[0] if before or words not in known else f"_('{words}')"
    return '\n'.join(line if line.lstrip().startswith('//') else
                     re.sub(r"(== |_\(|say\()?'((?:[^'\\]|\\.)*)'", done, line) for line in text.split('\n'))
