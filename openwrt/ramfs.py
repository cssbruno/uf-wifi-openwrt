"""Build a LAN-managed OpenWrt diagnostic archive without root or hardware writes."""
import hashlib, json, os, re, subprocess, sys, tarfile
from pathlib import Path
from luci import package as luci
root = Path(os.environ['ROOT']).resolve()
wifi = Path(__file__).resolve().parent / "wifi"
# The images with internet access take the programs that stack/build.sh built.
# build.sh names that archive. The others take the official one.
archive = Path(os.environ.get('UF_USERSPACE') or root/'userspace.tar.gz')
expected = '75a54f56931936fafe0763f653f014a57ff49cefb47b5be1258e0cf9fae88ff9'
if 'UF_USERSPACE' in os.environ:
    expected = (Path(__file__).resolve().parent/'stack/userspace.sha256').read_text().split()[0]
if hashlib.sha256(archive.read_bytes()).hexdigest() != expected:
    raise SystemExit(f'Unexpected programs in {archive}')
temp=root/'payloads'
temp.mkdir(exist_ok=True)
files={}
wan_profile = sys.argv[1:] == ['--wan']
fiber_profile = sys.argv[1:] == ['--fiber']
bank_profile = sys.argv[1:] == ['--fiber-bank']
router_profile = wan_profile or fiber_profile or bank_profile or sys.argv[1:] == ['--router']
if router_profile:
    import router
if bank_profile:
    import panel
    import packages
    listed = None
def include(name):
    if bank_profile and panel.official(name):
        return True
    if router_profile and (name in router.NFT or name in router.PPP):
        return True
    if name in luci.OFFICIAL or name.startswith("usr/lib/liblucihttp.so"):
        return True
    if name.startswith(('usr/lib/libblkid.so', 'usr/lib/libuuid.so', 'usr/lib/libz.so',
                        'lib/libfstools.so', 'usr/lib/ucode/html.so')):
        return False
    if (name.startswith(('usr/share/hostap/', 'usr/share/ucode/wifi/', 'lib/wifi/',
                                'usr/share/schema/wireless.wifi-',
                                'usr/lib/libmbed', 'usr/lib/libiwinfo')) or
               name in ('etc/init.d/wpad', 'etc/rc.d/S19wpad', 'etc/rc.d/K21wpad',
                        'sbin/wifi', 'usr/sbin/iw', 'usr/sbin/wpad', 'usr/sbin/hostapd',
                        'usr/sbin/wpa_supplicant',
                        'usr/bin/iwinfo', 'usr/share/ucode/iwinfo.uc')):
        return True
    if name in ('lib/config/uci.sh', 'usr/lib/os-release', 'usr/share/ucode/wifi/utils.uc'):
        return True
    if name in ('usr/bin/signify', 'lib/preinit/80_mount_root') or name.startswith(('etc/hotplug.d/ieee80211/', 'etc/hotplug.d/ntp/')):
        return False
    if name.startswith(('etc/rc.d/',)):
        return bool(re.search(r'/(S|K)\d\d(boot|system|sysctl|log|network|done|umount|urngd)$', name))
    if name.startswith(('etc/init.d/',)):
        return name.split('/')[-1] in ('boot','system','sysctl','log','network','done','umount','urngd','rcS')
    if name.startswith(('etc/config/','etc/uci-defaults/','etc/apk/','etc/modules','etc/ssl/','etc/sysupgrade','etc/board.d/','etc/hotplug.d/iface/20-firewall','etc/dropbear','lib/preinit/99_10_failsafe','lib/functions/caldata','lib/upgrade','lib/modules','usr/lib/opkg')): return False
    if name.startswith('etc/'):return True
    if name.startswith('bin/'):return name!='bin/uclient-fetch'
    if name.startswith('sbin/'):return name.split('/')[-1] in 'askfirst devstatus halt hotplug-call hwclock ifconfig ifdown ifstatus ifup init ip kmodloader logd logread lsmod netifd poweroff procd reboot reload_config route service start-stop-daemon switch_root sysctl ubusd uci udevtrigger udhcpc urngd validate_data'.split()
    if name.startswith('usr/sbin/'):return name=='usr/sbin/brctl'
    if name.startswith('usr/bin/'):return name.split('/')[-1] not in 'apk dbclient dropbearkey fwtool iwinfo luci-bwc owut scp ssh ssh-keygen wget usign'.split()
    if name.startswith('lib/'):return name.startswith(('lib/netifd/','lib/functions','lib/preinit/','lib/ld-musl','lib/lib')) and not name.startswith(('lib/libustream','lib/libpreload'))
    if name.startswith('usr/lib/'):return name.startswith(('usr/lib/libjson','usr/lib/libnl','usr/lib/libucode','usr/lib/libudebug','usr/lib/libz.','usr/lib/libubox','usr/lib/libblkid','usr/lib/libuuid','usr/lib/ucode/')) and not name.startswith(('usr/lib/ucode/uclient.so','usr/lib/ucode/luci','usr/lib/ucode/uhttpd','usr/lib/ucode/iwinfo','usr/lib/ucode/uloop_debug'))
    return name in ('init','var','usr/libexec/login.sh','usr/libexec/logread-ubox','usr/share/libubox/jshn.sh')
