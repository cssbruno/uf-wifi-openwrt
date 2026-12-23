# UF-WIFI rev. A · Verificação de serviço e recuperação

**RAM 5ea9a3a5 · 22 de dezembro de 2026** · [Backlog das 29 pendências](../../BACKLOG.md) · [Roteiro](../../ROADMAP.md)

A nova imagem passou na recompilação e nos testes em software. O controlador virtual retomou o serviço após quatro falhas. A conexão GPON física continua sem comprovação. Não houve acesso à serial, à flash ou a uma OLT real. A última versão instalada conhecida é `9c457380`. No último ensaio de RAM documentado na placa, com `fc70664e`, a via óptica estava desligada. **Mantenha a fibra desconectada.**

## Estado do serviço GPON

O [driver da ONU](../gpon/rtl9607c_onu.c) recebe do provedor uma observação do estado de criptografia do GEM, separada da declaração feita pelo agendador. A leitura precisa corresponder à sessão, revisão, geração, ONU-ID, Alloc-ID, GEM e aos identificadores de fluxo RX e TX. O controlador verifica a validade da geração antes e depois da leitura. Uma geração retirada não pode ser aceita em uma nova tentativa.

O [dispositivo virtual](../gpon/vm/tables.h) fornece a observação usada nos ensaios. O código confere a amostra após programar as tabelas, após publicar o serviço antes de liberar o enlace e ao revalidar o serviço. O teste repetiu as 15 falhas abaixo nos três momentos, totalizando **45 casos de rejeição**.

| O que mudou | Casos por momento |
| --- | ---: |
| Sessão, revisão ou geração | 3 |
| ONU-ID, Alloc-ID, GEM, SID de RX ou SID de TX | 5 |
| Estado desconhecido, divergente ou fora do domínio | 3 |
| Erro de leitura, geração expirada durante a consulta, leitura parcial ou retorno positivo inválido | 4 |

Sem leitor, um estado conhecido é recusado. O estado desconhecido continua disponível para diagnóstico como `criptografado=?`, e a comparação permanece pendente. Em outro ensaio, o leitor virtual confirmou estado ativo e depois mudou apenas o estado observado. O controlador retirou o serviço. A placa ainda precisa de uma fonte independente dessa leitura. Nenhum teste comprovou criptografia de tráfego na fibra.

## IPv4, DMA e LAN

O [teste no kernel virtual](../gpon/vm/verify.sh) manteve IPv4 em `pon0` e nas VIDs 0, 202, 303, 600 e 4083 durante uma mudança OMCI. O driver recusou a concessão sem etiqueta até a remoção do último endereço da interface principal. Cada VLAN ficou bloqueada enquanto conservava IPv4 da sessão anterior. A limpeza em outra interface com o mesmo VID não liberou a VLAN da ONU. A substituição por uma interface nova e a configuração estática após a limpeza funcionaram. O diagnóstico `uf-gpon wan` continua específico da VLAN 600.

O ensaio registrou 44 entradas em O5, incluindo 38 tentativas com falhas no canal de gerenciamento. Houve nove vencimentos de TO1 e seis falhas de interrupção no roteiro virtual. O teste verificou nove descritores antigos de gerenciamento, nove descartes de TX de dados, quatro falhas simuladas de DMA de dados, 60 quadros RX antigos, quatro tentativas sem serviço e 18 rejeições de entrada. A simulação não estabelece o formato nem a temporização do GMAC físico.

Nas 11 rodadas de IP, os 352 datagramas UDP de 1.024 bytes voltaram. Foram transferidos 32.768 bytes TCP por sentido em cada rodada. As medianas de ida e volta variaram de 0,048 a 0,202 ms e os percentis 95 de 0,143 a 0,426 ms. A taxa agregada da carga TCP foi 19,05 Mbit/s de envio e 81,36 Mbit/s de recepção. Os tempos incluem o escalonamento do emulador. Não servem como referência de desempenho da fibra.

