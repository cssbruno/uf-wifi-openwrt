"""Exercise queue routing and shared rings with memory inputs, on host and MIPS.

Run after openwrt/build.sh with UF_QEMU_MIPS set to qemu-mips-static.
No networking, kernel module loading, hardware I/O or downloads.
"""
import hashlib
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile
from test_sequence import verify as verify_sequence


HERE = Path(__file__).resolve().parent
WORK = HERE.parents[1] / 'work/uf-wifi-build'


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


def rx_retire_body(folder, source=HERE):
    body = (source/'rtl9607c_rx2.c').read_text()
    (folder/'rx2_retire_body.h').write_text(
        section(body, 'int uf_rx2_retire_irq(', '/* The controller passes only itself'))


def service_types(folder):
    data = (HERE/'rtl9607c_data.h').read_text()
    (folder/'queue_observation.h').write_text(
        section(data, 'struct uf_queue_sample {', '/* The controller owns the lower device'))
    (folder/'release_types.h').write_text(
        section(data, 'enum uf_encryption {', 'int uf_tables_install(')
        + section(data, 'struct uf_vlan_bank {', 'static inline u32 uf_vlan_lan_word(')
        + section(data, 'struct uf_pon_provider {', '#endif'))


def line_tests(folder, source=HERE):
    """Use the same adapter bodies with a RAM bus, with or without the kernel tree."""
    rxtx = (source/'rtl9607c_rxtx.c').read_text()
    (folder/'lane_code.h').write_text(
        section(rxtx, 'int uf_optics_supply(', '/* The GTC clock')
        + (source/'rtl9607c_lane.c').read_text().split('#include "rtl9607c_lane.h"', 1)[1])
    (folder/'lane_map.h').write_text(
        section((HERE/'test_reset.c').read_text(), 'int regmap_read(', 'static int downstream_read('))
    (folder/'receiver_code.h').write_text(
        (source/'rtl9607c_receiver.c').read_text().split('#include "rtl9607c_receiver.h"', 1)[1])


