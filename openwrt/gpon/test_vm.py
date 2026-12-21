"""Opt-in native pon0 test. No host module loading, disks or guest NICs."""
import os
from pathlib import Path
import re
import shutil
import subprocess
import tempfile

from monitor import HERE
from mips_tools import extract_tools


def run(*args, **opts):
    return subprocess.run(args, check=True, **opts)


def run_guest(lab):
    kernel = os.environ.get('UF_GUEST_KERNEL', os.uname().release)
    if not re.fullmatch(r'[A-Za-z0-9._+-]+', kernel):
        raise ValueError('Expected a local kernel release name')
    module = lab/'module'
    module.mkdir()
    for source in ('rtl9607c_onu.c', 'onu_identity.h', 'onu_activation.h', 'onu_storage.h',
                   'rtl9607c_controller.c', 'rtl9607c_controller.h', 'rtl9607c_rxtx.c', 'rtl9607c_irq.c',
                   'onu_activation.c', 'rtl9607c_gpon.h', 'rtl9607c_data.h', 'rtl9607c_tables.c',
                   'rtl9607c_ploam.h', 'rtl9607c_channel.h', 'rtl9607c_service.h', 'rtl9607c_mib.h',
                   'vm/fixture.c', 'vm/tables.h'):
        shutil.copy(HERE/source, module)
    (module/'Makefile').write_text('obj-m += onu_lab.o\nonu_lab-y := fixture.o rtl9607c_controller.o '
                                  'rtl9607c_irq.o rtl9607c_rxtx.o rtl9607c_onu.o rtl9607c_tables.o onu_activation.o\n')
    run('make', '-s', '-C', f'/lib/modules/{kernel}/build', f'M={module}', 'modules')

    root = lab/'root'
    for directory in ('dev', 'proc', 'sys', 'bin', 'tmp', 'mips'):
        (root/directory).mkdir(parents=True)
    run('cc', '-Os', '-Wall', '-Werror', '-o', root/'init', HERE/'vm/init.c')
    run('cc', '-Os', '-Wall', '-Werror', '-o', root/'traffic', HERE/'vm/traffic.c')
    run('cc', '-Os', '-Wall', '-Werror', '-o', root/'ip-test', HERE/'vm/ip.c')
    libs = run('ldd', root/'init', stdout=subprocess.PIPE, text=True).stdout
    for name in re.findall(r'(/[^\s]+) \(0x', libs):
        dest = root/name.lstrip('/')
        dest.parent.mkdir(exist_ok=True, parents=True)
        shutil.copy(name, dest)
    for tool in ('ash', 'ip', 'cat', 'tr', 'awk', 'grep'):
        (root/'bin'/tool).symlink_to('/init')
    extract_tools(root/'mips')
    shutil.copy(os.environ['UF_QEMU_MIPS'], root/'qemu')
    for path in (module/'onu_lab.ko', HERE/'vm/verify.sh', HERE/'uf-gpon'):
        shutil.copy(path, root)

    archive = lab/'initramfs.cpio'
    entries = ''.join(str(f.relative_to(root))+'\n' for f in root.rglob('*'))
    with archive.open('wb') as dest:
        run('cpio', '-o', '-H', 'newc', '--owner=0:0', cwd=root, input=entries.encode(), stdout=dest)
    result = run('qemu-system-x86_64', '-machine', 'pc,accel=tcg', '-cpu', 'max',
                 '-m', '512M', '-smp', '2', '-nographic', '-nodefaults', '-serial', 'stdio',
                 '-nic', 'none', '-no-reboot', '-kernel', f'/boot/vmlinuz-{kernel}',
                 '-initrd', archive, '-append', 'console=ttyS0 quiet rdinit=/init panic=-1',
                 timeout=240, stdin=subprocess.DEVNULL, stdout=subprocess.PIPE)
    print(result.stdout.decode(errors='replace'))
    if (b'UF_ONU_VM_OK' not in result.stdout.splitlines()
            or b'Guest pon0 RX/TX verified' not in result.stdout
            or b'Guest detected VLAN 600 only on the active data stream.' not in result.stdout
            or b'Expired service blocked.' not in result.stdout
            or b'Controller events verified.' not in result.stdout
            or b'Guest GTC verified activation, O5 management, allocation and GEM provisioning.' not in result.stdout
            or b'Guest verified both baseline OMCI replies and independent priority retries.' not in result.stdout
            or b'Guest GTC reactivated with the edited serial and rejected stale grants.' not in result.stdout
            or b'Guest verified two distinct serial templates, 13 FIFO messages and registration batch.' not in result.stdout
            or b'Guest verified table programming and rollback on a changed assignment.' not in result.stdout
            or b'Guest verified OMCI deletion, stale retry rejection and service restoration.' not in result.stdout
            or b'Guest verified Auto, bench lockout and MIB discovery.' not in result.stdout
            or b'Guest verified the dedicated OMCC stream, isolation and fourteen scheduled replies.' not in result.stdout
            or result.stdout.count(b'Guest pon0 IP passed: ARP, UDP 1472 and TCP 32768 bytes each way.') != 2
            or b'Guest closed pon0 on withdrawal through the controller FIFO.' not in result.stdout
            or b'Guest verified seven urgent ACKs and blocked retry after a full queue.' not in result.stdout
            or b'Guest verified threaded GTC IRQ, automatic serial slot and hardware request history.' not in result.stdout
            or b'Guest retired all 20 IRQ and activation faults without a second submission.' not in result.stdout
            or any(s in result.stdout for s in (b'WARNING: CPU:', b'BUG:', b'Oops:', b'Kernel panic'))):
        raise RuntimeError('Guest verification failed')


if __name__ == '__main__':
    with tempfile.TemporaryDirectory() as directory:
        run_guest(Path(directory))
