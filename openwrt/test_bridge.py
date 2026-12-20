"""Run only inside scripts/test.sh --bridge. Hardware interfaces stay outside."""
import json
import os
from pathlib import Path
import subprocess
import tempfile

import image
from mips_tools import extract_tools


def links():
    return json.loads(subprocess.check_output(['ip', '-j', 'link', 'show'], timeout=5))


def address():
    devices = {dev['ifname']:dev for dev in links()}
    if set(devices) != {'lo','br-lan'} or 'UP' not in devices['br-lan']['flags']:
        raise RuntimeError('Unexpected interfaces in the guest')
    return devices['br-lan']['address']


def exercise(lab):
    root = lab/'guest'
    root.mkdir()
    extract_tools(root)
    for directory in ('var/run', 'root', 'sys/class/net/br-lan/bridge', 'proc',
                      'etc/config', 'usr/share/uf-wifi'):
        (lab/directory).mkdir(parents=True)
    for i in range(1,5):
        port = lab/f'sys/class/net/lan{i}'
        port.mkdir()
        (port/'carrier').write_text('0\n')
    for name in ('etc/config/wireless','usr/share/uf-wifi/wireless'):
        (lab/name).write_bytes((image.WIFI/'wireless').read_bytes())
    (lab/'proc/mounts').write_text('tmpfs / tmpfs rw 0 0\n')

    # Model only the board filesystem. BusyBox ip makes the actual change
    # in this private network. Inject the kernel's new address for readback.
    program = (image.HERE/'uf-id').read_text()
    for prefix in ('/sys/', '/usr/', '/etc/', '/var/', '/proc/', '/root/'):
        program = program.replace(prefix, str(lab)+prefix)
    shim = r"""
ip() {
    "$QEMU" -L "$GUEST" "$GUEST/busybox" ip "$@" || return 1
    /usr/bin/ip -o link show dev br-lan |
        awk '{for(i=1;i<NF;i++) if ($i=="link/ether") print $(i+1)}' > "$net/br-lan/address"
}
"""
    program = program.replace('set -eu',shim+'set -eu')
    qemu = os.environ['UF_QEMU_MIPS']
    cmd = [qemu,'-L',root,root/'busybox','ash','-c',program,'uf-id']
    env = dict(os.environ, QEMU=qemu, GUEST=str(root))

    def run(action, value=''):
        (lab/'sys/class/net/br-lan/address').write_text(address()+'\n')
        result = subprocess.run([*cmd,action,'lan-mac'],env=env,input=value+'\n',
                                text=True,capture_output=True,timeout=5)
        if result.returncode:
            raise RuntimeError(result.stderr)

    original = address()
    for _ in range(2):
        previous = address()
        candidate = '02:' + os.urandom(5).hex(':')
        run('set',candidate)
        if address() != candidate or address() == previous:
            raise RuntimeError('Bridge override did not match')
    run('clear')
    if address() != original:
        raise RuntimeError('Bridge restoration did not match')
    print('Verified two MAC changes and restoration on a running isolated Linux bridge.')


def main():
    parent = os.environ.get('UF_PARENT_NET')
    if (not parent or os.getuid() != 0 or parent == os.readlink('/proc/self/ns/net')
            or [d['ifname'] for d in links()] != ['lo']):
        raise SystemExit('Use bash scripts/test.sh --bridge from an unprivileged account.')
    subprocess.run(['ip','link','add','br-lan','type','bridge'],check=True,timeout=5)
    subprocess.run(['ip','link','set','br-lan','up'],check=True,timeout=5)
    with tempfile.TemporaryDirectory() as folder:
        exercise(Path(folder))


if __name__ == '__main__':
    main()
