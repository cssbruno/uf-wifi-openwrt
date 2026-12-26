"""Strict counters from the isolated GMAC guest. No raw frames or addresses."""
import re
from scheduler_history import STREAM_ROWS, TX_RESULT


# Fixed coverage of the guest's three integration tests. Their positions
# in the console differ from the compact, contiguous export.
RX_OPS = b'rxops=v1 invalid=20 foreign=16 released=8 blocked=36 attached=4 retired=3 preserved=4 unsafe=28'
STATUS_BUS = b'statusbus=v1 refused=11 conflicts=2 released=3 bound=2 preflight=5 retained=2'
STORAGE = b'rxstorage=v1 bind=4 unbind=10'
INTEGRATION = (RX_OPS, STATUS_BUS, STORAGE)
IRQ_BEGIN = b'Guest checking GMAC IRQ ownership across reopen.'
IRQ_OWNER = b'irqowner=v1 requests=2 foreign=1 stale=11 first=1 next=3'
IRQ_STOP = b'irqstop=v1 attached=3 retained=8 released=3 stops=2 reopened=1 last=6'
IRQ_END = b'Guest verified GMAC RX preparation and service status through shutdown.'
FEEDBACK_BEGIN = b'Guest checking independent RX2 feedback.'
FEEDBACK_END = b'Guest checking management SID isolation.'
TX_BEGIN = b'Guest checking independent OMCC TX feedback.'
# The guest without invented status bits. Ring 2 keeps running between two
# sessions, and its frames are counted as they are dropped.
STREAM_BEGIN = b'Guest checking the rest state of the OMCC TX stream.'
KEPT_BEGIN = b'Guest checking frames in ring 2 while management is down.'
KEPT = b'rxkept=v1 sessions=4 dropped=32 late=4'
KEPT_RX_OPS = b'rxops=v2 invalid=20 foreign=16 released=8 blocked=36 attached=4'
KEPT_STORAGE = b'rxstorage=v2 bind=5 unbind=8'
KEPT_INTEGRATION = (KEPT_RX_OPS, STATUS_BUS, KEPT_STORAGE)


def has_stream(output):
    return (b'txstream=' in output or b'rxkept=' in output or STREAM_BEGIN in output or KEPT_BEGIN in output)


def stream_values(raw):
    drains, returned = counters(raw, b'txstream', b'drains returned', b'v1 refused=6 retained=12 live=4 timeouts=3')
    # Three outages end with an OMCI reply still in the GMAC and two with a
    # data frame in it. Only the drain may bring those five back.
    if returned != 5 or drains <= returned:
        raise RuntimeError('Inconsistent stream drains or returned descriptors')
    return drains, returned


def check_stream(output):
    rows = output.splitlines()
    if has_tx_feedback(output) or has_feedback(output):
        raise RuntimeError('Engine status bits in a guest without them')
    if any(rows.count(marker) != 1 for marker in (STREAM_BEGIN, KEPT_BEGIN, FEEDBACK_END)):
        raise RuntimeError('Missing or repeated stream and ring 2 checkpoints')
    pos = rows.index(STREAM_BEGIN)
    block = rows[pos:pos+5]
    if (len(block) != 5 or not block[1].startswith(b'txstream=') or
            block[2:] != [KEPT_BEGIN, KEPT, FEEDBACK_END] or
            sum(row.startswith(b'rxkept=') for row in rows) != 1):
        raise RuntimeError('Misplaced stream or ring 2 summary')
    stream_values(output)
    return block[1], KEPT


def has_tx_feedback(output):
    return b'txfeedback=' in output or b'Guest checking independent OMCC TX' in output


def tx_values(raw):
    samples, active, busy = counters(raw, b'txfeedback', b'samples active busy',
                                     b'v1 refused=6 stale=10 aliases=2 retained=12 live=4')
    if max(active, busy) >= samples:
        raise RuntimeError('Inconsistent OMCC TX observations')
    return samples, active, busy


def check_tx_feedback(output):
    rows = output.splitlines()
    if rows.count(TX_BEGIN) != 1 or rows.count(FEEDBACK_BEGIN) != 1:
        raise RuntimeError('Missing or repeated OMCC TX feedback checkpoints')
    pos = rows.index(TX_BEGIN)
    if rows.index(FEEDBACK_BEGIN) != pos + 2 or not rows[pos+1].startswith(b'txfeedback='):
        raise RuntimeError('Misplaced OMCC TX feedback')
    tx_values(output)
    return rows[pos+1]


