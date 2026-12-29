"""Exercise queue routing and shared rings with memory inputs, on host and MIPS.

Run after openwrt/build.sh with UF_QEMU_MIPS set to qemu-mips-static.
No networking, kernel module loading, hardware I/O or downloads.
"""
import hashlib
import json
import os
import re
from pathlib import Path
import subprocess
import sys
import tempfile

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from common import EXAMPLES, GPON, INCLUDES, TESTS
from test_sequence import verify as verify_sequence


HERE = GPON
WORK = HERE.parents[1] / 'work/uf-wifi-build'


def ours(name):
    return (TESTS/'driver' if name.startswith('test_') else HERE)/name


def without_comments(source):
    return re.sub(r'/\*.*?\*/|//[^\n]*', ' ', source, flags=re.S)


def section(source, start, end):
    pos = source.index(start)
    return source[pos:source.index(end, pos)]


def calibration_types(folder):
    profile = (HERE/'rtl8290_profile.h').read_text()
    (folder/'calibration_types.h').write_text(section(profile, '#define UF_EU_BLOCK', 'struct uf_eu_work {'))


def board_code(folder, source=HERE):
    """The joined owner without its kernel headers. Models stand in for RX2 and the controller."""
    header = (source/'rtl9607c_board.h').read_text()
    (folder/'board_code.h').write_text(
        section(header, 'struct uf_board_config {', 'int uf_board_bind(')
        + (source/'rtl9607c_board.c').read_text().split('#include "rtl9607c_board.h"', 1)[1])


def panel_code(folder, source=HERE):
    """The laser switch without its kernel headers. The test models the owner of the line."""
    (folder/'session_trips.h').write_text(
        section((source/'rtl9607c_controller.h').read_text(), 'enum uf_trip {', 'struct uf_rxtx {'))
    (folder/'panel_code.h').write_text(
        (source/'rtl9607c_panel.c').read_text().split('#include "rtl9607c_panel.h"', 1)[1])


def ponip_code(folder, source=HERE):
    """The packet buffer owner without its kernel headers. The test models registers and memory."""
    header = (source/'rtl9607c_ponip.h').read_text()
    (folder/'ponip_code.h').write_text(
        section(header, '/* Two buffers in DRAM', '#ifdef __KERNEL__\nstruct device;')
        + section(header, '/* The memory belongs to', '#endif'))
    (folder/'ponip_drain.h').write_text(
        section((source/'rtl9607c_drain.h').read_text(), 'static inline int uf_pon_read(', '/* Packet buffer pages'))
    (folder/'ponip_body.h').write_text(
        (source/'rtl9607c_ponip.c').read_text().split('#include "rtl9607c_ponip.h"', 1)[1])


def session_code(folder, source=HERE):
    """The session owner without its kernel headers. The test models the controller."""
    header = (source/'rtl9607c_session.h').read_text()
    (folder/'session_trips.h').write_text(
        section((source/'rtl9607c_controller.h').read_text(), 'enum uf_trip {', 'struct uf_rxtx {'))
    (folder/'session_code.h').write_text(
        section(header, '#define UF_SESSION_CAUSES', '#endif')
        + (source/'rtl9607c_session.c').read_text().split('#include "rtl9607c_session.h"', 1)[1])


def provision_code(folder, source=HERE):
    """The provisioning owner without its kernel headers, with the real plan and route rules."""
    data = (source/'rtl9607c_data.h').read_text()
    (folder/'provision_types.h').write_text(
        section(data, 'enum uf_encryption {', '/* Exclusive, drained, inactive service slots.').replace(
            'static_assert(', '_Static_assert(').replace(' == 136);', ', "size");')
        + section((source/'rtl9607c_qmap.h').read_text(), 'struct uf_qmap_pair {', '/* Zero/zero')
        + section((source/'rtl9607c_data_feedback.h').read_text(), 'struct uf_queue_stage {', '/* The owner supplies only'))
    (folder/'provision_code.h').write_text(
        section((source/'rtl9607c_provision.h').read_text(), 'struct uf_provision {', '#endif')
        + (source/'rtl9607c_provision.c').read_text().split('#include "rtl9607c_provision.h"', 1)[1])


