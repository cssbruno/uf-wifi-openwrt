"""The panel of the fiber image: LuCI's standard menus next to the router's own pages.

The standard pages come from the pinned OpenWrt rootfs, unchanged. The menu,
the permissions and the pages of the fiber are ours. The menu leaves out what
this image does by itself or must not do: DHCP, DNS and firewall editing,
and SSH. Packages have a page of our own, see packages.py, and so does a new image.
"""
import functools
import hashlib
import json
from pathlib import Path
import stat

import packages
import router
import translation
from verify import check

HERE = Path(__file__).resolve().parent/'panel'
LUCI = 'usr/share/ucode/luci/'
WWW = 'www/luci-static/'
VIEWS = '''
status/index status/routes status/nftables status/syslog status/dmesg status/processes status/channel_analysis
status/load status/bandwidth status/wireless status/connections status/include/10_system status/include/20_memory
status/include/29_ports status/include/40_dhcp status/include/60_wifi network/wireless network/interfaces
network/diagnostics system/system system/startup system/crontab bootstrap/sysauth
'''.split()
SCRIPTS = '''
cbi firewall form fs luci menu-bootstrap network rpc uci ui uqr validation xhr
tools/firewall tools/network tools/prng tools/views tools/widgets
protocol/dhcp protocol/dhcpv6 protocol/none protocol/ppp protocol/pppoe protocol/static
'''.split()
OFFICIAL = {
    *(f'{WWW}resources/view/{name}.js' for name in VIEWS), *(f'{WWW}resources/{name}.js' for name in SCRIPTS),
    WWW + 'bootstrap/logo_48.png', WWW + 'bootstrap/logo.svg',
    *(f'{WWW}resources/svg/{name}.svg' for name in ('bandwidth', 'channel_analysis', 'connections', 'load', 'wifirate',
                                                    'wireless')),
    *(LUCI + name for name in ('controller/admin/index.uc', 'controller/admin/uci.uc', 'sys.uc', 'zoneinfo.uc',
                               'template/footer.ut', 'template/admin_status/index.ut', 'template/header.ut', 'template/sysauth.ut', 'template/view.ut',
                               'template/themes/bootstrap/footer.ut')),
    *(f'usr/lib/rpcd/{name}.so' for name in ('file', 'iwinfo', 'luci', 'rrdns', 'ucode')),
    'usr/share/rpcd/ucode/luci', 'usr/share/ucode/luci/uhttpd.uc', 'usr/lib/uhttpd_ubus.so', 'usr/bin/luci-bwc',
    'usr/libexec/cgi-io', 'usr/libexec/syslog-wrapper', 'usr/bin/usign', 'usr/lib/ucode/uclient.so', 'etc/services', 'usr/sbin/odhcp6c', 'usr/sbin/odhcpd', *packages.OFFICIAL,
}
ICONS = WWW + 'resources/icons/'
THEMES = {WWW + 'bootstrap-dark', WWW + 'bootstrap-light'}		# Links to the theme with a fixed color
MANIFEST = '7ef8047835c3276edb28ed70f725f30e15280e03fbe4d6fee76ea0a89096747c'
HEADER = LUCI + 'template/themes/bootstrap/header.ut'
OWN = {
    LUCI + 'controller/ufaccess.uc': 'ufaccess.uc', LUCI + 'template/access.ut': 'access.ut',
    LUCI + 'controller/uflan.uc': 'uflan.uc', LUCI + 'template/devices.ut': 'devices.ut',
    LUCI + 'ufgate.uc': 'ufgate.uc', LUCI + 'ufseen.uc': 'ufseen.uc', LUCI + 'ufwords.uc': 'ufwords.uc',
    LUCI + 'template/forwards.ut': 'forwards.ut',
    LUCI + 'controller/ufguard.uc': 'ufguard.uc', LUCI + 'template/security.ut': 'security.ut',
    LUCI + 'controller/ufwifi.uc': 'ufwifi.uc', LUCI + 'template/wifi.ut': 'wifi.ut',
    WWW + 'resources/uf-wifi.js': 'uf-wifi.js',
    LUCI + 'controller/ufrestart.uc': 'ufrestart.uc', LUCI + 'template/restart.ut': 'restart.ut',
    LUCI + 'controller/ufmore.uc': 'ufmore.uc',
    **{f'{LUCI}template/{name}.ut': f'{name}.ut' for name in ('vpn', 'names', 'networks', 'usage', 'speed', 'lights')},
    LUCI + 'controller/ufguide.uc': 'ufguide.uc', LUCI + 'template/guide.ut': 'guide.ut',
    LUCI + 'controller/ufbackup.uc': 'ufbackup.uc', LUCI + 'template/backup.ut': 'backup.ut',
    WWW + 'resources/uf-file.js': 'uf-file.js', WWW + 'resources/uf-menu.js': 'uf-menu.js',
    LUCI + 'template/busy.ut': 'busy.ut',
    LUCI + 'controller/ufupdate.uc': 'ufupdate.uc', LUCI + 'template/update.ut': 'update.ut',
    WWW + 'resources/uf-update.js': 'uf-update.js',
    LUCI + 'controller/ufpackages.uc': 'ufpackages.uc', LUCI + 'template/packages.ut': 'packages.ut',
    'etc/ssl/certs/uf-wifi.crt': 'roots.pem',
    LUCI + 'controller/ufconn.uc': 'ufconn.uc', LUCI + 'template/connection.ut': 'connection.ut',
    LUCI + 'template/ufpath.ut': 'ufpath.ut', LUCI + 'template/uftraffic.ut': 'uftraffic.ut',
    LUCI + 'template/net.ut': 'net.ut', LUCI + 'template/gpon.ut': 'gpon.ut',
    HEADER: 'header.ut',
    LUCI + 'template/themes/bootstrap/sysauth.ut': 'sysauth.ut',
    'usr/share/luci/menu.d/uf-panel.json': 'menu.json', 'usr/share/rpcd/acl.d/uf-panel.json': 'acl.json',
    WWW + 'bootstrap/uf.css': 'uf.css', WWW + 'bootstrap/uf-logo.svg': 'logo.svg', WWW + 'resources/uf-page.js': 'uf-page.js',
    WWW + 'resources/view/status/include/05_internet.js': '05_internet.js',
    'usr/share/rpcd/ucode/uf-panel': 'uf-panel.uc',
    'etc/config/luci': 'luci.conf', 'etc/config/system': 'system.conf',
}
PROGRAMS = {'etc/init.d/uf-keep': 'init-keep', 'etc/init.d/cron': 'init-cron', 'usr/libexec/uf-keep': 'uf-keep', 'usr/libexec/uf-compile': 'uf-compile',
            'etc/init.d/uf-packages': 'init-packages', 'usr/libexec/uf-packages': 'uf-packages'}
