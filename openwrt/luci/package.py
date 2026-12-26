"""Minimal server-rendered LuCI from the pinned OpenWrt rootfs."""
from pathlib import Path
import os
import re
import secrets
import subprocess

HERE = Path(__file__).resolve().parent
BASE = 'usr/share/ucode/luci/'
OFFICIAL = set('''
sbin/rpcd etc/init.d/rpcd etc/config/luci lib/libustream-ssl.so
usr/sbin/uhttpd usr/sbin/px5g usr/sbin/dnsmasq usr/lib/ucode/luci/core.so
usr/lib/ucode/html.so usr/lib/ucode/lucihttp.so www/cgi-bin/luci www/index.html
www/luci-static/bootstrap/cascade.css www/luci-static/bootstrap/mobile.css
www/luci-static/bootstrap/logo.svg
'''.split())
OFFICIAL.update(BASE + name for name in ('dispatcher.uc','runtime.uc','http.uc','version.uc'))
LOCAL = {
    'etc/init.d/uf-luci': 'init',
    'usr/libexec/uf-luci': 'https',
    'usr/libexec/uf-vlans': 'vlans',
    'usr/share/luci/menu.d/uf-gpon.json': 'menu',
    BASE + 'controller/ufgpon.uc': 'ufgpon.uc',
    BASE + 'template/themes/bootstrap/header.ut': 'header.ut',
    BASE + 'template/themes/bootstrap/sysauth.ut': 'sysauth.ut',
    BASE + 'template/gpon.ut': 'gpon.ut',
    BASE + 'template/csrftoken.ut': 'csrftoken.ut',
    BASE + 'template/error500.ut': 'error500.ut',
    BASE + 'template/error404.ut': 'error404.ut',
    'www/luci-static/bootstrap/uf.css': 'uf.css',
}


NOTE = 'UF-WIFI-LuCI.txt'


def auth(private=HERE.parents[1]/'private'):
    # A different random credential per workspace. Never put the cleartext,
    # a private TLS key, an ISP identifier or a SLID into the image.
    private.mkdir(mode=0o700, exist_ok=True)
    note = private/NOTE
    if not note.exists():
        with os.fdopen(os.open(note, os.O_CREAT|os.O_EXCL|os.O_WRONLY, 0o600), 'w') as out:
            out.write('https://192.168.58.1/\nUsername admin\nPassword ' + secrets.token_urlsafe(18) + '\n')
    if note.is_symlink() or note.stat().st_mode & 0o077:
        raise ValueError('Check permissions on private/UF-WIFI-LuCI.txt')
    # Files written by earlier versions have the Portuguese label.
    lines = note.read_text().splitlines()
    if len(lines) < 3:
        raise ValueError('Check private LuCI access file')
    password = re.sub('^(Password|Senha) ', '', lines[2])
    if not re.fullmatch(r'[a-zA-Z0-9_-]{24}', password):
        raise ValueError('Check private LuCI access file')
    digest = subprocess.check_output(['openssl', 'passwd', '-6', '-salt', 'ufwifiLuCI', '-stdin'],
                                     input=(password+'\n').encode()).decode().strip()
    if not re.fullmatch(r'\$6\$ufwifiLuCI\$[a-zA-Z0-9./]{86}', digest):
        raise ValueError('Unexpected crypt format')
    return f"""config rpcd
 option socket '/var/run/ubus/ubus.sock'
 option timeout '30'

config login
 option username 'admin'
 option password '{digest}'
"""


def install(files, add):
    missing = OFFICIAL - files.keys()
    if missing:
        raise ValueError('Missing LuCI files: ' + ', '.join(sorted(missing)))
    cgi = 'www/cgi-bin/luci'
    body = files[cgi][1].decode()
    if body.count('dispatch(req);') != 1:
        raise ValueError('Expected one LuCI dispatcher call')
    for path, local in LOCAL.items():
        add(path, (HERE/local).read_text(), 0o755 if local in ('init','https','vlans') else 0o644)
    # Reject query-string credentials before the standard LuCI login handler.
    add(cgi, body.replace('dispatch(req);', """if (getenv('HTTPS') !== 'on' ||
    !match(getenv('REMOTE_ADDR') ?? '', /^192[.]168[.]58[.][0-9]{1,3}$/) ||
    length(getenv('QUERY_STRING') ?? '') || input_available > 1024 ||
    !(getenv('REQUEST_METHOD') == 'GET' ||
      (getenv('REQUEST_METHOD') == 'POST' &&
       getenv('CONTENT_TYPE') == 'application/x-www-form-urlencoded'))) {
    req.status(403, 'Forbidden');
    req.write('Invalid request.');
}
else
    dispatch(req);"""), 0o755)
    add('etc/config/rpcd', auth(), 0o600)
    for name in ('rpcd', 'uf-luci'):
        files['etc/rc.d/'+('S12' if name == 'rpcd' else 'S96')+name] = ('slink', '../init.d/'+name, 0o777)