def omcc_rx_code(folder, source=HERE):
    dma = (source/'rtl9607c_dma.h').read_text()
    controller = (source/'rtl9607c_controller.c').read_text()
    header = (source/'rtl9607c_controller.h').read_text()
    (folder/'rx2_clean_body.h').write_text(
        section((source/'rtl9607c_rx2.c').read_text(), 'static inline bool uf_rx2_storage(',
                'static inline bool uf_rx2_attached('))
    (folder/'omcc_rx_types.h').write_text(
        section(header, 'struct uf_rx_layout {', 'struct uf_omcc_ops {')
        + section(dma, 'struct uf_gmac_rx_desc {', '/* Caller owns')
        + section(dma, 'struct uf_gmac_omcc_rx {', 'static inline bool uf_gmac_rx_dimensions('))
    (folder/'omcc_rx_code.h').write_text(
        section(dma, 'static inline void uf_gmac_rx_arm(', '/* Snapshot only')
        + section(dma, 'static inline bool uf_gmac_rx_dimensions(',
                  'static inline struct uf_gmac_omcc_rx *')
        + section(dma, 'static inline void uf_gmac_omcc_rx_wipe(', '/* The GMAC owns this slot')
        + section(controller, 'enum uf_rx_phase {', '/* The descriptor carries no service revision.'))


def omcc_duplex_code(folder):
    """Run the controller's real RX, MIB, reply and completion paths on a RAM ring."""
    dma = (HERE/'rtl9607c_dma.h').read_text()
    data = (HERE/'rtl9607c_data.h').read_text()
    src = (HERE/'rtl9607c_controller.c').read_text()
    header = (HERE/'rtl9607c_controller.h').read_text()
    (folder/'duplex_types.h').write_text(
        section(header, 'struct uf_omcc_packet {', 'struct uf_rx_layout {')
        + section(data, 'struct uf_gmac_omcc_tx {', 'int uf_read_saved_profile(')
        + section(dma, 'struct uf_gmac_rx_desc {', 'static inline void uf_gmac_count('))
    (folder/'duplex_code.h').write_text(
        section(src, 'void uf_omcc_flush(', '/* A successful command is not proof')
        + section(src, 'static void uf_omcc_mark_stale_locked(', '/* IRQ, NAPI completion')
        + section(src, 'int uf_omcc_drain_one(', 'static void uf_omcc_kick(')
        + section(src, 'int uf_omcc_health(', '/* Configure_Port-ID is the sole')
        + section(src, 'static int uf_omcc_rx(', '/* Consume a bounded batch'))
    (folder/'duplex_cutover.h').write_text(
        section(src, 'c->omcc.active = true;', 'err = uf_omcc_health(c);'))


def service_types(folder):
    data = (HERE/'rtl9607c_data.h').read_text()
    dma = (HERE/'rtl9607c_dma.h').read_text()
    (folder/'rx_snapshot.h').write_text(
        section(dma, 'struct uf_gmac_rx_desc {', '/* Caller owns')
        + section(dma, 'static inline int uf_gmac_rx_check(', '/* Ring 2 also routes'))
    (folder/'rx_activity.h').write_text(
        section((HERE/'rtl9607c_rx2.h').read_text(), 'struct uf_rx2_sample {', '/* One binding per exclusive')
        + section((HERE/'rtl9607c_rx2.c').read_text(), 'static void uf_rx2_sample(', '/* RX only.'))
    (folder/'rx_duplex.h').write_text(
        section((HERE/'rtl9607c_rx2.c').read_text(), 'static int uf_rx2_duplex(', 'static inline int uf_rx2_sync('))
    (folder/'queue_observation.h').write_text(
        section(data, 'struct uf_queue_sample {', '/* The controller owns the lower device'))
    (folder/'release_types.h').write_text(
        section(data, 'enum uf_encryption {', 'int uf_tables_install(')
        + section(data, 'struct uf_vlan_bank {', 'static inline u32 uf_vlan_lan_word(')
        + section(data, 'struct uf_pon_provider {', '#endif'))


def uplink_code(folder, source=HERE):
    """The configuration, the owner and nothing of its neighbours."""
    header = (source/'rtl9607c_uplink.h').read_text()
    (folder/'uplink_code.h').write_text(
        section(header, '#define UF_UPLINK_PHASES', '#endif')
        + (source/'rtl9607c_uplink.c').read_text().split('#include "rtl9607c_serdes.h"', 1)[1])