LINKS = {'etc/rc.d/S95uf-keep': '../init.d/uf-keep', 'etc/rc.d/S99cron': '../init.d/cron',
         'etc/rc.d/S96uf-packages': '../init.d/uf-packages'}
# LuCI's program for commands and files, under the names that say which.
EXEC, UPLOAD = 'www/cgi-bin/cgi-exec', 'www/cgi-bin/cgi-upload'
GUARD = 'www/cgi-bin/luci'
DISPATCHER = LUCI + 'dispatcher.uc'
SIGN_IN = '4f9923cf569aeebb956343d208bcc38f40d8a26d2f46f12c5539a9582fa4f037'
# The four sockets on the case, in the order that the overview draws them.
BOARD = {'model': {'id': 'ubnt,uf-wifi', 'name': 'Ubiquiti UFiber WiFi'},
         'network': {'lan': {'ports': ['lan1', 'lan2', 'lan3', 'lan4'], 'protocol': 'static'}}, **router.DEVICES}


# TLS 1.2 keeps AES as the last choice. The server's own order counts there.
CIPHERS = ':'.join(('TLS1-3-CHACHA20-POLY1305-SHA256', 'TLS-ECDHE-ECDSA-WITH-CHACHA20-POLY1305-SHA256',
                    'TLS-ECDHE-ECDSA-WITH-AES-128-GCM-SHA256'))


def official(name):
    return name in OFFICIAL or name in THEMES or name.startswith(ICONS)


def manifest(files):
    """One digest for all the official files. 'files' gives (is a link, contents)."""
    lines = [f'{name} {"link" if link else "file"} {hashlib.sha256(body).hexdigest()}'
             for name, (link, body) in sorted(files.items())]
    return hashlib.sha256('\n'.join(lines).encode()).hexdigest()


def edited(body, *changes):
    text = body.decode()
    for before, after in changes:
        check(text.count(before) == 1, 'Panel source changed: '+before[:40])
        text = text.replace(before, after)
    return text.encode()


def login(body):
    """The owner sees every page that has a permission file. There are only ours."""
    return body + b" list read '*'\n list write '*'\n"


