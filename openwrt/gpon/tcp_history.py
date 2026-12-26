"""Account for application bytes, TCP payload, repeats and control segments in the guest."""
import argparse
import csv
import json
from pathlib import Path
import re
import sys
import zipfile
import zlib

NUMBER = rb'(0|[1-9][0-9]{0,19})'
FIELDS = ('seq_up', 'seq_down', 'duplex_up', 'duplex_down')
ROW = re.compile(rb'tcpacct=v1 (pon0(?:\.600|\.303)?)' +
                 b''.join(b' '+k+b'='+NUMBER for k in (b'index', b'begin', b'split', b'end')) +
                 b''.join(b' '+k.encode()+b'='+b','.join([NUMBER]*9) for k in FIELDS))


def extract(output):
    lines = output.splitlines()
    positions = [i for i, line in enumerate(lines) if line.startswith(b'tcpacct=')]
    if not positions:
        return []
    expected = [i+1 for i, line in enumerate(lines) if line.startswith(b'Path duplex tcp ')]
    if positions != expected or any(i+1 >= len(lines) or not lines[i+1].startswith(b'fib=v1 active ')
                                    for i in positions):
        raise ValueError('TCP counters outside the duplex and DNS boundaries')
    return [lines[i] for i in positions]


def check(rows, paths, totals, summary):
    """A sequence and a duplex interval per socket direction, without SYN or FIN."""
    if len(rows) != len(paths) or len(rows) != len(totals) or len(rows) != len(summary['rounds']):
        raise ValueError('Missing TCP interval')
    result = []
    for n, (row, path, frames) in enumerate(zip(rows, paths, totals, strict=True), 1):
        match = ROW.fullmatch(row)
        if not match:
            raise ValueError(f'Malformed TCP record in round {n}')
        dev, *numbers = match.groups()
        session = summary['rounds'][n-1]['session']
        index, begin, split, end, *values = map(int, numbers)
        p50, p95, up, down = path['times']
        # Sorted RTTs 16 through 30 are at least p50, 31 and 32 at least p95.
        if (dev.decode() != path['dev'] or index != path['index'] or
                not path['ready'] < begin < split < end < path['dns'][0][0] or
                split - begin < up + down or
                end - split < path['udp'] + path['tcp'] + 15*p50 + 2*p95):
            raise ValueError(f'TCP sample outside the application interval in round {n}')
        accounted = [0, 0]
        for j, label in enumerate(FIELDS):
            sent, received, acked, repeated, retrans, tx, rx, all_tx, all_rx = values[j*9:j*9+9]
            duplex, direction = j >= 2, j % 2
            size = 131072 if duplex else 32768
            # This workload uses IPv4 MTU 1500, no segmentation offload.
            # Every payload segment holds 1..1460 bytes, including repeats.
            if (received != size or acked != size or sent != size + repeated or
                    not retrans <= repeated <= 1460*retrans or
                    not tx - retrans <= size <= 1460*(tx - retrans) or
                    tx != rx or all_tx != all_rx or tx > all_tx or all_tx >= 2**32):
                raise ValueError(f'TCP counters disagree in round {n}, {label}')
            accounted[direction] += all_tx
            ns = path['tcp'] if duplex else (up, down)[direction]
            result.append(dict(round=n, interface=path['dev'], ifindex=index,
                               session=session['epoch'], revision=session['revision'], generation=session['generation'],
                               phase='simultaneous' if duplex else 'sequential',
                               direction='downstream' if direction else 'upstream',
                               collection_start_ns=split if duplex else begin, collection_end_ns=end if duplex else split,
                               load_duration_ns=ns, payload_bytes=size, bytes_sent=sent, bytes_received=received,
                               bytes_confirmed=acked, bytes_retransmitted=repeated, retransmitted_segments=retrans,
                               data_segments=tx, segments_without_data=all_tx-tx,
                               payload_kbit_s=size * 8_000_000 // ns))
        # DMA also carried at least 1 MTU datagram, 32 echoes, 32 UDP duplex
        # datagrams and 1 DNS packet in each direction. ARP and the handshake
        # stay outside the socket window. Never label the residual as loss.
        if any(count + 66 > total for count, total in zip(accounted, frames, strict=True)):
            raise ValueError(f'TCP and UDP exceed the DMA history in round {n}')
    return result


def main():
    sys.path.insert(0, str(Path(__file__).resolve().parent.parent))
    import offline
    import endpoint_history

    parser = argparse.ArgumentParser(description='Compare the two TCP endpoints and export the values per direction.')
    parser.add_argument('endpoints', type=Path)
    parser.add_argument('--traffic', required=True, type=Path)
    parser.add_argument('--qemu-series', required=True, type=Path)
    parser.add_argument('--csv', action='store_true', help='Print one line per round, phase and direction')
    args = parser.parse_args()
    result = []
    try:
        crc = offline.report()['crc32']
        endpoint_history.read_export(offline.read_local(args.endpoints), crc, offline.read_local(args.traffic),
                                     offline.read_local(args.qemu_series), tcp=result)
        if not result:
            parser.error('The capture needs TCP counters of both endpoints in the v5 or v6 format')
    except (OSError, ValueError, RuntimeError, KeyError, IndexError, RecursionError, zipfile.BadZipFile, zlib.error):
        parser.error('TCP counters, traffic or recoveries missing or not matching')
    if args.csv:
        writer = csv.DictWriter(sys.stdout, result[0], lineterminator='\n')
        writer.writeheader()
        writer.writerows(result)
    else:
        json.dump(dict(source='qemu', physical_trial=False, crc32=crc, measurements=result), sys.stdout, indent=2)
        print()


if __name__ == '__main__':
    main()