def prepare(folder):
    stamp = hashlib.sha256()
    for path in (HERE.parent/'sources.sha256', HERE/'dsa.patch', HERE/'linux.patch'):
        stamp.update(path.read_bytes())
    target = WORK / ('uf-wifi-' + stamp.hexdigest()[:16]) / 'drivers/net/ethernet/realtek'
    dma = (HERE/'rtl9607c_dma.h').read_text()
    if any((HERE/name).read_bytes() != (target/name).read_bytes()
           for name in ('rtl9607c_dma.h', 'rtl9607c_data.h', 'rtl9607c_rx_irq.h', 'test_rx_irq.c')):
        raise ValueError('Rebuild the GMAC overlay before running its test')
    driver = (target/'rtl960x_gmac.c').read_text()
    if any((HERE/adapter).read_bytes() != (directory/adapter).read_bytes()
           for adapter in ('rtl9607c_gmac_irq.h', 'rtl9607c_gmac_rx.h')
           for directory in (target, target.parents[2]/'net/dsa/rtl960x')):
        raise ValueError('Rebuild the GMAC IRQ and DMA owner before running its test')
    owned = (target/'test_gmac_owner.c').read_text()
    opening = section(owned, 'static int rtl960x_gmac_open(', 'static int rtl960x_gmac_stop(')
    stopping = section(owned, 'static int rtl960x_gmac_stop(', 'static int rtl960x_gmac_set_mac_address(')
    if ('uf_gmac_irq_' in driver or 'uf_gmac_rx_prepare(' in driver or
            owned.count('uf_gmac_rx_prepare(') != 1 or 'uf_gmac_port_prepare_rx(' in owned or
            owned.count('uf_gmac_irq_opened(') != 1 or
            owned.count('uf_gmac_irq_stopping(') != 1 or
            not opening.index('request_irq(') < opening.index('goto err_free_rx;') <
            opening.index('uf_gmac_irq_opened(') < opening.index('napi_enable(') or
            not stopping.index('uf_gmac_irq_stopping(') < stopping.index('rtl960x_gmac_stop_hw(') <
            stopping.index('free_irq(')):
        raise ValueError('Unexpected GMAC IRQ lifetime in the MIPS driver')
    registers = (target/'rtl960x_gmac.h').read_text()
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
                'static inline ssize_t uf_gmac_ring_report(')
        + section(driver, 'static int rtl960x_gmac_read_ring(', 'static ssize_t uf_gmac_rings_show('))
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
        + section((HERE/'test_europa.c').read_text(), 'struct bench {', 'int main('))
    (folder/'route_check.h').write_text(
        section(europa, 'static inline int uf_eu_route(', 'static inline void uf_eu_unpin('))
    controller = (HERE/'rtl9607c_controller.c').read_text()
    header = (HERE/'rtl9607c_controller.h').read_text()
    dsa = target.parents[2]/'net/dsa/rtl960x'
    if any((HERE/name).read_bytes() != (dsa/name).read_bytes()
           for name in ('rtl8290_status.c', 'rtl8290_status.h', 'rtl8290_calibration.h', 'test_calibration.c',
                        'rtl8290_transceiver.h', 'test_transceiver.c', 'rtl9607c_supply_gpio.h',
                        'rtl9607c_board.c', 'rtl9607c_board.h')):
        raise ValueError('Rebuild the optical adapters before testing the shared code')
    calibration_types(folder)
    board_code(folder, dsa)
    status = (dsa/'rtl8290_status.c').read_text()
    (folder/'status_route.h').write_text(
        section(status, '#ifdef CONFIG_MIPS', 'static int uf_status_check('))
    if any((HERE/name).read_bytes() != (dsa/name).read_bytes()
           for name in ('rtl9607c_rx_irq.h', 'rtl9607c_rx_ring.h', 'rtl9607c_rx_gate.h',
                        'rtl9607c_omcc_gate.h', 'rtl9607c_tx_feedback.h', 'rtl9607c_rx2.h',
                        'rtl9607c_rx2.c', 'rtl9607c_data_feedback.h', 'test_rx_ring.c')):
        raise ValueError('Rebuild the ring 2 adapter before running its test')
    rx_retire_body(folder, dsa)
    (folder/'rx2_clean_body.h').write_text(
        section((dsa/'rtl9607c_rx2.c').read_text(), 'static inline bool uf_rx2_storage(',
                'static inline bool uf_rx2_attached('))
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
    (folder/'omcc_rx_types.h').write_text(
        section(header, 'struct uf_rx_layout {', 'struct uf_omcc_ops {')
        + section(dma, 'struct uf_gmac_rx_desc {', '/* Caller owns')
        + section(dma, 'struct uf_gmac_omcc_rx {', 'static inline bool uf_gmac_rx_dimensions('))
    (folder/'omcc_rx_code.h').write_text(
        section(dma, 'static inline void uf_gmac_rx_arm(', '/* Snapshot only')
        + section(dma, 'static inline bool uf_gmac_rx_dimensions(',
                  'static inline struct uf_gmac_omcc_rx *')
        + section(dma, 'static inline int uf_gmac_omcc_rx_discard_fenced(', '/* The GMAC owns this slot')
        + section(controller, 'enum uf_rx_phase {', '/* One serialized poller.'))
    if any((HERE/name).read_bytes() != (dsa/name).read_bytes()
           for name in ('rtl9607c_qmap.h', 'test_qmap.c', 'test_qmap_bus.h',
                        'rtl9607c_gem.h', 'test_gem.c')):
        raise ValueError('Rebuild the GPON scheduler and GEM adapters before testing them')
    service_types(folder)
    (folder/'release_code.h').write_text(
        section(onu, 'enum uf_queue_phase {', 'static int uf_service_tables(')
        + section(onu, 'enum uf_table_state {', 'static int uf_confirm_grant('))
    rxtx = (HERE/'rtl9607c_rxtx.c').read_text()
    if rxtx != (dsa/'rtl9607c_rxtx.c').read_text():
        raise ValueError('Rebuild the optical controller before testing supply timing')
    (folder/'supply_code.h').write_text(
        section(rxtx, 'int uf_optics_supply(', '/* The GTC clock')
        + section(rxtx, 'static int check_hold(', 'int uf_rxtx_check(')
        + section(rxtx, 'void uf_optics_shutdown(', '/* Stop production'))
    if any((HERE/name).read_bytes() != (dsa/name).read_bytes()
           for name in ('rtl9607c_lane.c', 'rtl9607c_lane.h', 'reset_writer.h',
                        'reset_writer.c', 'reset_flow.h', 'rtl9607c_gpon.h')):
        raise ValueError('Rebuild the lane adapter before testing reset interlocks')
    if any((HERE/name).read_bytes() != (dsa/name).read_bytes()
           for name in ('rtl9607c_receiver.c', 'rtl9607c_receiver.h', 'rtl9607c_channel.h')):
        raise ValueError('Rebuild the receiver before testing signal qualification')
    line_tests(folder, dsa)


def guest_profile_types(folder):
    (folder/'guest_profile.h').write_text(
        section((HERE/'vm/tables.h').read_text(), '#define GUEST_ROUTE', '#undef GUEST_ROUTE')
        + section((HERE/'vm/guest_qmap.h').read_text(), 'static const struct uf_qmap_pair guest_pairs',
                  'static int guest_qmap_faults('))


def verify_guest_profile(command):
    import queue_profile as profile
    doc = profile.load(profile.GUEST)
    record = profile.load(HERE/'exemplo-filas.json')
    binding = profile.offline.parse_binding((HERE/'exemplo-onu.txt').read_bytes())
    profile.check(doc, record, record['crc32'], binding)
    keys = (*profile.LIMITS, *profile.SELECTORS, 'sem_tag')
    expected = [[*(int(route[k]) for k in keys), *route['vlans']] for route in doc['rotas']]
    rows = subprocess.check_output(command, text=True, timeout=10).splitlines()
    if [list(map(int, row.split())) for row in rows] != expected:
        raise ValueError('Guest scheduler selectors do not match the offline profile')
    print(f'Guest scheduler: {len(rows)} compiled routes and selector pairs match the offline profile')
    verify_offers(command, profile, doc)