def server(body):
    # The pages ask for their data over /ubus, with the session's permissions.
    return edited(body, ('# One CGI at a time, no plaintext HTTP, no ubus bridge and no wildcard listener.',
                         '# No plaintext HTTP and no wildcard listener. /ubus answers only what the session\n'
                         '# may do, and nothing but the sign-in without one.'),
                  # A new connection costs the router far more than keeping one, and
                  # each browser opens up to six.
                  ('-n 1 -N 8 -t 25', '-n 3 -N 32 -k 120 -t 25'),
                  # With TLS 1.3 the browser's order counts, and it prefers AES. This
                  # CPU has no AES instructions: ChaCha20 costs a ninth per byte.
                  ('-K "$dir/key"', f'-P {CIPHERS} \\\n    -K "$dir/key"'), ('-x /cgi-bin -s', '-x /cgi-bin -u /ubus -s'),
                  # In the background: the pages work from the sources until then.
                  ('exec /usr/sbin/uhttpd', '/usr/libexec/uf-compile &\nexec /usr/sbin/uhttpd'))


def leases(body):
    # Where the overview looks for the devices.
    return edited(body, ('--dhcp-leasefile=/tmp/uf.leases', '--dhcp-leasefile=/tmp/dhcp.leases'))


# The web server kills the program of a request when the browser leaves, for
# example by a reload, a second press or a phone that lost the Wi-Fi. An order
# would then end half done, with the laser off. So the program that it knows
# only waits. Another one, in a session of its own, does the work to the end,
# whether or not someone still reads the answer. It inherits the lock and holds
# it for as long as it lives, so orders come one at a time, and an order that is
# abandoned while it waits is never carried out. The form goes through a pipe.
ORDERS = """const order = getenv('REQUEST_METHOD') == 'POST' && match(getenv('HTTP_COOKIE') ?? '', /sysauth_https=/) ?
    match(getenv('PATH_INFO') ?? '', /^[/]admin[/]((network|system|status)[/][a-z]+)[/](apply|diagnostics)$/) : null;

// Half a form must never become an order.
function whole() {
    let text = '', part;
    while (length(text) < input_available && length(part = stdin.read(input_available - length(text)))) text += part;
    if (length(text) != input_available) exit(1);
    return text;
}

function hand_over() {
    let text = whole(), lock = open('/tmp/uf-luci/' + (order[1] == 'status/connection' ? 'look' : 'order'), 'w', 0600);
    for (let i = 0; !lock || !lock.lock('xn'); i++) {
        if (!lock || i == 100) {
            let late = request({ ...getenv(), REQUEST_METHOD: 'GET', CONTENT_LENGTH: '0', PATH_INFO: '/admin/busy', UF_FROM: order[1] },
                () => null, write);
            dispatch(late);
            late.close();
            exit(0);
        }
        sleep(100);
    }
    // Every program that outlives its order closes 9. The shell cannot close a
    // number above that, and then the next order waits for that program.
    if (lock.fileno() != 9 && (!dup2(lock.fileno(), 9) || !lock.close())) exit(1);
    let to = popen('trap "" HUP PIPE; UF_ORDER=1 exec setsid /www/cgi-bin/luci', 'w');
    to.write(text);
    to.close();
    exit(0);
}

let req = request("""


def guard(body):
    # The standard pages add a version or a number to their addresses, and apply
    # a change with an empty POST. A login never goes there.
    return edited(body, ("import { stdin, stdout } from 'fs';", "import { dup2, open, popen, stdin, stdout } from 'fs';"),
                  ('let req = request(', ORDERS),
                  ('function read(len) {\n', "let form = null;\n\nfunction read(len) {\n\tif (form != null) {\n\t\tlet part = substr(form, 0, input_bufsize);\n"
                   "\t\tform = substr(form, length(part));\n\n\t\treturn length(part) ? part : null;\n\t}\n\n"),
                  ('else\n    dispatch(req);', """else {
    if (order && getenv('UF_ORDER') == null) hand_over();
    else {
        if (order) form = whole();
        dispatch(req);
    }
}"""),
                  ("length(getenv('QUERY_STRING') ?? '') || input_available > 1024 ||",
                         "match(getenv('QUERY_STRING') ?? '', /luci_|[^A-Za-z0-9_.~=&-]/) ||\n"
                         "    // Only a settings file is longer, see ufbackup.uc.\n"
                         "    input_available > (getenv('PATH_INFO') === '/admin/system/backup/apply' ? 65536 : 4096) ||"),
                  ("getenv('CONTENT_TYPE') == 'application/x-www-form-urlencoded'))) {",
                   "(!input_available || getenv('CONTENT_TYPE') == 'application/x-www-form-urlencoded')))) {"))


