"""The four observed grant boundaries and final register accounting in the VM."""
import re

SID_BEGIN = b'Guest checking management SID isolation.'
SID_END = b'Guest checking inactive RX2 memory.'
SID_RESULT = b'sidgate=v2 refused=11 conflicts=1 opens=30 closed=30 shared=188 inactive=15 dropped=1'
TX_RESULT = b'omcctx=v1 refused=12 aborted=6 live=4 retained=2 opens=29 closed=29'
OWNER_BEGIN = b'Guest verified GMAC TX stop and wake, failed doorbell, late reclaim and conduit shutdown.'
OWNER_RESULT = b'queueowner=v1 invalid=24 stale=7 busy=1 aborted=1 claims=4 drops=4 gem=3'
EARLY_FEEDBACK = b'datafeedback=v1 profiles=8 queues=48 gem=48 cycles=3'
DATA_FEEDBACK = (b'datafeedback=v2 profiles=8 queues=48 gem=48 cycles=3 '
                 b'stopped=45 idle=3 live=12 lost=36')
DRAIN_RESULT = b'queuedrain=v1 refused=5 cycles=3 busy=6 idle=7 waits=10 rebound=1'
OWNER_END = b'Guest verified exclusive scheduler ownership across three service recoveries.'
# The guest first had status bits for idle engines, which no source says that
# the chip has. The second set comes from the guest that models the valid bit,
# the drain and the page count instead. There the valid bit is the admission,
# so every open command that arrives also opens the stream.
ENGINE_ROWS = (SID_RESULT, TX_RESULT, DATA_FEEDBACK, DRAIN_RESULT)
STREAM_ROWS = (b'sidgate=v3 refused=11 conflicts=1 opens=29 closed=29 shared=188 inactive=15 dropped=1',
               b'omcctx=v2 refused=12 aborted=6 live=4 retained=3 opens=29 closed=29',
               b'datafeedback=v3 profiles=4 queues=48 gem=48 cycles=3 stopped=45 idle=3 live=12 lost=36',
               b'queuedrain=v2 refused=5 cycles=3 busy=6 idle=7 waits=10 rebound=1')


def has_stream(output):
    return b'txstream=' in output or b'sidgate=v3 ' in output


def result_rows(stream):
    return STREAM_ROWS if stream else ENGINE_ROWS


def _header(crc, sid_gate=False, data=False, drain=False, stream=False):
    if not re.fullmatch(r'[0-9a-f]{8}', crc):
        raise ValueError('Invalid image CRC')
    version = b'v5' if stream else b'v4' if drain else b'v3' if data else b'v2' if sid_gate else b'v1'
    return b'queues=' + version + b' source=qemu crc32=' + crc.encode('ascii')


def _check(rows):
    # Before the first reprovisioning, after provisioning again, after
    # LOS recovery and at the end of the grant/retirement fault matrix.
    milestones = [(7, 5, 4), (11, 8, 8), (12, 9, 9), (254, 97, 250)]
    if len(rows) != 5 or rows[:-1] != [
            f'scheduler=v1 generation={g} installed={i} restored={r}'.encode('ascii')
            for g, i, r in milestones]:
        raise ValueError('Unexpected GPON scheduler generation or ownership history')
    row = re.fullmatch(rb'qmap=v1 refused=18 aborted=4 writes=([1-9]\d{0,9}) opened=([1-9]\d{0,9}) '
                       rb'closed=([1-9]\d{0,9}) restored=([1-9]\d{0,9})', rows[-1])
    if not row:
        raise ValueError('Missing GPON queue map observations')
    writes, opened, closed, restored = map(int, row.groups())
    # Three further recoveries. One additional TX command reached the
    # device before reporting failure and never made the service live.
    # The last checkpoint still holds generation 254. It must be
    # restored as well as the three replacement grants before unload.
    if (opened != milestones[-1][1] + 3 + 1 or closed != opened or restored != milestones[-1][2] + 1 + 3 or
            writes != 4 * restored + opened + closed):
        raise ValueError('Inconsistent GPON queue map lifecycle')
    return milestones, (writes, opened, closed, restored)


def _rows(output):
    # A plausible series pasted together at shutdown cannot establish
    # when each grant was still held. Bind it to the controller events.
    windows = (
        (b'Guest verified bounded reservation retries,', b'Controller events verified.'),
        (b'Guest verified eight TO1 boundaries ', b'Guest entered O5 after three withheld '),
        (b'Recovery signal during guard ', b'Recovery signal after guard '),
        (b'Guest verified O5 recovery after LOS,', b'Guest verified conflicting encryption,'),
        (b'gpio=', b'rxgate='),
    )
    markers = tuple(marker for pair in windows for marker in pair) + (b'scheduler=', b'qmap=')
    rows = [line for line in output.splitlines() if line.startswith(markers)]
    if len(rows) != 3 * len(windows) or any(
            not rows[3*i].startswith(start) or not rows[3*i+2].startswith(end)
            for i, (start, end) in enumerate(windows)):
        raise ValueError('GPON queue map outside the expected service phase')
    return rows[1::3]


