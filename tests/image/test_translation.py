# SPDX-License-Identifier: GPL-2.0-only
"""Every text of the fiber image's panel has its translation, and none is left out."""
import json
from pathlib import Path
import re
import struct
import sys
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from common import OPENWRT

import fiber_bank
import panel
import router
import translation
import wan

QUOTED = r"'((?:[^'\\\n]|\\.)*)'"
# Texts that reach the translation from a table, or that were translated before.
TABLES = {'title', 'more', 'text[0]', 'seen.types[key][0]'}
# Only for the pages of other images, or not for a page.
UNUSED = {'ufipoe.uc': ('function start(', 'return {\n'), 'ufgpon.uc': ('function configure_vlans(', 'function apply('),
          'ufconn.uc': ('function report_file()', None)}
# Names, and technical words that are the same in both languages.
NAMES = re.compile(r'(Wi-Fi|PPPoE|DHCP|TCP|UDP|VLAN|GPON|OMCI|GEM|MAC|OLT|WAN|T-CONT|Alloc-ID|MIB|RX|TX|O5|O|UF-WIFI|IPv4|Internet|Cloudflare|'
                   r'Google|Quad9|OpenWrt|LuCI|[·0-9/.,: ()-])*')
# Units, keys, formats, the code that a phone reads, and commands. The last line is about services that this image lists on no page.
ALLOWED = {'POST', ':scope ul a, :scope > li > a:not(.menu)', 'ArrowDown', 'ArrowUp', 'Home', 'End', 'Enter', 'Escape', 'NFD', 'GB', 'MB', 'TB', '%.2f TB',
           'Gbit/s', 'Mbit/s', 'uf-eye ic i-eye', 'UF-WIFI settings 1', 'uf-settings get all 2>/dev/null', 'uf-settings get slid-raw',
           'uf-settings get lan',
           'GET / HTTP/1.1rnHost:', 'WIFI:T:', 'SAE', 'WPA', 'H:true;',
           'UF_FROM', 'REMOTE_ADDR', 'IPv6', 'WPA3', 'WPA2 / WPA3', 'AdGuard', 'TFTP', 'UPnP', 'nft list counters 2>/dev/null',
           'sysauth_https=; Max-Age=0; Secure; HttpOnly; SameSite=Strict; Path=',
           '(Mbit/s)', '%.1f Mbit/s', 'example.com', 'myhome.example.com', 'DuckDNS', 'Dynu', 'No-IP', 'VPN', 'RW…', '[Interface]&#10;PrivateKey = …',
           'ABCDEFGHIJKLMNOPQRSTUVWXYZ234567', 'untrusted comment: UF-WIFIn',
           'Available', 'Has IPv4', 'IPv4 from the previous session', 'IPv4 without link', 'Untagged · pon0'}
HEADERS = ('Content-', 'X-', 'Cache-', 'Referrer-', 'Set-Cookie')


def plain(text):
    return re.sub(r'\\(.)', r'\1', text)


def pages():
    """The panel's files as the image holds them. The comments are gone."""
    out = {}
    for path, (_, body) in fiber_bank.overlay().items():
        if path.startswith(('usr/share/ucode/', 'usr/share/rpcd/ucode/', panel.WWW)) and not path.endswith('.css') and path != translation.SCRIPT:
            text = re.sub(r'\{#.*?#\}', '', body.decode(), flags=re.S)
            text = re.sub(r'(?m)^\s*//.*$|(?<=[;,{)]) *\t*// .*$', '', text)
            out[path] = text
    return out


def tables(files):
    """Texts that the sources keep in English until a page shows them."""
    menu = json.loads((OPENWRT/'panel/menu.json').read_text())
    header, script = files[panel.HEADER], files[panel.WWW+'resources/uf-menu.js']
    seen = files[panel.LUCI+'ufseen.uc']
    start = script.index('const words = {')
    words = script[start:script.index('};', start)]
    titles = header[header.index('const title ='):header.index("}[ctx.request_path")]
    return [*(entry['title'] for entry in menu.values() if 'title' in entry), *re.findall(": '([^']+)'", words),
            *re.findall(": '([^']+)'", titles), *re.findall(r"\b[a-z]: \[ '([^']+)'", seen[seen.index('const types = {'):])]