def has_feedback(output):
    return b'rxfeedback=' in output or b'Guest checking independent RX2' in output


def feedback_values(raw):
    status, shape, opened, busy = counters(raw, b'rxfeedback', b'status format open busy',
                                            b'v1 refused=8 retained=20')
    if min(status, shape) < 20 or max(opened, busy) >= status:
        raise RuntimeError('Inconsistent RX2 engine or format observations')
    return status, shape, opened, busy


def check_feedback(output):
    return _check_feedback(output.splitlines())


def _check_feedback(rows):
    if rows.count(FEEDBACK_BEGIN) != 1 or rows.count(FEEDBACK_END) != 1:
        raise RuntimeError('Missing or repeated RX2 feedback checkpoints')
    pos = rows.index(FEEDBACK_BEGIN)
    if rows.index(FEEDBACK_END) != pos + 2 or not rows[pos+1].startswith(b'rxfeedback='):
        raise RuntimeError('Misplaced RX2 feedback summary')
    if sum(line.startswith(b'rxfeedback=') for line in rows) != 1:
        raise RuntimeError('Missing or ambiguous rxfeedback observations')
    feedback_values(rows[pos+1])
    return rows[pos+1]


def has_irq_owner(output):
    return b'irqowner=' in output or b'Guest checking GMAC IRQ ownership' in output


def check_irq_owner(output):
    rows = output.splitlines()
    if (rows.count(IRQ_BEGIN) != 1 or rows.count(IRQ_END) != 1 or
            [r for r in rows if r.startswith(b'irqowner=')] != [IRQ_OWNER]):
        raise RuntimeError('Incomplete GMAC IRQ ownership checks')
    index = rows.index(IRQ_BEGIN)
    if rows[index:index+3] != [IRQ_BEGIN, IRQ_OWNER, IRQ_END]:
        raise RuntimeError('Misplaced GMAC IRQ ownership summary')


def counters(output, name, fields, fixed):
    prefix = name + b'='
    rows = [line for line in output.splitlines() if line.startswith(prefix)]
    pattern = prefix + fixed + b''.join(b' ' + key + rb'=([1-9]\d{0,9})' for key in fields.split())
    row = re.fullmatch(pattern, rows[0]) if len(rows) == 1 else None
    if not row:
        raise RuntimeError(f'Missing or ambiguous {name.decode()} observations')
    values = tuple(map(int, row.groups()))
    if max(values) >= 2**32:
        raise RuntimeError('Counter outside the GMAC guest range')
    return values


def check_rx_irq_history(output):
    values = counters(output, b'rxirq', b'enabled disabled samples ack shared lan', b'v1 refused=2')
    enabled, disabled, samples, ack, shared, lan = values
    if enabled != disabled or samples <= 2 * ack or shared > min(ack, lan):
        raise RuntimeError('Inconsistent GMAC RX mask or IRQ history')
    return values


def check_rx_fence_history(output, kept=False):
    confirmed, = counters(output, b'rxfence', b'confirmed', b'v2 retained=6' if kept else b'v1 retained=6')
    if confirmed < 6:
        raise RuntimeError('Incomplete RX fence history')
    return confirmed


def check_rx_ring_history(output, kept=False):
    values = counters(output, b'rxring', b'writes bases samples',
                      b'v3 probes=22 retained=22 cursor=2' if kept else b'v2 probes=26 retained=26 cursor=2')
    writes, bases, samples = values
    if bases >= min(writes, samples):
        raise RuntimeError('Incomplete GMAC ring 2 publication or readback')
    return values


def check_rx_gate_history(output, kept=False):
    opens, injected, closes = counters(output, b'rxgate', b'opens injected closes',
                                       b'v2 refused=5 stopped=6' if kept else b'v1 refused=5 stopped=6')
    # Nine independent NAPI tests provide an already open channel. Each
    # one requires a real close but is not a command from the gate adapter.
    # A kept ring also starts running in 21 of the fault trials.
    if injected != (30 if kept else 9) or closes != opens + injected:
        raise RuntimeError('Inconsistent GMAC RX gate transitions')
    return opens, injected, closes


