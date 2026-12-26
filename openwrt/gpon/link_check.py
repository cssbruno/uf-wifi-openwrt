#!/usr/bin/env python3
"""Test Ethernet against this RAM image's own link-local address. No IP setup."""
import os
import ipaddress
import json
from pathlib import Path
import re
import subprocess

from verify import LAN_SPEEDS, check

NIC = os.environ.get('UF_NIC', '')
SYS = Path('/sys/class/net', NIC)
COUNTERS = ('rx_packets', 'tx_packets', 'rx_errors', 'tx_errors', 'rx_dropped', 'tx_dropped')
LINK_FIELDS = ('ifindex', 'carrier', 'carrier_changes', *COUNTERS)


def endpoint(rows):
    targets = []
    for line in rows.splitlines():
        fields = line.split()
        if len(fields) != 6 or fields[-1] != b'br-lan':
            continue
        check(re.fullmatch(rb'[0-9A-Fa-f]{32}', fields[0]), 'Malformed kernel address')
        ip = ipaddress.IPv6Address(int(fields[0], 16))
        if ip.is_link_local and not int(fields[4], 16) & 0x48:
            targets.append(str(ip))
    check(len(targets) == 1, 'The bridge needs exactly one valid link-local IPv6 address.')
    return targets[0]


def learned(table, port, address):
    return any(len(row) == 32 and re.fullmatch(rb'[0-9a-f]{32}', row) and
               (data := bytes.fromhex(row.decode()))[:6] == address and data[7] == 0 and
               data[6] + (data[12] << 8) == port for row in table.splitlines())


def bridge_entries(cmd, address):
    # Filter on the board so a busy bridge doesn't fill the serial console.
    return cmd(f"""hexdump -v -e '16/1 "%02x" "\\n"' /sys/class/net/br-lan/brforward | grep '^{address.hex()}'""")


def ip_json(*args):
    p = subprocess.run(['ip','-j','-6',*args],capture_output=True,timeout=5,check=True)
    return json.loads(p.stdout)


def field(cmd, path, pattern):
    reply = cmd('cat /sys/class/net/'+path)
    values = [line.decode() for line in reply.splitlines() if re.fullmatch(pattern,line)]
    check(len(values) == 1, 'Unexpected board response.')
    return values[0]


def counters(cmd, lan):
    """Read the same Linux netdev counters at both ends of the test."""
    check(re.fullmatch('lan[1-4]', lan), 'Unexpected LAN port.')
    paths = [k if k not in COUNTERS else 'statistics/' + k for k in LINK_FIELDS]
    # A subshell keeps the working directory unchanged. Label each number
    # so that a missing file or a split reply cannot shift the next field.
    request = (f'(cd /sys/class/net/{lan} && for k in {" ".join(paths)}; '
               'do echo "uf:$k=$(cat "$k")"; done)')
    reply = cmd(request)
    rows = [line for line in reply.splitlines() if line.startswith(b'uf:')]
    check(len(rows) == len(paths), 'Incomplete Ethernet counters.')
    board, pc = {}, {}
    for name, path, row in zip(LINK_FIELDS, paths, rows):
        prefix = ('uf:' + path + '=').encode()
        local = (SYS / path).read_bytes().strip()
        check(row.startswith(prefix), 'Unexpected Ethernet counter.')
        for source, value in ((board, row[len(prefix):]), (pc, local)):
            check(re.fullmatch(rb'[0-9]{1,20}', value) and int(value) < 1 << 64,
                  'Invalid Ethernet counter.')
            source[name] = int(value)
    return {f'UF-WIFI/{lan}': board, f'PC/{NIC}': pc}


def deltas(before, after):
    check(before.keys() == after.keys(), 'Ethernet endpoints changed.')
    result = {}
    for port, a in before.items():
        b = after[port]
        check(0 < a['ifindex'] == b['ifindex'] and a['carrier'] == b['carrier'] == 1 and
              a['carrier_changes'] == b['carrier_changes'], f'{port} link changed during test.')
        values = {k: b[k] - a[k] for k in COUNTERS}
        check(min(values.values()) >= 0, f'{port} counters moved backwards.')
        result[port] = values
    return result


def check_traffic(changes):
    for port, values in changes.items():
        print(port, ' '.join(f'{k}=+{v}' for k, v in values.items()))
    for port, values in changes.items():
        check(min(values['rx_packets'], values['tx_packets']) >= 3,
              f'{port} counters cannot confirm three exchanges.')
        check(not any(values[k] for k in COUNTERS if k.endswith(('_errors', '_dropped'))),
              f'{port} recorded errors or drops during the sample.')