def line_tests(folder, source=HERE):
    """Use the same adapter bodies with a RAM bus, with or without the kernel tree."""
    rxtx = (source/'rtl9607c_rxtx.c').read_text()
    (folder/'lane_code.h').write_text(
        section(rxtx, 'int uf_optics_supply(', '/* The GTC clock')
        + (source/'rtl9607c_lane.c').read_text().split('#include "rtl9607c_lane.h"', 1)[1])
    (folder/'lane_map.h').write_text(
        section((TESTS/'driver/test_reset.c').read_text(), 'int regmap_read(', 'static int downstream_read('))
    (folder/'receiver_code.h').write_text(
        (source/'rtl9607c_receiver.c').read_text().split('#include "rtl9607c_receiver.h"', 1)[1])


def shared_code(folder, registers, driver, dma):
    # Provide just the kernel declarations and functions under test. Keep
    # addresses, size constants and the regmap adapter from the MIPS build.
    source = [
        section(registers, '#define GMAC_IDR0', '/* RX descriptors'),
        section(driver, '#define RX_RING_SIZE', '#define RX_BUF_SIZE'),
        section(dma, 'struct uf_gmac_rx_desc {', '/* Caller owns'),
        section(dma, 'struct uf_gmac_tx_desc {', '/* Only the descriptor array'),
        section(dma, 'struct uf_gmac_omcc_rx {', '/* Only while the management stream'),
        section(dma, '#define UF_GMAC_INGRESS_MAX', 'struct uf_gmac_rx_counts'),
        section(dma, 'enum uf_gmac_field {', '/* Built into the conduit'),
    ]
    (folder/'shared_types.h').write_text(''.join(source))
    (folder/'shared_code.h').write_text(
        section(dma, 'static inline struct uf_gmac_omcc_rx *\nuf_gmac_port_prepare_rx(',
                '/* NAPI owns the current index')
        + section(driver, 'static int rtl960x_gmac_read_ring(', 'static ssize_t uf_gmac_rings_show('))


