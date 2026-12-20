"""Build a serial-only OpenWrt diagnostic archive without root or hardware writes."""
import hashlib, os, re, subprocess, tarfile
from pathlib import Path
root = Path(os.environ['ROOT']).resolve()
ap = os.environ.get("UF_VARIANT") == "ap"
ap_dir = Path(__file__).resolve().parent / "ap"
archive = root/'userspace.tar.gz'
assert hashlib.sha256(archive.read_bytes()).hexdigest() == '75a54f56931936fafe0763f653f014a57ff49cefb47b5be1258e0cf9fae88ff9'
temp=root/('ap-payloads' if ap else 'payloads')
temp.mkdir(exist_ok=True)
files={}
def include(name):
    if ap and os.environ.get('UF_COMPACT') == '1':
        if name.startswith(('usr/lib/libblkid.so', 'usr/lib/libuuid.so', 'usr/lib/libz.so',
                            'lib/libfstools.so', 'usr/lib/ucode/html.so')):
            return False
    if ap and (name.startswith(('usr/share/hostap/', 'usr/share/ucode/wifi/', 'lib/wifi/',
                                'usr/share/schema/wireless.wifi-',
                                'usr/lib/libmbed', 'usr/lib/libiwinfo')) or
               name in ('etc/init.d/wpad', 'etc/rc.d/S19wpad', 'etc/rc.d/K21wpad',
                        'sbin/wifi', 'usr/sbin/iw', 'usr/sbin/wpad', 'usr/sbin/hostapd',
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
        if m.isdir() or not include(name):continue
        assert not name.startswith('/') and '..' not in name.split('/')
        if m.issym():files[name]=('slink',m.linkname,0o777)
        else:
            assert m.isfile() or m.islnk()
            files[name]=('file',tar.extractfile(m).read(),m.mode)
def add(name,body,mode=0o644):
    files[name]=('file',body.encode(),mode)
# The distribution assumes a writable overlay and an installed Wi-Fi tool.
# Neither is part of this first test. Keep its normal procd startup otherwise.
for path, lines in {
    'etc/init.d/boot': ('[ -f /proc/mounts ] || /sbin/mount_root', '[ -f /etc/board.json ] && /sbin/wifi config'),
    'etc/init.d/done': ('mount_root done',),
}.items():
    kind, content, mode = files[path]
    add(path, ''.join(line for line in content.decode().splitlines(True) if line.strip() not in lines), mode)
add('etc/inittab','::sysinit:/etc/init.d/rcS S boot\n::shutdown:/etc/init.d/rcS K shutdown\nttyS0::askfirst:/usr/libexec/login.sh\n')
add('etc/config/network',"""config interface 'loopback'
 option device 'lo'
 option proto 'static'
 option ipaddr '127.0.0.1'
 option netmask '255.0.0.0'

config device
 option name 'br-lan'
 option type 'bridge'
 list ports 'lan1'
 list ports 'lan2'
 list ports 'lan3'
 list ports 'lan4'

config interface 'lan'
 option device 'br-lan'
 option proto 'none'
""")
add('etc/config/system',"""config system
 option hostname 'uf-wifi-ram'
 option timezone 'UTC'
""")
add('etc/board.json','{"model":{"id":"ubnt,uf-wifi","name":"Ubiquiti UFiber WiFi RAM test"}}\n')
add('etc/banner','\nUF-WIFI / RTL9607C diagnostic RAM boot\nOpenWrt 25.12.6 userspace + OpenWrt Linux 6.18.68\nNo flash, Wi-Fi, PON or remote management. Run uf-check on the console.\n\n')
add('usr/bin/uf-check',"""#!/bin/sh
uname -a
cat /tmp/sysinfo/model
cat /proc/device-tree/model
echo
grep MemTotal /proc/meminfo
ip link show
for dev in lan1 lan2 lan3 lan4; do
 printf '%s ' "$dev"
 cat /sys/class/net/$dev/operstate
done
[ ! -e /proc/mtd ] && echo 'No MTD subsystem'
ubus call system board
""",0o755)
if ap:
    for name in ('mt7603_e1.bin', 'mt7603_e2.bin', 'regulatory.db', 'regulatory.db.p7s'):
        files['lib/firmware/'+name] = ('file', (root/'radio'/name).read_bytes(), 0o644)
    add('etc/config/wireless', (ap_dir/'wireless').read_text(), 0o600)
    add('usr/bin/uf-ap', (ap_dir/'uf-ap').read_text(), 0o755)
    files['usr/bin/phy-status'] = ('file', (root/'phy-status').read_bytes(), 0o755)
    add('etc/banner', '\nUFiber-AP | OpenWrt 25.12.6 + Linux 6.18.68 | RAM\nuf-check / uf-ap check / uf-ap on / uf-ap off\n\n')
    add('etc/board.json','{"model":{"id":"ubnt,uf-wifi","name":"Ubiquiti UFiber WiFi AP (RAM)"}}\n')
    add('usr/bin/uf-check', files['usr/bin/uf-check'][1].decode()+'\nuf-ap check\n', 0o755)
    if os.environ.get('UF_GPON_MONITOR') == '1':
        add('usr/bin/uf-gpon', (ap_dir.parent/'gpon/uf-gpon').read_text(), 0o755)
        add('etc/banner', '\nUF-WIFI | GPON monitor | RAM | no optical activation\nuf-gpon ports / uf-gpon status\n\n')
for path in ['etc/openwrt_release','usr/lib/os-release']:
    if path in files and files[path][0]=='file':
        add(path,files[path][1].decode().replace('malta/be','realtek/rtl960x').replace("DISTRIB_TAINTS=''","DISTRIB_TAINTS='custom-ram-test'").replace('OPENWRT_TAINTS=""','OPENWRT_TAINTS="custom-ram-test"'))
# No firmware update or fresh activation of network services from preinit.
add('lib/preinit/00_preinit.conf',"""pi_suppress_stderr='n'
pi_init_path='/usr/sbin:/usr/bin:/sbin:/bin'
pi_preinit_no_failsafe='y'
pi_preinit_no_failsafe_netmsg='y'
pi_ifname=''
""")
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
(root/('ap.list' if ap else 'initramfs.list')).write_text('\n'.join(lines)+'\n')