def check_rx_owner_history(output):
    values = counters(output, b'rxowner', b'refused retained preopen conflicts rebound', b'v1')
    if values != (20, 14, 5, 2, 1):
        raise RuntimeError('Incomplete GMAC RX2 owner and IRQ checks')
    return values


def header(crc, *, gate=False, owner=False, integrated=False, registration=False, feedback=False, tx=False,
           stop=False, stream=False):
    if not re.fullmatch(r'[0-9a-f]{8}', crc):
        raise ValueError('Invalid RAM CRC32')
    version = (b'v9' if stream else b'v8' if stop else b'v7' if tx else b'v6' if feedback else b'v5' if registration else b'v4' if integrated else
               b'v3' if owner else b'v2' if gate else b'v1')
    return b'gmac=' + version + b' source=qemu crc32=' + crc.encode('ascii')


def check_retirements(fences, bases, failed=28):
    # Every base write follows a successful fence. Each failed access,
    # including either early cursor advance, also requires fenced teardown.
    if fences < bases + failed:
        raise ValueError('Inconsistent GMAC publication and retirement counters')


def check_stop(checks, active, requests):
    # The earlier IRQ checkpoint ends with the service handler.
    # One cold release precedes the two real ndo_stop operations.
    _, _, released, stops, reopened, last = checks
    if released != requests + reopened or stops + 1 != released or last != active + 2 * reopened + 1:
        raise ValueError('Inconsistent GMAC IRQ registration lifetime')


def _numbers(row):
    return tuple(int(field.split(b'=')[1]) for field in row.split()[1:])


def _read_kept(rows):
    """All rows of a guest that keeps ring 2 for the life of the GMAC."""
    fields = [b'txstream', b'omcctx', b'rxkept', b'irqowner', b'rxops', b'statusbus', b'rxstorage',
              b'rxowner', b'rxgate', b'rxirq', b'rxfence', b'rxring', b'irqstop']
    if [row.split(b'=', 1)[0] for row in rows] != fields:
        raise ValueError('Invalid GMAC guest field order')
    tx = STREAM_ROWS[1]
    if rows[1:7] != [tx, KEPT, IRQ_OWNER, *KEPT_INTEGRATION] or rows[12] != IRQ_STOP:
        raise ValueError('Incomplete stream, ring 2, IRQ or storage checks')
    raw = b'\n'.join(rows)
    try:
        stream = stream_values(raw)
        binding = check_rx_owner_history(raw)
        admission = check_rx_gate_history(raw, True)
        irq = check_rx_irq_history(raw)
        fences = check_rx_fence_history(raw, True)
        ring = check_rx_ring_history(raw, True)
    except RuntimeError as exc:
        raise ValueError('Invalid GMAC guest counters') from exc
    check_retirements(fences, ring[1], 24)
    ops, cycles, kept = _numbers(KEPT_RX_OPS), _numbers(tx), _numbers(KEPT)
    # A ring that already runs opens without a write, so the enable bit is
    # written less often than the base. Each recovery finds a full ring of
    # eight late frames, and one more arrives before the new session.
    if (admission[0] > ring[1] or ops[4] > admission[0] or kept != (ops[4], 8 * ops[4], ops[4])
            or stream[0] < cycles[5]):
        raise ValueError('GMAC totals do not cover the RX2 recoveries')
    owner, stop = _numbers(IRQ_OWNER), _numbers(IRQ_STOP)
    check_stop(stop, owner[4], owner[0])
    checks = tuple(n for row in KEPT_INTEGRATION for n in _numbers(row))
    return irq, fences, ring, admission, binding, checks, owner, stream, cycles, kept, stop