with tarfile.open(archive) as tar:
    for m in tar:
        name=m.name.removeprefix('./')
        if bank_profile and name == packages.DATABASE:
            # Save the source list while reading the archive. The image's
            # own package list can only be generated once all files are in.
            listed = tar.extractfile(m).read().decode()
            continue
        if m.isdir() or not include(name):continue
        assert not name.startswith('/') and '..' not in name.split('/')
        if m.issym():files[name]=('slink',m.linkname,0o777)
        else:
            assert m.isfile() or m.islnk()
            files[name]=('file',tar.extractfile(m).read(),m.mode)
def add(name,body,mode=0o644):
    files[name]=('file',body.encode(),mode)
# Keep the provided wireless profile and skip writable overlay setup.
for path, lines in {
    'etc/init.d/boot': ('[ -f /proc/mounts ] || /sbin/mount_root', '[ -f /etc/board.json ] && /sbin/wifi config'),
    'etc/init.d/done': ('mount_root done',),
}.items():
    kind, content, mode = files[path]
    add(path, ''.join(line for line in content.decode().splitlines(True) if line.strip() not in lines), mode)
luci.install(files, add)
add('etc/inittab','::sysinit:/etc/init.d/rcS S boot\n::shutdown:/etc/init.d/rcS K shutdown\nttyS0::askfirst:/usr/libexec/login.sh\n')
add('etc/config/network', (wifi.parent/'network').read_text())
add('etc/rc.local', (wifi.parent/'gpon/rc.local').read_text())
files['usr/share/uf-wifi/network'] = files['etc/config/network']
add('etc/config/system',"""config system
 option hostname 'uf-wifi-ram'
 option timezone 'UTC'
""")
for name in ('mt7603_e1.bin', 'mt7603_e2.bin', 'regulatory.db', 'regulatory.db.p7s'):
    files['lib/firmware/'+name] = ('file', (root/'radio'/name).read_bytes(), 0o644)
add('etc/config/wireless', (wifi/'wireless').read_text(), 0o600)
files['usr/share/uf-wifi/wireless'] = files['etc/config/wireless']
add('usr/bin/uf-ap', (wifi/'uf-ap').read_text(), 0o755)
if sys.argv[1:] == ['--candidate'] or router_profile:
    from candidate import recovery_script, vlan_worker, PX5G_SHA256, IPOE_LUCI, LEASE_SHA256, ROUTER_LEASE_SHA256
    generator = (root/'px5g-ip').read_bytes()
    if hashlib.sha256(generator).hexdigest() != PX5G_SHA256:
        raise ValueError('Unexpected MIPS px5g build')
    files['usr/sbin/px5g'] = ('file', generator, 0o755)
    lease = (root/'uf-lease').read_bytes()
    if hashlib.sha256(lease).hexdigest() != (ROUTER_LEASE_SHA256 if router_profile else LEASE_SHA256):
        raise ValueError('Unexpected MIPS lease checker')
    files['usr/bin/uf-lease'] = ('file', lease, 0o755)
    add('usr/bin/uf-recover', recovery_script(), 0o755)
    add('usr/bin/uf-ipoe', (wifi.parent/'gpon/uf-ipoe').read_text(), 0o755)
    add('usr/libexec/uf-vlans', vlan_worker(), 0o755)
    for path, source in IPOE_LUCI.items():
        add(path, (wifi.parent/'luci'/source).read_text())
    # Keep global forwarding disabled, including on the optional router.
    # Its supervisor controls only the two interfaces of a live session.
    defaults = 'etc/sysctl.d/10-default.conf'
    policy = files[defaults][1].decode()
    for key in ('net.ipv4.ip_forward', 'net.ipv6.conf.default.forwarding', 'net.ipv6.conf.all.forwarding'):
        if policy.splitlines().count(key+'=1') != 1:
            raise ValueError('Unexpected upstream forwarding defaults')
        policy = policy.replace(key+'=1', key+'=0')
    add(defaults, policy)
    if router_profile:
        router.quicken(files)
        for path, (mode, content) in router.overlay().items():
            files[path] = ('file', content, mode)
        kind, content, mode = files[router.CONNTRACK]
        files[router.CONNTRACK] = (kind, router.limits(content), mode)
        kind, content, mode = files[router.DEFAULTS]
        files[router.DEFAULTS] = (kind, router.steady(content), mode)