Na [bridge isolada](../test_bridge.py), o primeiro teste falhou na LAN2 ao enviar um quadro logo após a reativação, sem aguardar confirmação de encaminhamento. A rotina agora aguarda o estado de encaminhamento e o enlace ativo antes de enviar. Quatro portas virtuais e uma interface Ethernet que representa o AP receberam cinco concessões DHCP. Nos 20 caminhos direcionados, os 480 quadros de 64, 512 e 1.514 bytes chegaram em ordem, sem cópias em outras portas ou na PON. A associação por rádio permanece pendente.

## Validação local

O ZIP de recuperações (`artifacts/QEMU-5ea9a3a5.zip`) contém somente os quatro registros v4 da execução. O [verificador](../offline.py) do kit extraído retornou 0 para a série e para cada arquivo isolado. As oito leituras ativas concordaram com o perfil fictício em modo claro. O cliente MIPS recebeu oito concessões DHCP na VLAN 600.

| Falha simulada | Sessão | Geração | TX pendente na falha | RX descartado sem serviço | IPv4 residual |
| --- | --- | --- | ---: | ---: | ---: |
| Perda de sinal | 101 → 102 | 11 → 12 | 1 | 1 | 1 |
| Perda de confirmação da alimentação | 102 → 103 | 72 → 73 | 1 | 1 | 1 |
| Perda de isolamento | 103 → 104 | 73 → 74 | 1 | 1 | 1 |
| Supervisão vencida | 104 → 105 | 74 → 75 | 1 | 1 | 1 |

A geração avançou de 12 a 72 durante ensaios adicionais de concessão na sessão 102. A falha de alimentação simulou a perda de uma confirmação elétrica com o controlador ainda ligado. Um corte de energia real exigiria outro boot e outro registro de evidências.