def _read_rows(rows, *, gate=False, owner=False, integrated=False, registration=False, feedback=False, tx=False,
               stop=False, stream=False):
    if stream:
        return _read_kept(rows)
    if stop:
        if not rows or rows[-1] != IRQ_STOP:
            raise ValueError('Missing GMAC IRQ release and reopen history')
        previous = _read_rows(rows[:-1], tx=True)
        checks = counters(IRQ_STOP, b'irqstop', b'attached retained released stops reopened last', b'v1')
        requests, _, _, _, active = previous[6]
        check_stop(checks, active, requests)
        return (*previous, checks)
    if tx:
        if len(rows) < 2 or rows[1] != TX_RESULT:
            raise ValueError('Missing OMCC TX gate history')
        try:
            tx_samples = tx_values(rows[0])
            cycles = counters(rows[1], b'omcctx', b'opens closed', b'v1 refused=12 aborted=6 live=4 retained=2')
        except RuntimeError as exc:
            raise ValueError('Invalid OMCC TX feedback') from exc
        rows = rows[2:]
        feedback = True
    if feedback:
        if not rows:
            raise ValueError('Missing RX2 feedback')
        try:
            samples = feedback_values(rows[0])
        except RuntimeError as exc:
            raise ValueError('Invalid RX2 feedback') from exc
        rows = rows[1:]
        registration = True
    if registration:
        if not rows or rows[0] != IRQ_OWNER:
            raise ValueError('Incomplete IRQ registration history')
        rows = rows[1:]
        integrated = True
    if integrated:
        if tuple(rows[:3]) != INTEGRATION:
            raise ValueError('Incomplete RX2, status client or DMA storage checks')
        rows = rows[3:]
        owner = True
    gate = gate or owner
    fields = ([b'rxowner'] if owner else []) + ([b'rxgate'] if gate else []) + [b'rxirq', b'rxfence', b'rxring']
    if [row.split(b'=', 1)[0] for row in rows] != fields:
        raise ValueError('Invalid GMAC guest field order')
    raw = b'\n'.join(rows)
    try:
        irq = check_rx_irq_history(raw)
        fences = check_rx_fence_history(raw)
        ring = check_rx_ring_history(raw)
        if gate:
            admission = check_rx_gate_history(raw)
        if owner:
            binding = check_rx_owner_history(raw)
    except RuntimeError as exc:
        raise ValueError('Invalid GMAC guest counters') from exc
    check_retirements(fences, ring[1])
    if gate:
        if admission[0] > ring[1]:
            raise ValueError('More gate openings than published ring bases')
        if integrated:
            # The three late acknowledgements and four retained LAN
            # events are included in the shared hardware totals.
            ops, bus, storage = (dict(field.split(b'=') for field in row.split()[1:]) for row in INTEGRATION)
            if (int(ops[b'attached']) > admission[0] or int(ops[b'retired']) > irq[4]
                    or int(ops[b'preserved']) > irq[5]):
                raise ValueError('GMAC totals do not cover the RX2 recoveries')
            checks = tuple(int(n) for group in (ops, bus, storage) for n in group.values())
            report = irq, fences, ring, admission, binding, checks
            if registration:
                report = (*report, counters(IRQ_OWNER, b'irqowner', b'requests foreign stale first next', b'v1'))
            if feedback:
                # Every successful layout read samples both words. Each
                # gate opening has a separate admission read. Six DMA
                # retention trials deliberately keep the engine busy.
                status, shape, opened, busy = samples
                if status < ring[2] + admission[0] or shape < ring[2] or opened < admission[0] or busy < 6:
                    raise ValueError('RX2 feedback does not cover the observed service')
                report = (*report, (8, 20, *samples))
                if tx:
                    # In addition to each successful layout check, the
                    # active gate must be observed on every admission.
                    total, active, _ = tx_samples
                    if total < ring[2] + cycles[0] or active < cycles[0]:
                        raise ValueError('OMCC TX samples do not cover readbacks and admissions')
                    return (*report, (6, 10, 2, 12, 4, *tx_samples, *cycles))
            return report
        if owner:
            return irq, fences, ring, admission, binding
        return irq, fences, ring, admission
    return irq, fences, ring


def read_export(raw, crc, *, gate=False, owner=False, integrated=False, registration=False, feedback=False, tx=False,
                stop=False, stream=False):
    rows = raw.split(b'\n')
    options = dict(gate=gate, owner=owner, integrated=integrated, registration=registration, feedback=feedback,
                   tx=tx, stop=stop, stream=stream)
    expected = header(crc, **options)
    if rows[0] != expected or rows[-1] or b'\r' in raw:
        raise ValueError('Invalid GMAC guest header or line endings')
    return _read_rows(rows[1:-1], **options)


