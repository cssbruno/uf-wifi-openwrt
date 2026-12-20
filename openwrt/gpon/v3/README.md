# Monitor GPON v3 em RAM

A v3 usa o [monitor de leitura da v2](../README.md) no Linux 6.18.68. A [imagem de referência](SHA256SUMS) tem 4.117.147 bytes e CRC32 `6d5654a6`. A compilação é local. O rádio começa desligado e o driver não inicia a transmissão óptica.

## Proteções da v3

- A [árvore de dispositivos](uf-wifi-lab.dts) reserva as linhas 0 a 4, 8 e 9 do primeiro banco GPIO. O teste exige a máscara `0x0000031f` calculada pelo kernel.
- O [patch do Linux](linux.patch) permite conferir a máscara sem solicitar uma linha ou definir seu nível. A configuração remove o acesso genérico a GPIO, I²C, seleção de pinos e tabelas do regmap.
- O [verificador](../guarded.py) confere o DTB, a máscara registrada no boot, a ausência das interfaces de acesso direto e o rádio desativado antes de solicitar o diagnóstico.

Essas medidas limitam o acesso por software. A [análise da inicialização](../INICIALIZACAO.md) explica por que o estado físico do transmissor permanece desconhecido. **Mantenha a entrada óptica desconectada. Não grave a flash.**

## Verificação no PC

Depois da [compilação](../../README.md), execute na raiz do repositório.

```sh
python3 -B openwrt/gpon/guarded.py verify
python3 -B openwrt/gpon/features.py
```

## Sessão de bancada

Os comandos de comunicação exigem um UF-WIFI da revisão testada em bancada isolada, uma conexão UART previamente validada, `fuser` e acesso exclusivo ao conversor USB. A configuração usada foi 115200 8N1, sem controle de fluxo. Não alimente a placa pela serial. Não toque na placa exposta energizada.

Defina `UF_SERIAL` com o caminho do seu próprio adaptador em `/dev/serial/by-id/`, confirmado antes do teste. O caminho deve apontar para um dispositivo `ttyUSB`. A escolha da porta é explícita. O carregador não identifica a fiação nem comprova que o equipamento do outro lado é o correto.

O comando `python3 -B openwrt/gpon/guarded.py boot-ram` destina-se exclusivamente ao prompt ocioso `9607C/9603C#` do U-Boot nesta placa. Requer `sb` do lrzsz e confere o carregador, o mapa de memória, o cabeçalho da imagem e o CRC na RAM. Não use esse comando em um console Linux. Um reinício normal sem interromper o U-Boot volta ao sistema da flash.

Com a v3 já em execução, consulte o estado pela serial.

```sh
python3 -B openwrt/gpon/guarded.py status --save
```

O resultado fica em `private/testes/`. O diagnóstico retorna 2 se o MAC não confirmar prontidão ou se as leituras divergirem. Na unidade testada, `RST_DONE=0` e `SOFT_RST=0`. A versão do bloco foi lida, mas o estado óptico permanece indisponível.

- Para testar o serviço local, acrescente `--ubus load` uma vez por boot e `--ubus check` nas consultas seguintes.
- A opção `--ethernet` requer uma única LAN com cabo direto ao PC. Defina `UF_NIC` com o nome da interface Ethernet dedicada. O programa verifica a porta aprendida pela bridge e os endereços IPv6 locais antes dos três pings. Não configura endereços nem altera rotas.

Consulte o [relatório da placa](../RESULTADO.md) e o [inventário do rádio](../RECURSOS.md).