def used(files):
    out = {(plain(text), None) for body in files.values() for text in re.findall(r'(?<![\w.$])(?:_|say)\('+QUOTED, body)}
    out |= {(plain(one), plain(many)) for body in files.values() for one, many in re.findall(r'\bN_\([^,\']+, '+QUOTED+', '+QUOTED+r'\)', body)}
    return out | {(text, None) for text in tables(files)}


def values(text):
    """The values of a text by their position: [(number, conversion)]."""
    found = re.findall(r'%(?:(\d+)\$)?[-0-9.]*([a-zA-Z%])', text)
    return sorted((int(at or i), kind) for i, (at, kind) in enumerate(((at, kind) for at, kind in found if kind != '%'), 1))


class Texts(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.files = pages()
        cls.header, *cls.entries = translation.own()

    def test_every_text_has_a_translation(self):
        # Those with the name of a file stand in for a translation of LuCI.
        entries = [entry for entry in self.entries if not entry['refs']]
        known = {(entry['msgid'], entry.get('msgid_plural')) for entry in entries}
        self.assertEqual(len(known), len(entries), 'A text is there twice')
        self.assertEqual(sorted(used(self.files) - known), [], 'Missing in panel/pt_BR.po')
        self.assertEqual(sorted(known - used(self.files)), [], 'Left over in panel/pt_BR.po')

    def test_only_texts_that_the_scan_sees(self):
        """A text put together at run time would never be found in the catalogue."""
        for path, body in self.files.items():
            for word in re.findall(r"(?<![\w.$])_\(([^'][^()]*)\)", body):
                self.assertIn(word, TABLES, path)

    def test_translations_fit(self):
        for entry in self.entries:
            pairs = [(entry['msgid'], entry['msgstr'])] if 'msgstr' in entry else \
                [(entry['msgid'], entry['msgstr[0]']), (entry['msgid_plural'], entry['msgstr[1]'])]
            for text, other in pairs:
                with self.subTest(text):
                    self.assertTrue(other.strip())
                    self.assertEqual(values(text), values(other))
                    self.assertEqual(sorted(re.findall('<[^>]*>', text)), sorted(re.findall('<[^>]*>', other)))
                    # They stand in attributes and in a style sheet between double quotes.
                    if '<' not in text and '"' not in text:
                        self.assertNotRegex(other, r'["<>\\]')
                    self.assertEqual(text[-1] in '.!?', other[-1] in '.!?')
                    self.assertEqual((text[0] == ' ', text[-1] == ' '), (other[0] == ' ', other[-1] == ' '))

    def test_no_text_outside_the_translation(self):
        left = []
        for path, body in self.files.items():
            name = path.rpartition('/')[2]
            if name in UNUSED:
                start, end = UNUSED[name]
                at = body.index(start)
                body = body[:at] + (body[body.index(end, at):] if end else '')
            for start in ('const words = {', 'const title =', 'const types = {', 'const attributes = {'):
                if start in body and name in ('uf-menu.js', 'header.ut', 'ufseen.uc', 'ufconn.uc'):
                    at = body.index(start)
                    body = body[:at]+body[body.index('}', at):]
            code = body
            if name.endswith('.ut'):
                code = '\n'.join(re.findall(r'\{%.*?%\}|\{\{.*?\}\}', body, re.S))
                page = re.sub(r'<(script|style)\b.*?</\1>', '', re.sub(r'\{%.*?%\}|\{\{.*?\}\}', '\0', body, flags=re.S), flags=re.S)
                left += [(name, text) for text in re.findall(r'\b(?:placeholder|title|aria-label|alt|data-sure)="([^"]*)"', page)]
                left += [(name, text) for text in re.sub(r'<[^>]*>', '\0', page).split('\0')]
            code = re.sub(r'(?<![\w.$])(?:_|say)\('+QUOTED, '', re.sub(r'\bN_\(.*?\)', '', code))
            code = re.sub(r"(?<=[=(,:] )/(?![/*])(?:[^/\\\n]|\\.)+/|(?<=[(])/(?![/*])(?:[^/\\\n]|\\.)+/", '', code)
            left += [(name, plain(text)) for text in re.findall(QUOTED, code) if re.search(r'(^|[ ·])[A-Z]|[a-z] [a-z]+ [a-z]', text)]
        left = sorted({(name, text.strip()) for name, text in left if re.search('[A-Za-z]{2}', text) and
                       not NAMES.fullmatch(text.strip()) and text.strip() not in ALLOWED and not text.startswith(HEADERS)})
        self.assertEqual(left, [])


if __name__ == '__main__':
    unittest.main(verbosity=2)