def _summary_rows(output):
    rows = output.splitlines()
    end = b'UF_ONU_VM_OK'
    if rows.count(end) != 1 or b'UF_ONU_VM_FAILED' in output:
        raise ValueError('Missing a single guest completion')
    stop = rows.index(end)
    final, selected, integration, tx_rows = [], [], [], []
    for row in rows:
        if row.startswith((b'rxowner=', b'rxgate=', b'rxirq=', b'rxfence=', b'rxring=')):
            selected.append(row)
        elif row.startswith((b'rxops=', b'statusbus=', b'rxstorage=')):
            integration.append(row)
        elif row.startswith(b'irqstop='):
            final.append(row)
        elif row.startswith(b'omcctx='):
            tx_rows.append(row)
    kept = has_stream(output)
    integrated, storage, ops = ((KEPT_INTEGRATION, KEPT_STORAGE, KEPT_RX_OPS) if kept else
                                (INTEGRATION, STORAGE, RX_OPS))
    if kept and not final:
        raise ValueError('Missing GMAC IRQ release and reopen history')
    if b'irqstop=' in output:
        if not (kept or has_tx_feedback(output)) or final != [IRQ_STOP] or not stop or rows[stop-1] != IRQ_STOP:
            raise ValueError('Invalid GMAC stop checkpoint')
        stop -= 1
    if (tuple(integration) != integrated or stop < 10
            or rows[stop-9:stop-7] != [STATUS_BUS, storage]):
        raise ValueError('Missing or misplaced RX2 integration checks')
    # The separately checked GPIO and scheduler summaries sit between the
    # binding and the hardware counters. Never stitch two runs together.
    if (not rows[stop-6].startswith(b'gpio=') or not rows[stop-5].startswith(b'qmap=')
            or selected != [rows[stop-7], *rows[stop-4:stop]]):
        raise ValueError('Missing GMAC summary at guest shutdown')
    ops_index = rows.index(ops)
    prefix = []
    if kept:
        tx = STREAM_ROWS[1]
        try:
            stream, frames = check_stream(output)
        except RuntimeError as exc:
            raise ValueError('Invalid stream or ring 2 checks') from exc
        if (tx_rows != [tx] or
                rows[ops_index-2:ops_index] != [IRQ_END, tx]):
            raise ValueError('Misplaced OMCC TX gate history')
        if IRQ_BEGIN not in rows or rows.index(FEEDBACK_END) >= rows.index(IRQ_BEGIN):
            raise ValueError('Stream checks must precede IRQ registration checks')
        prefix = [stream, tx, frames]
    if has_tx_feedback(output):
        try:
            prefix.extend([check_tx_feedback(output), TX_RESULT])
        except RuntimeError as exc:
            raise ValueError('Invalid OMCC TX feedback checks') from exc
        if (tx_rows != [TX_RESULT] or
                rows[ops_index-2:ops_index] != [IRQ_END, TX_RESULT]):
            raise ValueError('Misplaced OMCC TX gate history')
    if has_feedback(output):
        try:
            prefix.append(_check_feedback(rows))
        except RuntimeError as exc:
            raise ValueError('Invalid RX2 feedback checks') from exc
        if not has_irq_owner(output) or IRQ_BEGIN not in rows or rows.index(FEEDBACK_END) >= rows.index(IRQ_BEGIN):
            raise ValueError('RX2 feedback must precede IRQ registration checks')
    if has_irq_owner(output):
        try:
            check_irq_owner(output)
        except RuntimeError as exc:
            raise ValueError('Invalid GMAC IRQ registration checks') from exc
        if rows.index(IRQ_END) >= ops_index:
            raise ValueError('IRQ registration checks after management teardown')
        return [*prefix, IRQ_OWNER, *integration, *selected, *final]
    return integration + selected


def check_summary(output):
    """Require the same ordered shutdown summary even without --gmac."""
    return _read_rows(_summary_rows(output), integrated=True, registration=has_irq_owner(output),
                      feedback=has_feedback(output), tx=has_tx_feedback(output), stop=b'irqstop=' in output,
                      stream=has_stream(output))


def export(output, crc):
    """Called after validation of the complete guest run and queue trace."""
    rows = _summary_rows(output)
    options = dict(integrated=True, registration=has_irq_owner(output), feedback=has_feedback(output),
                   tx=has_tx_feedback(output), stop=b'irqstop=' in output, stream=has_stream(output))
    _read_rows(rows, **options)
    return b'\n'.join([header(crc, **options), *rows, b''])