def prepare(folder):
    stamp = hashlib.sha256()
    for path in (HERE.parent/'sources.sha256', HERE/'dsa.patch', HERE/'linux.patch'):
        stamp.update(path.read_bytes())
    target = WORK / ('uf-wifi-' + stamp.hexdigest()[:16]) / 'drivers/net/ethernet/realtek'
    dma = (HERE/'rtl9607c_dma.h').read_text()
    if any(ours(name).read_bytes() != (target/name).read_bytes()
           for name in ('rtl9607c_dma.h', 'rtl9607c_data.h', 'rtl9607c_queues.h', 'rtl9607c_rx_irq.h', 'test_rx_irq.c')):
        raise ValueError('Rebuild the GMAC overlay before running its test')
    driver = (target/'rtl960x_gmac.c').read_text()
    if any((HERE/adapter).read_bytes() != (directory/adapter).read_bytes()
           for adapter in ('rtl9607c_gmac_irq.h', 'rtl9607c_gmac_rx.h')
           for directory in (target, target.parents[2]/'net/dsa/rtl960x')):
        raise ValueError('Rebuild the GMAC IRQ and DMA owner before running its test')
    owned = (target/'test_gmac_owner.c').read_text()
    opening = section(owned, 'static int rtl960x_gmac_open(', 'static int rtl960x_gmac_stop(')
    stopping = section(owned, 'static int rtl960x_gmac_stop(struct net_device *dev)\n{', 'static int rtl960x_gmac_set_mac_address(')
    if ('uf_gmac_irq_' in driver or 'uf_gmac_rx_prepare(' in driver or
            owned.count('uf_gmac_rx_prepare(') != 1 or 'uf_gmac_port_prepare_rx(' in owned or
            owned.count('uf_gmac_irq_opened(') != 1 or
            owned.count('uf_gmac_irq_stopping(') != 1 or
            not opening.index('request_irq(') < opening.rindex('goto err_free_rx;') <
            opening.index('uf_gmac_irq_opened(') < opening.index('napi_enable(') or
            not stopping.index('uf_gmac_irq_stopping(') < stopping.index('rtl960x_gmac_stop_hw(') <
            stopping.index('free_irq(')):
        raise ValueError('Unexpected GMAC IRQ lifetime in the MIPS driver')
    registers = (target/'rtl960x_gmac.h').read_text()
    shared_code(folder, registers, driver, dma)
    onu = (HERE/'rtl9607c_onu.c').read_text()
    if onu != (target.parents[2]/'net/dsa/rtl960x/rtl9607c_onu.c').read_text():
        raise ValueError('Rebuild the ONU driver before testing service teardown')
    # The logical transfer only needs libc. Compile the same assertions on
    # MIPS without bringing the host NOR parser's libz into the test.
    europa = (HERE/'rtl8290_profile.h').read_text()
    if europa != (target.parents[2]/'net/dsa/rtl960x/rtl8290_profile.h').read_text():
        raise ValueError('Rebuild the Europa overlay before testing calibration')
    (folder/'profile_checks.h').write_text(
        section(europa, '#define UF_EU_BLOCK', 'struct uf_eu_work {')
        + section((TESTS/'driver/test_europa.c').read_text(), 'struct bench {', 'int main('))
    (folder/'route_check.h').write_text(
        section(europa, 'static inline int uf_eu_route(', 'static inline void uf_eu_unpin('))
    controller = (HERE/'rtl9607c_controller.c').read_text()
    header = (HERE/'rtl9607c_controller.h').read_text()
    dsa = target.parents[2]/'net/dsa/rtl960x'
    if any(ours(name).read_bytes() != (dsa/name).read_bytes()
           for name in ('rtl8290_status.c', 'rtl8290_status.h', 'rtl8290_calibration.h', 'test_calibration.c',
                        'rtl8290_transceiver.h', 'test_transceiver.c', 'rtl9607c_supply_gpio.h',
                        'rtl9607c_board.c', 'rtl9607c_board.h', 'rtl9607c_ufwifi.c', 'rtl9607c_ufwifi.h', 'rtl9607c_mac.h',
                        'rtl9607c_serdes.h', 'rtl9607c_uplink.c', 'rtl9607c_uplink.h',
                        'rtl8290_start.h', 'rtl9607c_fiber.c', 'rtl9607c_fiber.h')):
        raise ValueError('Rebuild the optical adapters before testing the shared code')
    calibration_types(folder)
    board_code(folder, dsa)
    status = (dsa/'rtl8290_status.c').read_text()
    (folder/'status_route.h').write_text(
        section(status, '#ifdef CONFIG_MIPS', 'static int uf_status_check('))
    if any(ours(name).read_bytes() != (dsa/name).read_bytes()
           for name in ('rtl9607c_rx_irq.h', 'rtl9607c_rx_ring.h', 'rtl9607c_rx_gate.h',
                        'rtl9607c_omcc_gate.h', 'rtl9607c_drain.h', 'rtl9607c_queues.h', 'rtl9607c_rx2.h',
                        'rtl9607c_rx2.c', 'rtl9607c_data_feedback.h', 'test_rx_ring.c')):
        raise ValueError('Rebuild the ring 2 adapter before running its test')
    if (controller != (dsa/'rtl9607c_controller.c').read_text() or
            header != (dsa/'rtl9607c_controller.h').read_text()):
        raise ValueError('Rebuild the controller before testing ring ownership')
    (folder/'omcc_tx_types.h').write_text(
        section(dma, 'struct uf_gmac_tx_desc {', '/* Deadlines increase')
        + section((dsa/'rtl9607c_service.h').read_text(), 'struct uf_omci_frame {', 'struct uf_omci_retry {')
        + section(header, 'struct uf_omcc_packet {', 'struct uf_rx_layout {'))
    (folder/'omcc_tx_code.h').write_text(
        section(dma, 'static inline bool uf_gmac_pon_tx_returned(', '/* Never skip a busy')
        + section(controller, 'static int uf_omcc_tx_pending(', '/* Recheck the GMAC reservation'))
    omcc_rx_code(folder)
    if any(ours(name).read_bytes() != (dsa/name).read_bytes()
           for name in ('rtl9607c_qmap.h', 'test_qmap.c', 'test_qmap_bus.h',
                        'rtl9607c_gem.h', 'test_gem.c')):
        raise ValueError('Rebuild the GPON scheduler and GEM adapters before testing them')
    service_types(folder)
    (folder/'release_code.h').write_text(
        section(onu, 'static int uf_service_encryption(', 'int uf_onu_check_service(')
        + section(onu, 'enum uf_table_state {', 'static int uf_confirm_grant('))
    rxtx = (HERE/'rtl9607c_rxtx.c').read_text()
    if rxtx != (dsa/'rtl9607c_rxtx.c').read_text():
        raise ValueError('Rebuild the optical controller before testing supply timing')
    (folder/'supply_code.h').write_text(
        section(rxtx, 'int uf_optics_supply(', '/* The GTC clock')
        + section(rxtx, 'static int check_hold(', 'int uf_rxtx_check(')
        + section(rxtx, 'void uf_optics_shutdown(', '/* Stop production'))
    if any(ours(name).read_bytes() != (dsa/name).read_bytes()
           for name in ('rtl9607c_lane.c', 'rtl9607c_lane.h', 'reset_writer.h',
                        'reset_writer.c', 'reset_flow.h', 'rtl9607c_gpon.h')):
        raise ValueError('Rebuild the lane adapter before testing reset interlocks')
    if any(ours(name).read_bytes() != (dsa/name).read_bytes()
           for name in ('rtl9607c_receiver.c', 'rtl9607c_receiver.h', 'rtl9607c_channel.h')):
        raise ValueError('Rebuild the receiver before testing signal qualification')
    line_tests(folder, dsa)
    uplink_code(folder, dsa)