elif sys.argv[1:]:
    raise ValueError('Unknown RAM profile')
files['usr/bin/phy-status'] = ('file', (root/'phy-status').read_bytes(), 0o755)
add('etc/board.json', json.dumps(router.BOARD)+'\n' if router_profile else
    '{"model":{"id":"ubnt,uf-wifi","name":"Ubiquiti UFiber WiFi (RAM)"}}\n')
files['usr/bin/uf-reset-test'] = ('file', (root.parent/'gpon/check-reset-mips').read_bytes(), 0o755)
add('usr/bin/uf-id', (wifi.parent/'uf-id').read_text(), 0o755)
add('usr/bin/uf-check', (wifi.parent/'uf-check').read_text(), 0o755)
add('usr/share/uf-wifi/ufiber.uc', (wifi.parent/'gpon/ufiber.uc').read_text())
add('usr/bin/uf-gpon', (wifi.parent/'gpon/uf-gpon').read_text(), 0o755)
add('etc/banner', '\nUF-WIFI | OpenWrt in RAM | Keep fiber disconnected | Wi-Fi off by default\nuf-check / uf-id status / uf-ap status / uf-gpon diagnose / uf-gpon identity\n\n')
for path in ['etc/openwrt_release','usr/lib/os-release']:
    if path in files and files[path][0]=='file':
        # Programs built from source already carry a taint of their own.
        add(path,re.sub(r'''(_TAINTS=)(['"]).*?\2''',r'\1\2custom-ram-test\2',
                        files[path][1].decode().replace('malta/be','realtek/rtl960x')))
if wan_profile:
    import wan
    wan.apply(files, root/'uf-settings')
if fiber_profile:
    import fiber
    fiber.apply(files)
if bank_profile:
    import fiber_bank
    fiber_bank.apply(files, root)
# No firmware update or fresh activation of network services from preinit.
add('lib/preinit/00_preinit.conf',"""pi_suppress_stderr='n'
pi_init_path='/usr/sbin:/usr/bin:/sbin:/bin'
pi_preinit_no_failsafe='y'
pi_preinit_no_failsafe_netmsg='y'
pi_ifname=''
""")
if bank_profile:
    if listed is None:
        raise SystemExit(f'Missing {packages.DATABASE} in {archive}')
    packages.apply(files, listed)
dirs=set('dev dev/pts tmp root proc sys mnt overlay rom etc/config etc/uci-defaults etc/board.d etc/modules.d etc/modules-boot.d'.split())
for name in files:
    p=Path(name)
    dirs.update(str(i) for i in p.parents if str(i)!='.')
lines=[f'dir /{d} {("0700" if d=="root" else "0755")} 0 0' for d in sorted(dirs)]
lines+=['nod /dev/console 0600 0 0 c 5 1','nod /dev/null 0666 0 0 c 1 3']
missing=set()
for i,(name,(kind,content,mode)) in enumerate(sorted(files.items())):
    if kind=='file':
        field=temp/str(i)
        field.write_bytes(content)
        if content.startswith(b'\x7fELF'):
            assert content[4:6]==b'\x01\x02' and content[18:20]==b'\x00\x08'
            deps=subprocess.check_output(['readelf','-d',field],text=True,stderr=subprocess.DEVNULL)
            for lib in re.findall(r'\(NEEDED\).*?\[(.*?)\]',deps):
                if not any(prefix+lib in files for prefix in ('lib/','usr/lib/')): missing.add((name,lib))
    else:field=content
    lines.append(f'{kind} /{name} {field} {mode:04o} 0 0')
print('Files',len(files),'missing dependencies:',sorted(missing)[:20])
if missing:raise SystemExit(1)
(root/'initramfs.list').write_text('\n'.join(lines)+'\n')
