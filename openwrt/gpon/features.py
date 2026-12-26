#!/usr/bin/env python3
"""Local capability audit for the UF-WIFI v3. No SSIDs, MACs, keys, scans or associations."""
import argparse
import hashlib
import json
import re
import sys
import zlib

import guarded
from monitor import image
from verify import read_cpio, get_initramfs
from verify import check

CLIENT = '/usr/sbin/wpa_supplicant'
FEATURES = ('sae','11r','acs','owe','wps','eap','mesh')
OPTIONS = ('IPV6','BRIDGE_VLAN_FILTERING','VLAN_8021Q','BRIDGE_IGMP_SNOOPING',
           'NET_SCH_FQ_CODEL','MAC80211_MESH','NETFILTER','PPP','WIREGUARD',
           'REALTEK_THERMAL','REALTEK_OTTO_WDT','WATCHDOG_SYSFS','USB_SUPPORT')
TOOLS = ('usr/sbin/wpad','usr/sbin/hostapd',CLIENT[1:],'usr/sbin/iw',
         'sbin/udhcpc','usr/sbin/dnsmasq','usr/sbin/pppd','usr/sbin/relayd',
         'usr/sbin/dropbear','usr/sbin/uhttpd','sbin/bridge','usr/sbin/ethtool')


def offline():
    _, raw = image.verified_image()
    cfg = zlib.decompress(raw[raw.index(b'IKCFG_ST\x1f\x8b')+8:],31).decode().splitlines()
    files = read_cpio(get_initramfs(raw))
    check('usr/sbin/wpad' in files, 'Missing usr/sbin/wpad in image')
    return dict(kernel={k: 'CONFIG_'+k+'=y' in cfg for k in OPTIONS},
                programs={k: k in files for k in TOOLS},
                wpad_sha256=hashlib.sha256(files['usr/sbin/wpad'][1]).hexdigest())


def fields(reply,pattern):
    return [v for v in reply.splitlines() if re.fullmatch(pattern,v)]


def numbers(reply,count):
    result=fields(reply,rb'-?[0-9]+')
    check(len(result)==count,'Incomplete numeric data')
    return [int(v) for v in result]


def capabilities(reply):
    result={}
    for k in FEATURES:
        rows=fields(reply,k.encode()+rb'=[01]')
        check(len(rows)==1,'Incomplete wpad response')
        result[k]=rows[0].endswith(b'=0')
    return result


def radio(reply):
    m=re.search(rb'total <= (\d+), #channels <= (\d+)([^\n]*)',reply)
    check(m and b'valid interface combinations:' in reply,'Unknown radio interface combination')
    combo=reply.split(b'valid interface combinations:',1)[1].split(b'total <=',1)[0]
    same_group=any({b'managed',b'AP'} <= set(group.split(b', '))
                   for group in re.findall(rb'#\{ ([^}]+) \}',combo))
    return dict(ap_and_station=same_group and int(m[1])>=2, max_interfaces=int(m[1]),
                max_channels=int(m[2]),same_beacon=b'STA/AP BI must match' in m[3],
                ht40=b'HT20/HT40' in reply, mcs_0_15=b'MCS rate indexes supported: 0-15' in reply)


def client(cmd,expected):
    check(expected.encode()+b'  /usr/sbin/wpad' in cmd('sha256sum /usr/sbin/wpad').splitlines(),
          'wpad checksum mismatch')
    response=cmd('test -x '+CLIENT+' && readlink '+CLIENT)
    check(b'wpad' in response.splitlines(),'Missing or invalid wpa_supplicant link')
    return True


def collect(cmd,expected):
    guarded.runtime(cmd)
    result={}
    check(b'Found MT7603, basic calibration data and br-lan.' in cmd('uf-ap check').splitlines(),
          'Could not verify the radio')
    result['radio']=radio(cmd('iw phy phy0 info | grep -E "valid interface|managed, AP|#channels|HT20/HT40|MCS rate"'))
    result['client_link']=client(cmd,expected)
    result['wpad']={}
    for exe in ('/usr/sbin/hostapd',CLIENT):
        response=cmd('for x in '+' '.join(FEATURES)+'; do '+exe+' -v"$x" >/dev/null 2>&1; echo "$x=$?"; done')
        result['wpad'][exe.rsplit('/',1)[1]]=capabilities(response)
    result['soc_millicelsius'], result['critical_millicelsius']=numbers(cmd(
        '(cd /sys/class/thermal/thermal_zone0 && cat temp trip_point_0_temp )'),2)
    result['memory_kib'],result['available_kib']=numbers(cmd(
        """awk '/^(MemTotal|MemAvailable):/ {print $2}' /proc/meminfo"""),2)
    cpu=cmd("grep -E '^(core|processor)[[:space:]]' /proc/cpuinfo")
    result['cores']=len(set(re.findall(rb'(?m)^core\s*:\s*(\d+)$',cpu)))
    result['logical']=len(set(re.findall(rb'(?m)^processor\s*:\s*(\d+)$',cpu)))
    check(0 < result['cores'] <= result['logical'],'Incomplete CPU information')
    props=('vlan_filtering','multicast_snooping','stp_state')
    result['bridge']=dict(zip(props,numbers(cmd('(cd /sys/class/net/br-lan/bridge && cat '+' '.join(props)+' )'),3)))
    result['watchdog_open_by_init']=bool(fields(cmd(
        'for f in /proc/1/fd/*; do readlink "$f"; done | grep "^/dev/watchdog"'),rb'/dev/watchdog[0-9]*'))
    result['ports']={}
    for i in range(1,5):
        n='lan'+str(i)
        line=cmd('(cd /sys/class/net/'+n+' && cat carrier statistics/rx_packets statistics/tx_packets statistics/rx_errors statistics/tx_errors )')
        keys=['carrier','rx_packets','tx_packets','rx_errors','tx_errors']
        port=result['ports'][n]=dict(zip(keys,numbers(line,5)))
        if port['carrier']:
            port['speed_mbps']=numbers(cmd('cat /sys/class/net/'+n+'/speed'),1)[0]
    check(b'1' in cmd('uci -q get wireless.radio0.disabled').splitlines(),'Radio state changed')
    return result


def main():
    p=argparse.ArgumentParser(description=__doc__)
    p.add_argument('--live',action='store_true',help='Query v3 over the serial console')
    opt=p.parse_args()
    data=offline()
    expected=data.pop('wpad_sha256')
    if opt.live:
        with guarded.serial.console() as cmd:
            data['live']=collect(cmd,expected)
    print(json.dumps(data,indent=2,sort_keys=True))


if __name__=='__main__':
    try:
        main()
    except (OSError,ValueError) as error:
        sys.exit(str(error))