def guest_profile_types(folder):
    (folder/'guest_profile.h').write_text(
        section((TESTS/'vm/tables.h').read_text(), '#define GUEST_ROUTE', '#undef GUEST_ROUTE')
        + section((TESTS/'vm/guest_qmap.h').read_text(), 'static const struct uf_qmap_pair guest_pairs',
                  'static int guest_qmap_faults('))


def verify_guest_profile(command):
    import queue_profile as profile
    doc = profile.load(profile.GUEST)
    # The driver parks on downstream queue 0, since the chip has no queue 3.
    if not (doc['format'] == 'v2' and all(route['idle_ds'] == 0 for route in doc['routes'])):
        raise AssertionError("Unexpected guest scheduler format or idle queue")
    parked = dict(doc, routes=[dict(route, idle_ds=3) for route in doc['routes']])
    try:
        profile.validate_table(parked, doc['crc32'], doc['routes'][0]['tcont'])
    except ValueError:
        pass
    else:
        raise ValueError('A missing downstream queue was accepted')
    record = profile.load(EXAMPLES/'queues.json')
    binding = profile.offline.parse_binding((EXAMPLES/'onu.status').read_bytes())
    profile.check(doc, record, record['crc32'], binding)
    keys = (*profile.LIMITS, *profile.SELECTORS, 'untagged')
    expected = [[*(int(route[k]) for k in keys), *route['vlans']] for route in doc['routes']]
    rows = subprocess.check_output(command, text=True, timeout=10).splitlines()
    if [list(map(int, row.split())) for row in rows] != expected:
        raise ValueError('Guest scheduler selectors do not match the offline profile')
    print(f'Guest scheduler: {len(rows)} compiled routes and selector pairs match the offline profile')
    verify_offers(command, profile, doc)


def verify_offers(command, profile, table):
    """Check the planner against both real selectors, with no table or MMIO writes."""
    wanted = profile.load(EXAMPLES/'olt-profile.json')['service']
    accepted = []
    count = 0

    def compare(doc, request, implicit=False):
        nonlocal count
        count += 1
        try:
            match = profile.select(doc, table['crc32'], request, implicit)
        except ValueError:
            return
        accepted.append(' '.join(map(str, (count, match['route'], match['physical_queue_us'],
                                          match['selector_ds'], match['slot'], match['traffic']))))

    for rx in range(128):
        for tx in range(128):
            compare(table, dict(wanted, sid_rx=rx, sid_tx=tx))
    for vid in range(4096):
        compare(table, dict(wanted, untagged=False, vlans=[vid]))
    first, main, last = table['routes']
    for slot in range(32):
        for local in range(32):
            alternate = dict(table, routes=[first, dict(main, slot=slot, local_us=local), last])
            compare(alternate, wanted)
            compare(alternate, wanted, True)
    actual = subprocess.check_output([*command, '--offers'], text=True, timeout=15).splitlines()
    if count != 22528 or len(accepted) != 1005 or actual != [*accepted, f'total {count}']:
        raise ValueError('OLT plan and driver disagree on a queue offer')
    print(f'OLT plan: {count} offers, {len(accepted)} accepted with matching route, slot and selectors.')