| Verificação | Resultado |
| --- | --- |
| Recompilação local | Imagem, DTB e manifesto idênticos. Persiste o aviso `unit_address_vs_reg` de `/soc`. A tradução e as 23 regiões de registradores passaram na verificação estrutural. |
| Suíte completa e rápida | 215 e 193 testes aprovados. Há sobreposição entre as suítes. |
| Programas MIPS emulados | 38 testes aprovados, incluindo LuCI. O kernel convidado que exercita o driver é x86-64. |
| [Perfil OMCI](../omci_profile.py) | 13 pedidos fictícios em dez classes. Os testes comparam máscaras de leitura e larguras com o código C. Ordem, conteúdo e aceitação pela OLT continuam em aberto. |
| [Medições ópticas](../measurements.py) | Exemplo fictício com erros máximos de 0,3 dB em RX e 0,2 dB em TX, já com incerteza. As faixas seguem o [guia](https://dl.ui.com/qsg/UF-WIFI/UF-WIFI_EN.html) e a [ficha técnica](https://techspecs.ui.com/uisp/fiber/ufiber-wifi?s=us) do UF-WIFI. As tolerâncias do exemplo não valem como calibração. |
| [Diagnóstico LAN](../gpon/link_check.py) | Amostras artificiais nas duas pontas cobrem troca de interface, oscilação do enlace, erros, descartes e respostas duplicadas. O teste de `--portas` reuniu quatro relatórios artificiais. A rotina detecta portas ausentes ou repetidas, troca de imagem, perda de respostas e divergência entre a máscara de enlace e a porta identificada. O verificador sinaliza enlace forçado, porta inativa e velocidades fora das opções de 10, 100 e 1.000 Mbit/s do [guia da Ubiquiti](https://dl.ubnt.com/qsg/UF-WIFI/UF-WIFI_BR.html). Uma falha Ethernet preserva os dados ópticos já lidos. A placa atual ainda não forneceu essas amostras. |
| Kit | Duas gerações idênticas. Manifesto e 54 arquivos conferidos na cópia extraída. |

## Cobertura por item

A tabela distingue a verificação parcial do aceite de bancada. Os registros correspondem ao [CSV](../../BACKLOG.csv) e aos critérios do [backlog](../../BACKLOG.md). Em 27 itens há evidências locais de preparação, simulação ou teste de software. Os outros dois exigem acesso ao console ou um ciclo de reinício da placa. Nenhum item foi encerrado por simulação.

| Pendência | Evidência desta rodada |
| --- | --- |
| [GPON-01](../../BACKLOG.md#gpon-01) | Sem tentativa de acesso à porta serial. |
| [GPON-02](../../BACKLOG.md#gpon-02) | PC · O leitor manteve o aviso de byte inválido e o prompt em dados de teste. |
| [GPON-03](../../BACKLOG.md#gpon-03) | PC · Reconstrução idêntica e CRC do carregamento em RAM conferido por simulação. |
| [GPON-04](../../BACKLOG.md#gpon-04) | PC · 23 regiões de registradores, GPIO, rádio e configuração sem MTD conferidos na imagem. |
| [GPON-05](../../BACKLOG.md#gpon-05) | PC e MIPS emulado · Leituras artificiais, serviço ubus e respostas do LuCI conferidos. |
| [GPON-06](../../BACKLOG.md#gpon-06) | LAN virtual · 20 caminhos e 480 quadros após retorno. Quatro relatórios artificiais passaram na conferência. |
| [GPON-07](../../BACKLOG.md#gpon-07) | Sem reinício nem alteração da versão instalada. |
| [GPON-08](../../BACKLOG.md#gpon-08) | Código local · Parâmetros do script arquivado identificados em check_init.py. A revisão física segue desconhecida. |
| [GPON-09](../../BACKLOG.md#gpon-09) | QEMU · Perda de alimentação ou de inibição e bloqueio após desligamento incerto exercitados. |
| [GPON-10](../../BACKLOG.md#gpon-10) | QEMU · Leituras SMBus do RTL8290 simulado e oito falhas de barramento exercitadas. |
| [GPON-11](../../BACKLOG.md#gpon-11) | QEMU · Confirmação da alimentação, preparação controlada da via e sete falhas de partida exercitadas. |
| [GPON-12](../../BACKLOG.md#gpon-12) | PC · Potências fictícias com erro máximo de 0,3 dB em RX e 0,2 dB em TX. Limites e LOS conferidos. |
| [GPON-13](../../BACKLOG.md#gpon-13) | QEMU · 24 falhas após reset recusadas antes de O2. Referência física pendente. |
| [GPON-14](../../BACKLOG.md#gpon-14) | Simulação em CPU · Sequência de clock e reset com controles artificiais conferida. |
| [GPON-15](../../BACKLOG.md#gpon-15) | QEMU · Alarmes LOS, LOF e LOM e cinco falhas de rota de interrupção exercitados. |
| [GPON-16](../../BACKLOG.md#gpon-16) | QEMU · DMA misto Ethernet e OMCI, metadados, recepção de 1.980 bytes e seis falhas de configuração testados. |
| [GPON-17](../../BACKLOG.md#gpon-17) | QEMU · Saturação de NAPI, interrupções simultâneas, duas corridas de reativação e parada simuladas. |
| [GPON-18](../../BACKLOG.md#gpon-18) | QEMU · 4.096 entradas de VLAN, cinco verificações de portas e 20 falhas de barramento exercitadas. |
| [GPON-19](../../BACKLOG.md#gpon-19) | PC · Perfil de teste fictício conferido. A OLT real ainda não foi identificada. |
| [GPON-20](../../BACKLOG.md#gpon-20) | PC · Formato de registro testado com atenuação e capacidade de medir rajadas declaradas em dados fictícios. |
| [GPON-21](../../BACKLOG.md#gpon-21) | QEMU · 44 entradas em O5, incluindo 38 ensaios de falha do canal de gerenciamento. |
| [GPON-22](../../BACKLOG.md#gpon-22) | PC · Solicitação simulada em O5, falha do provedor e tratamento sem repetição testados. Método real indefinido. |
| [GPON-23](../../BACKLOG.md#gpon-23) | PC e QEMU · 13 pedidos OMCI em dez classes e formatos básico e estendido exercitados. |
| [GPON-24](../../BACKLOG.md#gpon-24) | QEMU · 45 falhas de leitura do GEM recusadas e oito leituras virtuais em modo claro conferidas. |
| [GPON-25](../../BACKLOG.md#gpon-25) | QEMU · 352 de 352 respostas UDP e 32.768 bytes TCP por sentido nas 11 rodadas. |
| [GPON-26](../../BACKLOG.md#gpon-26) | QEMU e MIPS emulado · Oito concessões DHCP na VLAN 600 e bloqueio de IPv4 antigo em pon0 e cinco VLANs. |
| [GPON-27](../../BACKLOG.md#gpon-27) | QEMU · Quatro falhas e recuperações conferidas individualmente e em sequência sem divergências. |
| [GPON-28](../../BACKLOG.md#gpon-28) | Bridge isolada · A interface que substitui o AP trocou 192 quadros em oito caminhos. Rádio sem ensaio físico. |
| [GPON-29](../../BACKLOG.md#gpon-29) | PC · Kit reproduzível, hashes e registros verificados. Os 29 critérios de bancada continuam abertos. |

## Arquivos locais

| Arquivo | Bytes | SHA-256 |
| --- | ---: | --- |
| `openwrt/UF-WIFI-RAM.uImage` no kit desta versão | 4.131.575 | `cd14e6989b63e0440254b2d35b3fa7a24fc5aa0b16f53fd5c5d183af791ea4f3` |
| `openwrt/UF-WIFI.dtb` no kit desta versão | 9.511 | `165a7f1f481afd0eafda51b4c2d3cef7c5157bd3b8fd56f674b59fbac6335b9c` |
| Kit de RAM (`artifacts/UF-WIFI-RAM-5ea9a3a5.zip`) | 4.243.322 | `dc922e23af29320c32e73cf5de57739b23b2e20092836bd6d58bc1940a01c08f` |
| Quatro recuperações (`artifacts/QEMU-5ea9a3a5.zip`) | 10.915 | `cee58699e6309a5a6ed65f9d66a389ecc32d11803f61db1e2782ff2b6a116c1e` |

Para repetir as comparações na raiz do repositório, use os arquivos da mesma versão.

```sh
python3 -B openwrt/offline.py --serie-qemu openwrt/history/artifacts/QEMU-5ea9a3a5.zip --json
python3 -B openwrt/offline.py --perfil-omci openwrt/gpon/exemplo-perfil-omci.json --json
python3 -B openwrt/offline.py --medicoes openwrt/gpon/exemplo-medicoes.json --json
```

A [documentação de testes](../README.md) descreve as dependências de compilação, MIPS e QEMU. Para gerar outra série, use `python3 -B openwrt/gpon/test_vm.py --recoveries nova-serie.zip` com um nome ainda livre. O [guia de bancada](../gpon/BANCADA.md) explica os campos e os limites das comparações.

O [guia do modelo](https://dl.ui.com/qsg/UF-WIFI/UF-WIFI_EN.html) e a [ficha da família UFiber](https://dl.ui.com/ds/uf_gpon.pdf#page=13) especificam as interfaces e as faixas de potência. Esses documentos não confirmam a revisão da peça nem a polaridade elétrica de TXDIS e TXPWR da unidade de bancada. A integração física continua condicionada à identificação do transceptor, ao controle de alimentação e bloqueio de TX, à confirmação da via e do MAC, à integração das filas e interrupções do GMAC e à validação com OLT autorizada. Os testes locais não alteram o estado das 29 verificações de bancada.