def _sid_totals(rows, totals, stream=False):
    if rows != list(result_rows(stream)[:2]):
        raise ValueError('Incomplete SID command or independent TX feedback')
    sid, engine = [tuple(int(field.split(b'=')[1]) for field in line.split()[1:]) for line in rows]
    # With a separate engine, one management enable reached the command word
    # only. Separately, one data write changed neither data gate.
    if (sid[2] != sid[3] or engine[4] != engine[5] or sid[2] != engine[4] + (not stream)
            or sid[4] + sid[5] != totals[1] + totals[2] + sid[6]):
        raise ValueError('Inconsistent management and data SID totals')
    return sid, engine


def _sid_rows(output, totals, stream):
    # SID_END and omcctx= also occur together in pre-SID RX2 histories.
    if b'sidgate=' not in output and SID_BEGIN not in output:
        return []
    markers = (b'scheduler=', SID_BEGIN, b'sidgate=', SID_END, b'omcctx=', b'qmap=')
    selected = [row for row in output.splitlines() if row.startswith(markers)]
    if (len(selected) != 9 or not selected[3].startswith(b'scheduler=') or selected[4] != SID_BEGIN
            or selected[6] != SID_END or not selected[8].startswith(b'qmap=')):
        raise ValueError('Misplaced SID gate history')
    rows = [selected[5], selected[7]]
    _sid_totals(rows, totals, stream)
    return rows


def _data_totals(rows, *, drain=False, stream=False):
    _, _, engine, drained = result_rows(stream)
    if rows != [OWNER_RESULT, engine] + ([drained] if drain else []):
        raise ValueError('Incomplete data engine or scheduler ownership history')
    owner, data = [tuple(int(field.split(b'=')[1]) for field in line.split()[1:]) for line in rows[:2]]
    # The aborted claim also returns its reservation. Every completed
    # recovery must reject all 16 faults at both public entry points.
    if (owner[4] != owner[5] or owner[4] != owner[3] + data[3] or owner[6] != data[3]
            or data[1] != 16 * data[3] or data[2] != data[1]
            or data[4] + data[5] != 16 * data[3] or data[5] != data[3]
            or data[6] + data[7] != 16 * data[3] or data[6] != 4 * data[3]):
        raise ValueError('Inconsistent queue and GEM observation history')
    if drain:
        counts = tuple(int(field.split(b'=')[1]) for field in rows[2].split()[1:])
        _, cycles, busy, idle, waits, rebound = counts
        if cycles != data[3] or busy + idle != waits + cycles or idle != 2 * cycles + rebound:
            raise ValueError('Inconsistent data queue drain history')
        return owner, data, counts
    return owner, data


def _data_rows(output, sid, stream):
    drain = b'queuedrain=' in output
    if b'datafeedback=' not in output:
        if drain:
            raise ValueError('Queue drain without data engine observations')
        return []
    rows = output.splitlines()
    _, _, engine, drained = result_rows(stream)
    sample = EARLY_FEEDBACK if EARLY_FEEDBACK in rows else engine
    block = [OWNER_BEGIN, OWNER_RESULT, sample] + ([drained] if drain else []) + [OWNER_END]
    markers = (OWNER_BEGIN, b'queueowner=', b'datafeedback=', b'queuedrain=', OWNER_END)
    selected = [row for row in rows if row.startswith(markers)]
    if not sid or selected != block or (drain and sample == EARLY_FEEDBACK) or (stream and not drain):
        raise ValueError('Missing or repeated data engine observations')
    start = rows.index(OWNER_BEGIN)
    end = start + len(block)
    if (rows[start:end] != block or start <= rows.index(sid[1])
            or not any(rows[i].startswith(b'qmap=') for i in range(end, len(rows)))):
        raise ValueError('Misplaced data engine observations')
    # Early captures reported the three cycles only on the console.
    # Preserve their queues=v2 export, which has no state matrix.
    if sample == EARLY_FEEDBACK:
        return []
    _data_totals(selected[1:-1], drain=drain, stream=stream)
    return selected[1:-1]


def check_guest(output):
    try:
        progress, totals = _check(_rows(output))
        stream = has_stream(output)
        _data_rows(output, _sid_rows(output, totals, stream), stream)
        return progress, totals
    except ValueError as exc:
        raise RuntimeError(str(exc)) from exc


def export(output, crc):
    """Call only after validating the complete guest against the image."""
    rows = _rows(output)
    stream = has_stream(output)
    sid = _sid_rows(output, _check(rows)[1], stream)
    data = _data_rows(output, sid, stream)
    if stream and len(data) != 3:
        raise ValueError('Missing data engine observations')
    return b'\n'.join([_header(crc, bool(sid), bool(data), len(data) == 3, stream), *rows, *sid, *data, b''])


def read_export(raw, crc, *, sid_gate=False, data=False, drain=False, stream=False):
    rows = raw.split(b'\n')
    if rows[0] != _header(crc, sid_gate, data, drain, stream) or rows[-1] or b'\r' in raw:
        raise ValueError('Invalid scheduler export header or line endings')
    drain = drain or stream
    if data or drain:
        offset = -6 if drain else -5
        progress, totals = _check(rows[1:offset])
        return (progress, totals, *_sid_totals(rows[offset:offset+2], totals, stream),
                *_data_totals(rows[offset+2:-1], drain=drain, stream=stream))
    if sid_gate:
        progress, totals = _check(rows[1:-3])
        return progress, totals, *_sid_totals(rows[-3:-1], totals)
    return _check(rows[1:-1])
