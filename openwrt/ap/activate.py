#!/usr/bin/env python3
"""Ativa o UFiber-AP na imagem de RAM deste projeto, sem registrar a senha."""
import hashlib
import os
import re
import stat
import subprocess

from boot import Console, HERE, serial_device, require, serial_port

SHELL = b'root@uf-wifi-ram:~# '
ASK = b'Senha WPA2 de 12 a 63 caracteres (letras, numeros, _ ou -): '
KEYFILE = HERE.parents[1] / 'private' / 'UFiber-AP.txt'


def read_wifi_key(path):
    with os.fdopen(os.open(path, os.O_RDONLY | os.O_NOFOLLOW | os.O_NONBLOCK), 'rb') as f:
        meta = os.fstat(f.fileno())
        require(stat.S_ISREG(meta.st_mode) and meta.st_uid == os.getuid() and
                not (meta.st_mode & 0o077) and meta.st_size < 4096,
                'Confira o proprietário e as permissões do arquivo privado.')
        matches = re.findall(rb'^Wi-Fi password  ([A-Za-z0-9_-]{12,63})$', f.read(4096), re.M)
        require(len(matches) == 1, 'A senha Wi-Fi local não está no formato esperado.')
        return matches[0]


def activate(c):
    def run(command, timeout=4):
        os.write(c.fd, command + b'\r')
        response = c.receive(timeout, SHELL)
        require(response.endswith(SHELL), 'Confira o console Linux do UF-WIFI.')
        return response

    initial = c.receive(0.6)
    require(b'U-Boot' not in initial and b'9607C/9603C#' not in initial and
            b'login:' not in initial, 'Use somente após o boot da imagem AP em RAM.')
    run(b'', 6)
    info = run(b'cat /proc/device-tree/model; echo; uname -r')
    require(b'Ubiquiti UFiber WiFi (UF-WIFI) AP RAM' in info and b'6.18.68' in info,
            'Sistema diferente do esperado.')
    # Only activate the unmodified, initially disabled radio profile.
    hashes = run(b'sha256sum /usr/bin/uf-ap /etc/config/wireless')
    for local, remote in [('uf-ap', '/usr/bin/uf-ap'), ('wireless', '/etc/config/wireless')]:
        digest = hashlib.sha256((HERE / local).read_bytes()).hexdigest()
        require((digest + '  ' + remote).encode() in hashes,
                'O perfil ou o controlador mudou. Confira o estado pelo console.')
    require(b'MT7603, dados basicos de calibracao e br-lan encontrados.' in run(b'uf-ap check'),
            'Confira a calibração, a bridge e o rádio com uf-check.')
    key = read_wifi_key(KEYFILE)
    os.write(c.fd, b'uf-ap on\r')
    prompt = c.receive(6, ASK)
    require(prompt.endswith(ASK), 'O rádio não solicitou a senha. Confira o país BR.')
    os.write(c.fd, key + b'\r')
    del key
    result = c.receive(23, SHELL)
    require(result.endswith(SHELL) and b'UFiber-AP ativo com WPA2-CCMP na br-lan.' in result
            and b'type AP' in result and b'channel 1 (2412 MHz)' in result,
            'Não foi possível confirmar o ponto de acesso. Consulte uf-check e iw dev.')
    print('UFiber-AP ativo em RAM, BR, canal 1, WPA2-CCMP.')
    for i in range(1, 5):
        data = run(f'cat /sys/class/net/lan{i}/carrier'.encode())
        state = re.search(rb'\r?\n([01])\r?\n', data)
        require(state, 'Confira o estado das portas com uf-check.')
        print(f'lan{i}', 'com sinal' if state[1] == b'1' else 'sem sinal')


def main():
    device = serial_device()
    require(re.fullmatch('/dev/ttyUSB[0-9]+', str(device)), 'Adaptador inesperado.')
    require(subprocess.run(['fuser', '-s', device]).returncode == 1, 'Porta ocupada.')
    with serial_port(device, transmit=True) as fd, open(os.devnull, 'wb') as no_log:
        activate(Console(fd, no_log))


if __name__ == '__main__':
    main()