def verify_queue_states(command):
    """Replay all gate and activity values at each point in the captured cycle."""
    sys.path.insert(0, str(HERE.parent))
    try:
        from offline import parse_binding, check_queues, unique
    finally:
        sys.path.pop(0)
    record = json.loads((EXAMPLES/'queues.json').read_bytes(), object_pairs_hook=unique)
    binding = parse_binding((EXAMPLES/'onu.status').read_bytes())
    if record['format'] != 'v3' or len(record['readings']) != 6:
        raise AssertionError("Unexpected queue trace format or length")
    if check_queues(record, record['crc32'], *binding)[1]:
        raise AssertionError("Unexpected issues in known-good queue trace")
    cases = subprocess.check_output([*command, '--states'], text=True, timeout=15).splitlines()
    if len(cases) != 256:
        raise AssertionError('Unexpected number of queue states')
    accepted = 0
    names = ('rx_active', 'tx_active', 'rx_idle', 'tx_idle')
    for index, line in enumerate(cases):
        mask, gated, live, stopped = map(int, line.split())
        if mask != index:
            raise AssertionError(f'Unexpected response at line {line!r}')
        # Each two-bit digit selects 0, 1, invalid or omitted in test_release.c.
        values = {name: (False, True, 2, None)[(mask >> (2*j)) & 3] for j, name in enumerate(names)}
        for i, rc in enumerate((gated, gated, gated, live, live, stopped)):
            rows = record['readings'].copy()
            rows[i] = dict(rows[i], **values)
            try:
                result, issues = check_queues(dict(record, readings=rows), record['crc32'], *binding)
                ok = result['drain_checked'] and not issues
            except ValueError:
                # The JSON reader rejects a non-boolean at the format boundary.
                if 2 not in values.values():
                    raise
                ok = False
            if ok == (rc != 0):
                raise AssertionError((i, mask, rc))
            accepted += ok
    if accepted != 12:
        raise AssertionError('Unexpected number of accepted queue decisions')
    print('Queue trace: 1536 driver decisions match --queues across six phases, 12 accepted')


def main():
    gcc, = WORK.glob('openwrt-toolchain-25.12.6-realtek-rtl838x*/toolchain-mips_*/bin/mips-openwrt-linux-musl-gcc')
    qemu = os.environ.get('UF_QEMU_MIPS')
    if not qemu:
        raise SystemExit('Set UF_QEMU_MIPS to qemu-mips-static.')
    with tempfile.TemporaryDirectory() as tmp:
        folder = Path(tmp)
        prepare(folder)
        guest_profile_types(folder)
        session_code(folder)
        panel_code(folder)
        provision_code(folder)
        ponip_code(folder)
        env = dict(os.environ, STAGING_DIR=str(gcc.parents[1]))
        for compiler, runner in (('cc', []), (gcc, [qemu])):
            binary = folder/'check'
            for source in ('test_shared.c', 'test_core.c', 'test_release.c', 'test_profile.c',
                           'test_optical_route.c', 'test_status_route.c', 'test_supply.c', 'test_supply_gpio.c',
                           'test_calibration.c', 'test_transceiver.c', 'test_start.c', 'test_panel.c', 'test_board.c', 'test_session.c', 'test_provision.c', 'test_ufwifi.c', 'test_mac.c', 'test_uplink.c', 'test_ponip.c', 'test_guest_status.c',
                           'test_lane.c', 'test_receiver.c',
                           'test_route.c', 'test_tcp_stats.c',
                           'test_rx_irq.c', 'test_gmac_owner.c', 'test_rx_ring.c', 'test_qmap.c', 'test_gem.c',
                           'test_queue_profile.c', 'test_management.c',
                           'test_omcc_ring.c', 'test_omcc_tx.c', 'test_omcc_gate.c'):
                subprocess.run([compiler, '-std=c11', '-O2', '-Wall', '-Wextra', '-Werror', '-I', folder, *INCLUDES,
                                *(['-static'] if runner else []), ours(source),
                                *([HERE/'reset_writer.c'] if source == 'test_lane.c' else []), '-o', binary],
                               env=env, check=True, timeout=30)
                if source == 'test_queue_profile.c':
                    verify_guest_profile([*runner, binary])
                    continue
                subprocess.run([*runner, binary], check=True, timeout=15)
                if source == 'test_release.c':
                    verify_queue_states([*runner, binary])
            subprocess.run([compiler, '-std=c11', '-O2', '-Wall', '-Wextra', '-Werror', *INCLUDES,
                            *(['-static'] if runner else []), TESTS/'driver/test_channel.c',
                            HERE/'onu_activation.c', '-o', binary], env=env, check=True, timeout=30)
            subprocess.run([*runner, binary], check=True, timeout=60)
            verify_sequence([*runner, binary])


if __name__ == '__main__':
    main()
