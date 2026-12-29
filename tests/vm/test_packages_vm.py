#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Add programs to the real image on a virtual board, from a small signed server of our own.

It needs the package tool that openwrt/stack/build.sh made. Nothing is downloaded.
"""
import base64
import gzip
import html
import json
from pathlib import Path
import random
import re
import stat
import subprocess as sp
import sys
import time
from tempfile import TemporaryDirectory

from test_fiber_bank_vm import DATA, END, OPENWRT, Guest, board, contents, new_flash

FREE = END - DATA		# Flash for programs on this board, a third of the real one
TOOL = OPENWRT.parent/'work/openwrt/tree/staging_dir/host/bin/apk'
# The server makes a new certificate at each start.
trust = "cp /tmp/uf-luci/cert /etc/ssl/certs/test.crt"
working = "hello | grep -q 'hello world' && grep -q changed /tmp/hello"
# The start-up counts as finished, see uf-root.
good = '/usr/libexec/uf-root good'
FEED = 'www/feed/'
SERVICE = '''#!/bin/sh /etc/rc.common
START=99
USE_PROCD=1
start_service() {
	procd_open_instance
	procd_set_param command /bin/sh -c 'uci get hello.main.word > /tmp/hello; exec sleep 100000'
	procd_close_instance
}
service_triggers() {
	procd_add_reload_trigger hello
}
reload_service() {
	stop
	start
}
'''
INSTALL = '''#!/bin/sh
. /lib/functions.sh
export root="" pkgname="{}"
{}
'''
MENU = '{"admin/status/hello": {"title": "Hello", "order": 90, "action": {"type": "view", "path": "hello"}, "depends": {"acl": ["luci-app-hello"]}}}'
ACL = '{"luci-app-hello": {"description": "Hello", "read": {"uci": ["hello"]}, "write": {"uci": ["hello"]}}}'
PACKAGES = {
    'hello': (('libc', 'libhello', 'libubox20260213'), {
        'etc/config/hello': "config hello 'main'\n\toption word 'original'\n", 'etc/init.d/hello': SERVICE,
        'usr/bin/hello': '#!/bin/sh\ncat /lib/libhello\n'}),
    'libhello': ((), {'lib/libhello': 'hello world\n'}),
    'luci-app-hello': (('luci-base', 'hello'), {
        'usr/share/luci/menu.d/luci-app-hello.json': MENU, 'usr/share/rpcd/acl.d/luci-app-hello.json': ACL,
        'www/luci-static/resources/view/hello.js': "'use strict'; 'require view'; return view.extend({ render: () => 'hello' });\n"}),
    # What wget-ssl does: another program takes over the name that apk calls.
    'other-get': ((), {'usr/libexec/other-get': '#!/bin/sh\necho used > /tmp/other-get\nexit 1\n',
                       'lib/apk/packages/other-get.alternatives': '300:/usr/bin/wget:/usr/libexec/other-get\n'}),
    # A service of the old kind stays a child of the installer.
    'old-style': ((), {'etc/init.d/old-style': '#!/bin/sh /etc/rc.common\nSTART=99\nstart() {\n\tsleep 100000 </dev/null >/dev/null 2>&1 &\n}\n',
                       'etc/hotplug.d/iface/90-old-style': ': first\n'}),
    'module-user': (('kmod-tun',), {}),
    'wants-kernel': (('kernel=6.12.112~abc-r1',), {}),
    'replaces': ((), {'usr/bin/uf-ap': 'other\n'}),
    # Nothing can pack these. The first one is refused, the second one looks as if it could fit.
    'large': ((), {'usr/share/large': random.Random(1).randbytes(2 * FREE)}),
    'dense': ((), {'usr/share/dense': random.Random(2).randbytes(FREE)}),
    'medium': ((), {'usr/share/medium': random.Random(3).randbytes(FREE // 3)}),
}


def server(folder):
    """The packages with an index, signed by a key of this test."""
    def tool(*args):
        sp.run([TOOL, *map(str, args)], check=True, capture_output=True)
    key, public, out = folder/'key.pem', folder/'public.pem', folder/'feed'
    out.mkdir()
    sp.run(['openssl', 'ecparam', '-name', 'prime256v1', '-genkey', '-noout', '-out', key], check=True, capture_output=True)
    sp.run(['openssl', 'ec', '-in', key, '-pubout', '-out', public], check=True, capture_output=True)
    for name, (needs, files) in PACKAGES.items():
        root = folder/'root'/name
        root.mkdir(parents=True)
        files = dict(files)
        scripts = []
        if name in ('other-get', 'old-style'):
            files[f'lib/apk/packages/{name}.list'] = ''.join(f'/{path}\n' for path in files)
        for when, work in (('post-install', 'default_postinst'), ('pre-deinstall', 'default_prerm')):
            if name in ('hello', 'other-get', 'old-style') and (name != 'hello' or when == 'post-install'):
                script = folder/f'{name}.{when}'
                script.write_text(INSTALL.format(name, work))
                scripts += ['--script', f'{when}:{script}']
        if name == 'hello':
            files['lib/apk/packages/hello.list'] = ''.join(f'/{path}\n' for path in files)
            digest = sp.check_output(['sha256sum'], input=files['etc/config/hello'].encode()).split()[0].decode()
            files['lib/apk/packages/hello.conffiles_static'] = f'/etc/config/hello {digest}\n'
        for path, body in files.items():
            (root/path).parent.mkdir(parents=True, exist_ok=True)
            body = body if isinstance(body, bytes) else body.encode()
            (root/path).write_bytes(body)
            (root/path).chmod(0o755 if body.startswith(b'#!') else 0o644)
        tool('mkpkg', '--sign-key', key, '--files', root, *(arg for need in [f'name:{name}', 'version:1.0-r1', 'arch:mips_24kc',
             f'description:Test of {name} <b>', *([f'depends:{" ".join(needs)}'] if needs else [])] for arg in ('--info', need)),
             *scripts, '--output', out/f'{name}-1.0-r1.apk')
    kernel = folder/'root/kernel'
    kernel.mkdir()
    # The same names as in the image: nothing of it may be replaced by a newer one.
    for name, version in (('kernel', '6.12.112~abc-r1'), ('luci-base', '99.1-r1'), ('busybox', '99.1-r1')):
        tool('mkpkg', '--sign-key', key, '--files', kernel, '--info', f'name:{name}', '--info', f'version:{version}',
             '--info', 'arch:mips_24kc', '--info', f'description:Other {name}', '--output', out/f'{name}-{version}.apk')
    # A real one, as OpenWrt builds it.
    real, = (TOOL.parents[3]/'bin').rglob('dropbear-2*.apk')
    (out/real.name).write_bytes(real.read_bytes())
    tool('mkndx', '--sign-key', key, '--keys-dir', folder, '--allow-untrusted', '--output', out/'packages.adb', *sorted(out.glob('*.apk')))
    return public, out


def with_server(folder):
    public, out = server(folder)
    def files():
        regular = stat.S_IFREG | 0o644
        found = contents()
        found['etc/apk/keys/test.pem'] = regular, public.read_bytes(), None
        found['etc/apk/repositories.d/distfeeds.list'] = regular, b'https://192.168.58.1/feed/packages.adb\n', None
        for path in out.iterdir():
            found[FEED+path.name] = regular, path.read_bytes(), None
        return found
    return files


def scenes(folder):
    files, flash = with_server(folder), folder/'flash'
    initrd = board.archive(folder, files)
    new_flash(flash)
    say = lambda text: print(f'[packages] {text}', flush=True)
    page = '/admin/system/packages'
    listing = "grep '^[PVR]:' /lib/apk/db/installed | sort | sha256sum"

    def software(guest, action, **fields):
        """Press a button. Then wait for the work in the background and return what the page says about it."""
        token = re.search('name="token" value="([0-9a-f]+)"', guest.request(page)[1])[1]
        status, body = guest.request(page+'/apply', {'token': token, 'action': action, **fields})
        assert status == 200, (status, body)
        refused = re.search(r'role="status" class="alert-message error">([^<]*)<', body.split('id="uf-job"')[0])
        if refused:
            return html.unescape(refused[1])
        if action == 'search':
            return body
        # Filling the emulated chip with incompressible data takes much
        # longer than a normal install. Still require the final error.
        filling = action == 'install' and fields.get('name') == 'dense'
        return told(guest, timeout=300 if filling else 90)

    def told(guest, timeout=90):
        guest.until("! grep -q '\"busy\"' /tmp/uf-packages/state", timeout)
        job = guest.request(page)[1].split('id="uf-job"')[1].split('</div>')[0]
        return html.unescape(re.sub('<[^>]*>', '', job.partition('>')[2])).strip()

    guest = Guest(initrd, flash)
    try:
        guest.sign_in()
        installed = guest.ok(listing)
        assert guest.run('grep -q "^root:[$]6[$]" /etc/shadow')[0] == 0, 'root has no password'
        assert 'Get the list of programs first.' in software(guest, 'search', term='hello')
        # The certificate of this server is not from an authority.
        answer = software(guest, 'update')
        assert 'did not answer' in answer, answer
        say('a server that no authority vouches for is refused')
        guest.ok(trust)
        answer = software(guest, 'update')
        assert 'The list of programs is here' in answer, answer
        body = software(guest, 'search', term='hello')
        assert body.count('value="install"') == 3 and '<b>' not in body.split('id="uf-found"')[1], body
        assert 'Needs a kernel module' in software(guest, 'search', term='module-user')
        assert 'Nothing found' in software(guest, 'search', term='busybox') and 'Type one word' in software(guest, 'search', term="a'$(id)")
        say('list over HTTPS, search by name and description')

        for name, why in (('wants-kernel', 'kernel module'), ('replaces', 'It would replace a file of the router: /usr/bin/uf-ap'),
                          ('module-user', 'kernel module'), ('busybox', 'already a part of the router'), ('nothing', 'do not have it')):
            answer = software(guest, 'install', name=name)
            assert f'{name} was not installed.' in answer and why in answer, (name, answer)
        assert guest.ok(listing) == installed
        assert guest.ok('cat /etc/apk/world') == 'uf-wifi\n' and guest.run('uf-settings get packages')[1].strip() == ''
        assert 'not one of yours' in software(guest, 'remove', name='busybox') and 'Invalid' in software(guest, 'install', name='a;id')
        say('nothing that needs a kernel module or replaces a part of the router gets in, and nothing half done stays')

        answer = software(guest, 'install', name='luci-app-hello')
        assert 'luci-app-hello is installed.' in answer, answer
        assert guest.ok('hello') == 'hello world\n' and guest.ok('cat /tmp/hello') == 'original\n'
        guest.cookie = ''
        guest.sign_in()
        assert guest.request('/admin/status/hello')[0] == 200
        guest.change('hello', 'main', word='changed')
        guest.until("grep -q changed /tmp/hello", 20)
        guest.until("uf-settings get packages | ucode -e 'print(b64dec(trim(require(\"fs\").stdin.read(\"all\"))))' | gzip -dc | grep -q '/etc/config/hello'", 30)
        # init-root clears the boot counter after 60 seconds. Finish that write
        # and flush the preceding edits before comparing the whole flash.
        guest.until(good, 60)
        guest.ok('sync')
        generation = guest.ok('uf-settings status')
        before = flash.read_bytes()
        guest.ok('/usr/libexec/uf-packages store && sync')
        assert guest.ok('uf-settings status') == generation, 'Changed the settings generation without a change'
        assert flash.read_bytes() == before, 'Wrote the flash without a change'
        say('a program with a service, settings and a page of its own')

        # Settings that do not fit in a copy: the name is still in it, and the page says so.
        guest.ok("cp /etc/config/hello /tmp/before && (echo \"config hello 'main'\"; "
                 "echo \" option word '$(head -c 5000 /dev/urandom | hexdump -v -e '1/1 \"%02x\"')'\") > /etc/config/hello")
        assert guest.run('/usr/libexec/uf-packages store')[0] == 1
        assert 'are too long for a copy' in told(guest), told(guest)
        # Repeated comments fit in gzip, but their base64 in the JSON alone fills 256 KiB.
        # Batch the writes to the emulated flash. Check the fixture independently
        # so a short write cannot make this a test of the smaller archive.
        guest.ok("awk 'BEGIN { s=\"#test\\n\"; for (i=0; i<15; i++) s=s s; printf \"%s\",s }' > /tmp/repeated && "
                 "test $(wc -c < /tmp/repeated) -eq 196608 && "
                 "cat /tmp/before /tmp/repeated > /etc/config/hello && "
                 "test $(wc -c < /etc/config/hello) -gt 196608", 120)
        assert guest.run('/usr/libexec/uf-packages store', 90)[0] == 1
        assert 'are too long for a copy' in told(guest), told(guest)
        copy = json.loads(gzip.decompress(base64.b64decode(guest.ok('uf-settings get packages'))))
        assert copy == {'names': ['luci-app-hello'], 'files': {}}
        say('a copy larger than the restore limit keeps the package name and reports the omitted settings')
        guest.ok('cp /tmp/before /etc/config/hello; /usr/libexec/uf-packages store')
        assert told(guest).endswith('in the menu.'), told(guest)
        # A list that is missing for a moment does not hide the other ones.
        guest.ok("echo https://192.168.58.1/feed/none/packages.adb >> /etc/apk/repositories.d/distfeeds.list")
        answer = software(guest, 'update')
        assert 'The list of programs is here' in answer, answer
        assert 'value="install"' in software(guest, 'search', term='large')
        for name, why in ('large', 'of flash, and only '), ('dense', 'did not fit in the flash'):
            answer = software(guest, 'install', name=name)
            assert f'{name} was not installed.' in answer and why in answer, answer
            assert guest.ok('cat /etc/apk/world') == 'luci-app-hello\nuf-wifi\n' and guest.run('[ -e /etc/uf-packages/again ]')[0] == 1
            assert guest.run(f'[ -e /usr/share/{name} ]')[0] == 1 and guest.run(working)[0] == 0
        guest.ok('echo still > /root/note; grep -q still /root/note; rm /root/note')
        answer = software(guest, 'install', name='medium')
        assert 'medium is installed' in answer, answer
        answer = software(guest, 'remove', name='medium')
        assert 'medium is no longer' in answer, answer
        # Neither a program that replaces wget, nor its removal, keeps the next ones away.
        assert 'other-get is installed' in software(guest, 'install', name='other-get')
        assert guest.ok('readlink /usr/bin/wget') == '/usr/libexec/other-get\n'
        assert 'medium is installed' in software(guest, 'install', name='medium')
        assert 'no longer' in software(guest, 'remove', name='medium') and guest.run('[ -e /tmp/other-get ]')[0] == 1
        assert 'no longer' in software(guest, 'remove', name='other-get')
        assert guest.ok('readlink /usr/bin/wget') == '/bin/uclient-fetch\n'
        # Nor does a service that never lets go of what it was started with.
        assert 'old-style is installed' in software(guest, 'install', name='old-style')
        guest.ok('pidof sleep > /dev/null && [ -e /etc/hotplug.d/iface/90-old-style ]')
        assert guest.run("ls -l /proc/[0-9]*/fd 2>/dev/null | grep -E 'uf-packages/lock|uf-luci/order'")[0] == 1
        answer = software(guest, 'remove', name='old-style')
        assert 'no longer' in answer, answer
        say('a program that replaces wget and a service of the old kind are no obstacle')
        generation = guest.ok('uf-settings status')
        say('settings that are too long, a server without one of the lists and too little flash are told apart')
    finally:
        guest.close()

    # The power goes, and there is no internet: neither a clock nor a trusted server.
    guest = Guest(initrd, flash)
    try:
        guest.until(working, 30)
        guest.sign_in()
        assert guest.request('/admin/status/hello')[0] == 200
        body = guest.request(page)[1]
        assert '1.0-r1' in body and 'Comes back once' not in body and guest.run('[ -e /etc/uf-packages/again ]')[0] == 1
        guest.ok('/usr/libexec/uf-packages store')
        assert guest.ok('uf-settings status') == generation, 'A start-up wrote the settings store'
        guest.until(good, 60)
        say('after a power cut it works without the internet, with the settings of the owner')
    finally:
        guest.close()

    # An order over SSH counts like one of the page.
    guest = Guest(initrd, flash)
    try:
        guest.ok(trust)
        guest.ok('apk update >/dev/null; apk add medium >/dev/null', 60)
    finally:
        guest.close()
    guest = Guest(initrd, flash)
    try:
        guest.sign_in()
        assert 'medium' in guest.ok('cat /etc/uf-packages/wanted') and '<strong>medium</strong>' in guest.request(page)[1]
        assert 'no longer on the router' in software(guest, 'remove', name='medium')
        guest.ok(trust)
        guest.ok(': > /tmp/uf-clock')
        # The panel's password is the one of every other login.
        assert guest.access('password', current='lab-only', next='another-one', again='another-one')[0]
        assert guest.ok("grep '^root:' /etc/shadow").split(':')[1] == guest.ok('uci get rpcd.@login[0].password').strip()
        answer = software(guest, 'remove', name='luci-app-hello')
        assert 'no longer on the router' in answer, answer
        gone = guest.run('[ -e /usr/bin/hello ]; echo $?; uf-settings get packages')[1].split()
        assert gone == ['1'], (gone, guest.run('ls -la /usr/bin/hello /etc/uf-packages; cat /etc/uf-packages/field /tmp/uf-packages/state; logread | tail -n 20'))
        assert guest.ok(listing) == installed
        say('removed without a trace')

        assert 'The list of programs is here' in software(guest, 'update')
        answer = software(guest, 'install', name='dropbear')
        assert 'dropbear is installed.' in answer, answer
        guest.until("(sleep 1) | nc 192.168.58.1 22 | grep -q '^SSH-2.0-'", 60)
        refused = guest.run("DROPBEAR_PASSWORD= dbclient -y -y root@192.168.58.1 'echo in' </dev/null 2>&1")
        accepted = guest.run("DROPBEAR_PASSWORD=another-one dbclient -y -y root@192.168.58.1 'echo in' </dev/null 2>&1")
        assert 'in' not in refused[1].split() and 'in' in accepted[1].split(), (refused, accepted)
        say("SSH from the official package lets nobody in without the panel's password")
        guest.ok("uci set dropbear.@dropbear[0].Port=2222; uci commit dropbear")
        guest.shutdown()
    finally:
        guest.close()

    # Another image removes the programs of the old one and gets them again.
    def newer():
        found = files()
        found['etc/uf-image'] = found['etc/uf-image'][0], b'NEXT IMAGE 1\n', None
        return found
    (folder/'next').mkdir()
    guest = Guest(board.archive(folder/'next', newer), flash)
    try:
        assert guest.run('[ -e /usr/sbin/dropbear ]')[0] == 1 and guest.ok('cat /etc/uf-packages/wanted') == 'dropbear\n'
        assert guest.ok(listing) == installed
        guest.sign_in('another-one')
        assert 'Comes back once' in guest.request(page)[1]
        guest.ok(trust)
        guest.ok(': > /tmp/uf-clock')
        guest.until('[ ! -e /etc/uf-packages/again ]', 90)
        guest.until("(sleep 1) | nc 192.168.58.1 2222 | grep -q '^SSH-2.0-'", 60)
        say('a new image gets the programs again, with their settings')
    finally:
        guest.close()


def cuts(folder, moments):
    flash = folder/'flash'
    initrd = board.archive(folder, with_server(folder))
    new_flash(flash)
    guest = Guest(initrd, flash)
    try:
        guest.ok(trust)
        guest.ok(': > /tmp/uf-clock; apk update >/dev/null; date +%s > /tmp/uf-packages/lists')
        guest.ok('/usr/libexec/uf-packages install luci-app-hello', 60)
        guest.sign_in()
        guest.change('hello', 'main', word='changed')
        guest.until(working, 30)
        guest.shutdown()
    finally:
        guest.close()

    # The power goes again and again, while a program comes and while it leaves.
    for moment in moments:
        for action in 'install', 'remove':
            guest = Guest(initrd, flash)
            try:
                guest.ok(trust)
                guest.ok(': > /tmp/uf-clock; apk update >/dev/null; date +%s > /tmp/uf-packages/lists')
                guest.ok(f'setsid /usr/libexec/uf-packages {action} medium >/dev/null 2>&1 </dev/null &')
                time.sleep(moment)
            finally:
                guest.close()
            guest = Guest(initrd, flash)
            try:
                guest.until(working, 30)
                asked = 'medium' in guest.ok('cat /etc/uf-packages/wanted')
                guest.ok(trust)
                guest.ok(': > /tmp/uf-clock')
                guest.until('[ ! -e /etc/uf-packages/again ]', 90)
                guest.until(good, 60)
                size = guest.ok('if [ -e /usr/share/medium ]; then wc -c < /usr/share/medium; else echo absent; fi').strip()
                assert size == (str(FREE // 3) if asked else 'absent'), (moment, action, asked, size)
                assert asked == ('medium' in guest.ok('cat /etc/apk/world').split()), (moment, action, asked)
                assert guest.run("find /overlay/upper -name '.apk.*' -type f | grep -q .")[0] == 1
                if asked != (action == 'install'):
                    guest.ok(f'/usr/libexec/uf-packages {action} medium', 60)
            finally:
                guest.close()
    # The power also goes between the two lists of apk: asked for, but not there.
    guest = Guest(initrd, flash)
    try:
        guest.ok('echo medium >> /etc/apk/world; sync')
    finally:
        guest.close()
    guest = Guest(initrd, flash)
    try:
        guest.until('[ -e /etc/uf-packages/again ]', 30)
        guest.ok(trust)
        guest.ok(': > /tmp/uf-clock')
        guest.until('[ ! -e /etc/uf-packages/again ]', 90)
        assert guest.ok('wc -c < /usr/share/medium').strip() == str(FREE // 3)
    finally:
        guest.close()
    print(f'[packages] {2 * len(moments)} power cuts during orders: each order was finished at the next start, or had not begun', flush=True)


if __name__ == '__main__':
    if not TOOL.exists():
        sys.exit('Build the programs first with openwrt/stack/build.sh')
    # "cuts" and seconds: only the power cuts at these moments of an order.
    if sys.argv[1:2] != ['cuts']:
        with TemporaryDirectory() as folder:
            scenes(Path(folder))
    if sys.argv[1:2] != ['orders']:
        with TemporaryDirectory() as folder:
            cuts(Path(folder), [float(x) for x in sys.argv[2:]] or (.4, 1.2, 2.2, 3.5, 5))
    print('Programs of the owner verified on the virtual board.')