# LuCI's sign-in lets anyone try passwords as fast as the router can check them.
GATE = (
    ('function session_setup(user, pass, path) {\n',
     "function session_setup(user, pass, path) {\n\tlet gate = require('luci.ufgate');\n\tif (!gate.enter(http))\n\t\treturn;\n\n"),
    ("\tif (type(login?.ubus_rpc_session) == 'string') {\n",
     "\tif (type(login?.ubus_rpc_session) == 'string' && gate.second(http, login.ubus_rpc_session)) {\n\t\tgate.passed(login.ubus_rpc_session);\n"),
)


def gated(body):
    return edited(body, *GATE)


def ungated(body):
    """LuCI's own file again. Its digest is SIGN_IN."""
    return edited(body, *((after, before) for before, after in reversed(GATE)))


def catalogues():
    # The scripts, and the titles of the menu, which one of them translates.
    scripts = ''.join((HERE/name).read_text() for path, name in OWN.items() if path.endswith('.js') or name == 'menu.json')
    return _catalogues(scripts)


@functools.lru_cache(maxsize=1)
def _catalogues(scripts):
    return translation.files(official, scripts)


def version(own=None):
    """The digest that the addresses of the scripts and styles carry."""
    digest = hashlib.sha256()
    for path, name in sorted(OWN.items()):
        if path.startswith(WWW):
            digest.update(own[path][1] if own is not None else (HERE/name).read_bytes())
    digest.update(catalogues()[translation.SCRIPT])
    return digest.hexdigest()[:12]


def overlay():
    own = {**{path: (0o644, (HERE/name).read_bytes()) for path, name in OWN.items()},
           **{path: (0o755, (HERE/name).read_bytes()) for path, name in PROGRAMS.items()}}
    mode, body = own[HEADER]
    own[HEADER] = mode, edited(body, ('@VERSION@', version(own)))
    own.update({path: (0o644, body) for path, body in catalogues().items()})
    return {**own, 'etc/board.json': (0o644, json.dumps(BOARD).encode() + b'\n')}


def apply(files):
    """Add the panel to rootfs.py's list. It already holds the official files."""
    translation.required()
    # The web server refuses a link that leaves its folder.
    files[EXEC] = files[UPLOAD] = 'file', files['usr/libexec/cgi-io'][1], 0o755
    files[GUARD] = 'file', guard(files[GUARD][1]), 0o755
    files[DISPATCHER] = 'file', gated(files[DISPATCHER][1]), 0o644
    for path, (mode, body) in overlay().items():
        files[path] = 'file', body, mode
    for path, target in LINKS.items():
        files[path] = 'slink', target, 0o777


def check_files(files):
    """Check the panel, and give back the rest as the other profiles know it."""
    translation.required()
    rest = packages.check_files(files)
    taken = {name: (stat.S_ISLNK(mode), body.rstrip(b'\0') if stat.S_ISLNK(mode) else body)
             for name, (mode, body, _) in files.items() if official(name)}
    digest = manifest(taken)
    check(digest == MANIFEST, 'Standard pages differ from the pinned ones: '+digest)
    custom = overlay()
    for path, (mode, body) in custom.items():
        check(files[path][:2] == (stat.S_IFREG | mode, body), 'Panel file '+path)
    for path, target in LINKS.items():
        check(stat.S_ISLNK(files[path][0]) and files[path][1].rstrip(b'\0') == target.encode(), 'Start-up link '+path)
    for path in EXEC, UPLOAD:
        check(files[path][:2] == (stat.S_IFREG | 0o755, files['usr/libexec/cgi-io'][1]), 'Endpoint '+path)
    for folder, name in (('usr/share/luci/menu.d/', 'uf-panel.json'), ('usr/share/rpcd/acl.d/', 'uf-panel.json')):
        check([path for path in files if path.startswith(folder)] == [folder+name], 'Another file in '+folder)
    check(b'list read' in files['etc/config/rpcd'][1], 'Owner permissions')
    check(hashlib.sha256(ungated(files[DISPATCHER][1])).hexdigest() == SIGN_IN, 'Sign-in')
    return {path: entry for path, entry in rest.items() if path not in (EXEC, UPLOAD)}