def replies(output):
    return len(set(re.findall(rb'(?m)^\d+ bytes from .*? icmp_seq=([123])\b', output)))


def shared_rings(cmd, sample, phase):
    raw = [line for line in cmd('uf-gpon gmac').splitlines() if line.startswith(b'gmac=')]
    state = re.fullmatch(rb'gmac=v1 shared=(matched|down|mismatch|layout|unavailable)', raw[0]) \
        if len(raw) == 1 else None
    sample[phase] = state[1].decode() if state else 'unavailable'
    check(sample[phase] == 'matched', 'Shared GMAC ring check failed: ' + sample[phase])


def verify_peer(target, mac, *, before):
    """Allow discovery of a missing neighbor, never a conflicting address."""
    rows = ip_json('neigh','show','to',target,'dev',NIC)
    check(len(rows) <= 1, 'Ambiguous Ethernet neighbor entries.')
    if not rows or not rows[0].get('lladdr'):
        check(before, 'No resolved Ethernet neighbor after the ping test.')
        return
    check(rows[0]['lladdr'].lower() == mac.lower(),
          'Ethernet neighbor address differs from the UF-WIFI bridge.')
    if not before:
        check(not {'FAILED','INCOMPLETE'}.intersection(rows[0].get('state', [])),
              'Ethernet neighbor resolution failed after the ping test.')


def test_link(cmd, *, sample=None):
    # The optional report contains the board port only. Never pass a
    # neighbor record, PC interface name, ping output or address to it.
    if sample is None:
        sample = {}
    sample['verified'] = False
    check(re.fullmatch(r'[A-Za-z0-9][A-Za-z0-9_.-]{0,14}', NIC) and NIC != 'lo',
          'Set UF_NIC to the dedicated Ethernet interface name.')
    check((SYS/'carrier').read_text().strip() == '1', 'No Ethernet link on the PC.')
    ports = ['lan'+str(n) for n in range(1,5)
             if field(cmd, f'lan{n}/carrier', b'[01]') == '1']
    check(len(ports) == 1, 'Use only one Ethernet port on the bench.')
    lan = ports[0]
    sample['port'] = lan
    speed = field(cmd, lan+'/speed', rb'[0-9]+')
    duplex = field(cmd, lan+'/duplex', rb'full|half')
    check(int(speed) in LAN_SPEEDS, 'Unsupported UF-WIFI Ethernet speed.')
    sample.update(speed_mbps=int(speed), duplex=duplex)
    print(f'{lan} and {NIC} negotiated {speed} Mb/s, {duplex} duplex.')
    check((SYS/'speed').read_text().strip()==speed and (SYS/'duplex').read_text().strip()==duplex,
          'The PC and board report different speeds or duplex modes.')
    addr = bytes.fromhex((SYS/'address').read_text().strip().replace(':',''))
    check(len(addr)==6 and any(addr) and not addr[0]&1, 'Invalid PC MAC address.')
    port = int(field(cmd, lan+'/brport/port_no', rb'0x[0-9a-f]+'),16)
    entries = bridge_entries(cmd, addr)
    check(learned(entries,port,addr), 'The switch has not learned the PC address on this port. No pings sent.')
    target = endpoint(cmd('cat /proc/net/if_inet6'))
    mac = field(cmd, 'br-lan/address', rb'(?:[0-9a-f]{2}:){5}[0-9a-f]{2}')
    source = [a['local'] for d in ip_json('address','show','dev',NIC,'scope','link')
              for a in d['addr_info'] if a.get('scope')=='link' and not a.get('tentative')]
    check(source, 'The PC has no usable link-local IPv6 address on this interface. No pings sent.')
    check(target not in source, 'IPv6 address conflict between the PC and bridge. No pings sent.')
    verify_peer(target, mac, before=True)
    shared_rings(cmd, sample, 'gmac_before')
    before = counters(cmd, lan)
    p = subprocess.run(['ping','-6','-n','-c','3','-W','1','-I',NIC,target+'%'+NIC],
                       capture_output=True,timeout=8,env={**os.environ, 'LC_ALL':'C'})
    after = counters(cmd, lan)
    received = replies(p.stdout)
    sample.update(requested=3, received=received)
    changes = deltas(before, after)
    sample.update(board=changes[f'UF-WIFI/{lan}'], pc=changes[f'PC/{NIC}'])
    shared_rings(cmd, sample, 'gmac_after')
    verify_peer(target, mac, before=False)
    print(f'UF-WIFI replied to {received}/3 local Ethernet pings. Internet access untested.')
    check_traffic(changes)
    check(p.returncode==0 and received==3, 'Local connectivity test incomplete.')
    sample['verified'] = True