def verify_offers(command, profile, table):
    """Check the planner against both real selectors, with no table or MMIO writes."""
    wanted = profile.load(HERE/'exemplo-perfil-olt.json')['servico']
    accepted = []
    count = 0

    def compare(doc, request, implicit=False):
        nonlocal count
        count += 1
        try:
            match = profile.select(doc, table['crc32'], request, implicit)
        except ValueError:
            return
        accepted.append(' '.join(map(str, (count, match['rota'], match['fila_fisica_us'],
                                          match['seletor_ds'], match['slot'], match['trafego']))))

    for rx in range(128):
        for tx in range(128):
            compare(table, dict(wanted, sid_rx=rx, sid_tx=tx))
    for vid in range(4096):
        compare(table, dict(wanted, sem_tag=False, vlans=[vid]))
    first, main, last = table['rotas']
    for slot in range(32):
        for local in range(32):
            alternate = dict(table, rotas=[first, dict(main, slot=slot, local_us=local), last])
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
    record = json.loads((HERE/'exemplo-filas.json').read_bytes(), object_pairs_hook=unique)
    binding = parse_binding((HERE/'exemplo-onu.txt').read_bytes())
    assert record['formato'] == 'v3' and len(record['leituras']) == 6
    assert check_queues(record, record['crc32'], *binding)[1] == []
    cases = subprocess.check_output([*command, '--states'], text=True, timeout=15).splitlines()
    assert len(cases) == 256
    accepted = 0
    names = ('rx_ativo', 'tx_ativo', 'rx_ocioso', 'tx_ocioso')
    for index, line in enumerate(cases):
        mask, gated, live, stopped = map(int, line.split())
        assert mask == index
        # Each two-bit digit selects 0, 1, invalid or omitted in test_release.c.
        values = {name: (False, True, 2, None)[(mask >> (2*j)) & 3] for j, name in enumerate(names)}
        for i, rc in enumerate((gated, gated, gated, live, live, stopped)):
            rows = record['leituras'].copy()
            rows[i] = dict(rows[i], **values)
            try:
                result, issues = check_queues(dict(record, leituras=rows), record['crc32'], *binding)
                ok = result['drenagem_conferida'] and not issues
            except ValueError:
                # The JSON reader rejects a non-boolean at the format boundary.
                assert 2 in values.values()
                ok = False
            assert ok == (rc == 0), (i, mask, rc)
            accepted += ok
    assert accepted == 12
    print('Queue trace: 1536 driver decisions match --filas across six phases, 12 accepted')


def main():
    gcc, = WORK.glob('openwrt-toolchain-25.12.6-realtek-rtl838x*/toolchain-mips_*/bin/mips-openwrt-linux-musl-gcc')
    qemu = os.environ.get('UF_QEMU_MIPS')
    if not qemu:
        raise SystemExit('Set UF_QEMU_MIPS to qemu-mips-static.')
    with tempfile.TemporaryDirectory() as tmp:
        folder = Path(tmp)
        prepare(folder)
        guest_profile_types(folder)
        env = dict(os.environ, STAGING_DIR=str(gcc.parents[1]))
        for compiler, runner in (('cc', []), (gcc, [qemu])):
            binary = folder/'check'
            for source in ('test_shared.c', 'test_core.c', 'test_release.c', 'test_profile.c',
                           'test_optical_route.c', 'test_status_route.c', 'test_supply.c', 'test_supply_gpio.c',
                           'test_calibration.c', 'test_transceiver.c', 'test_board.c', 'test_guest_status.c',
                           'test_lane.c', 'test_receiver.c',
                           'test_route.c', 'test_tcp_stats.c',
                           'test_rx_irq.c', 'test_gmac_owner.c', 'test_rx_ring.c', 'test_qmap.c', 'test_gem.c',
                           'test_queue_profile.c', 'test_management.c',
                           'test_omcc_ring.c', 'test_omcc_tx.c', 'test_omcc_gate.c'):
                subprocess.run([compiler, '-std=c11', '-O2', '-Wall', '-Wextra', '-Werror', '-I', folder,
                                *(['-static'] if runner else []), HERE/source,
                                *([HERE/'reset_writer.c'] if source == 'test_lane.c' else []), '-o', binary],
                               env=env, check=True, timeout=30)
                if source == 'test_queue_profile.c':
                    verify_guest_profile([*runner, binary])
                    continue
                subprocess.run([*runner, binary], check=True, timeout=15)
                if source == 'test_release.c':
                    verify_queue_states([*runner, binary])
            subprocess.run([compiler, '-std=c11', '-O2', '-Wall', '-Wextra', '-Werror',
                            *(['-static'] if runner else []), HERE/'test_channel.c',
                            HERE/'onu_activation.c', '-o', binary], env=env, check=True, timeout=30)
            subprocess.run([*runner, binary], check=True, timeout=60)
            verify_sequence([*runner, binary])


if __name__ == '__main__':
    main()
