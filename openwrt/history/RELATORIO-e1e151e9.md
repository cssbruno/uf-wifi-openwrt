# UF-WIFI rev. A · Proteção do transceptor e aplicação do perfil

**RAM e1e151e9 · 22 de dezembro de 2026** · [Backlog](../../BACKLOG.md) · [Roteiro](../../ROADMAP.md) · [Matrizes de preparação](../../PREPARO.md)

O controlador verifica o cliente I²C antes de solicitar energia, reserva o segmento durante a leitura dos indicadores e exige a contagem de bytes de cada etapa da aplicação do perfil. Os testes usaram o PC, MIPS emulado e um kernel x86 em uma máquina virtual sem rede externa. **Os dois mestres I²C permanecem desativados no DTB. Mantenha a fibra desconectada.**

A última imagem instalada conhecida é `9c457380`. O ensaio físico registrado para `fc70664e` encontrou a via óptica desligada. Não houve acesso à placa, à serial física, à flash ou a uma OLT nesta rodada. Faltam a identificação elétrica da revisão, a tradução dos blocos para o componente, os sinais de proteção independentes, o controle físico da via e a integração das filas e interrupções com o hardware.

## O que mudou nas etapas 09 a 11

| Ponto de verificação | Comportamento implementado | Evidência desta rodada |
| --- | --- | --- |
| Antes de pedir energia | O [controlador](../gpon/rtl9607c_controller.c) obtém referências para o cliente registrado e o adaptador correspondente. Confere endereço, capacidade de leitura e disponibilidade do segmento sem transferir dados. | O [adaptador virtual](../gpon/vm/fixture.c) recusou endereço incorreto, cliente removido, referência de barramento fornecida pelo chamador e adaptador sem a operação exigida. Nenhum desses casos pediu energia. |
| Rota da placa | O [código MIPS](../gpon/rtl8290_profile.h) exige o mestre e o canal presentes, habilitados e ligados entre si. Se o cliente tiver um nó na árvore, confere o vínculo, o endereço e a disponibilidade. | O [teste de rota](../gpon/test_optical_route.c) executou a condição da compilação MIPS no PC e no emulador. Cada ambiente rejeitou 30 alterações em dispositivos e propriedades sintéticos. Essa verificação não identifica a peça montada. |
| Leituras de estado | Em cada grupo, o controlador reserva o segmento sem esperar, lê os dois indicadores e repete em ordem inversa. Verifica inibição, alimentação e prazo antes de cada byte. Libera o segmento em cada saída. | Sete disputas em pontos diferentes, incluindo a verificação inicial, e 24 conclusões SMBus positivas inválidas interromperam as tentativas. O teste conferiu referências, bloqueios e ausência de nova sessão. |
| Aplicação de A0, A2, A4 e APC | O retorno de `stage` deve ser 256, 256, 125 ou 3 bytes lógicos conforme o bloco. Uma contagem errada interrompe a sequência e invalida o estado parcial. A releitura independente percorre os blocos nos dois sentidos. | No [teste compartilhado](../gpon/test_profile.c), cada arquitetura rejeitou 640 contagens inferiores e quatro superiores. O QEMU interrompeu uma aplicação parcial em cada bloco antes de iniciar a releitura. |
| Encerramento | A [parada](../gpon/rtl9607c_rxtx.c) libera as referências do cliente e do adaptador mesmo se a remoção de energia ficar inconclusiva. Uma falha de encerramento persistente impede nova associação. | A última consulta no convidado permaneceu em `guard=blocked last=shutdown phase=0 trips=192`. O contador inclui os ensaios anteriores da mesma inicialização. |

O proprietário da placa continua responsável por impedir a remoção do dispositivo durante o uso. As referências mantêm os objetos vivos. O prazo das operações precisa incluir as tentativas internas do adaptador. O caminho protegido exige que os sinais de inibição e de alimentação funcionem sem depender do mesmo barramento. A [compilação](../build.sh) verifica as dependências I²C dos objetos e a direção, o endereço e os comandos da única operação SMBus prevista.

### Comparação de registros locais

O [comparador](../measurements.py) recebeu quatro tentativas fictícias com 30 eventos. A opção `--protecao` verifica o histórico de `guard`, o retorno da alimentação, a inibição contínua declarada e a ordem dos eventos. Usa a incerteza declarada para os dois extremos de cada intervalo. Identifica tempos ausentes, intervalos ambíguos, contador saturado e falhas inconsistentes. Os limites do exemplo são inventados e não têm validade elétrica.

```sh
python3 -B openwrt/offline.py --protecao openwrt/gpon/exemplo-protecao.json --json
python3 -B openwrt/offline.py --trafego openwrt/gpon/exemplo-trafego.json --serie-qemu openwrt/history/artifacts/QEMU-e1e151e9.zip --json
python3 -B scripts/check_backlog.py --artefatos
```

## Validação local

| Ambiente | Resultado |
| --- | --- |
| Imagem | Compilação local e duas reconferências idênticas. Kernel MIPS de 9.265.664 bytes, 459 entradas no initramfs e DTB de 9.511 bytes. Continua o aviso herdado `unit_address_vs_reg` em `/soc`. |
| PC | 244 testes na suíte completa e 222 na rápida. As duas incluem casos em comum. Os seis novos testes do comparador exercitam os 30 eventos, os limites, o histórico e a interface de linha de comando. |
| PC e MIPS emulado | O [teste compartilhado](../gpon/test_shared.py) verificou o perfil óptico, a rota, os anéis e as filas. Testou 97 bits relevantes, 16.384 pares de SIDs, 4.096 IDs de VLAN e 19 casos de retirada em cada arquitetura. |
| OMCI | As sequências de 13 e 42 solicitações foram conferidas nas duas arquiteturas. O teste maior leu as dez linhas da MIB básica e as onze da estendida. O teste também verificou 12 ordens de operação, 20 recusas previstas e as repetições. |
| MIPS e bridge isolada | Os 38 testes passaram. As interfaces virtuais entregaram 480 quadros sequenciais e 1.920 nas duas matrizes simultâneas. O par Ethernet usado no lugar do rádio mede o caminho da bridge. |
| QEMU | A execução completa terminou com `UF_ONU_VM_OK`. Foram 39 novos casos de rejeição na proteção óptica, 51 entradas automáticas em O5, 45 casos de falha no canal de gerenciamento, 45 no estado GEM e 76 nas filas de dados. São contagens de eventos distintos no modelo. |
| Kit | As duas gerações do ZIP foram idênticas. A conferência após extração validou os 63 arquivos e repetiu as comparações dos exemplos. |

A primeira tentativa parou na conferência do histórico da proteção. Os casos novos haviam deixado `profile` como última falha, enquanto o roteiro conferia a falha de interrupção ao final do grupo. A ordem dos blocos foi ajustada para manter a checagem de interrupção. O teste completo foi repetido desde a inicialização. Os tempos e o ZIP abaixo pertencem somente à execução concluída.

### Retenção do anel de gerenciamento

O [teste do anel RX](../gpon/test_omcc_ring.c) executou as funções de publicação, releitura e retirada do controlador com memória local. As duas arquiteturas percorreram os nove tamanhos de anel aceitos pelo modelo, de 8 a 2.048 posições. Em cada posição, uma conclusão simulada entre as duas leituras do bit de posse foi detectada. Foram 4.088 conclusões tardias por arquitetura. O teste também recusou cada uma das 128 alterações de um bit na configuração e a omissão de cada um dos quatro campos, inclusive quando se esperava zero.

Após falha de publicação, falha de leitura e publicação bem-sucedida, o teste tentou retirar o anel com outro proprietário, com o processamento de recepção ainda associado e com a parada sem confirmação. Nos nove casos os bytes dos descritores e dos buffers permaneceram iguais e a reutilização foi recusada. O teste verificou a limpeza após a confirmação da parada. Esse modelo exercita a ordem das chamadas. A coerência de memória e o comportamento do motor DMA real continuam pendentes.

O Clang executou seis testes em C com AddressSanitizer e UndefinedBehaviorSanitizer no PC sem apontar erros. O ambiente inicial impediu a conferência de vazamentos. Uma nova execução dos seis testes dentro de um Bubblewrap com rede isolada e fontes somente para leitura passou com o LeakSanitizer ativo.

### Tráfego no convidado

As 11 rodadas entregaram 352 de 352 ecos UDP de 1.024 bytes, com 14 consultas DNS e oito concessões DHCP na VLAN 600. O teste IPv4 confirmou MTU de 1.500 bytes, entrega de 1.472 bytes úteis UDP e recusa local de 1.473 com fragmentação proibida. O teste TCP sequencial transferiu 32.768 bytes por sentido em cada rodada. No simultâneo, cada sentido transferiu 26.624 bytes UDP e 131.072 bytes TCP.

| Rodada | Interface | Sessão / geração | DNS | Eco p50 em ms | Eco p95 em ms | UDP simultâneo por sentido em Mbit/s | TCP simultâneo por sentido em Mbit/s |
| ---: | --- | ---: | ---: | ---: | ---: | ---: | ---: |
| 1 | `pon0` | 2 / 9 | 1 | 0,047 | 0,102 | 15,685 | 99,167 |
| 2 | `pon0.600` | 2 / 9 | 4 | 0,048 | 0,111 | 16,183 | 92,428 |
| 3 | `pon0.303` | 2 / 9 | 1 | 0,050 | 0,128 | 19,364 | 82,936 |
| 4 | `pon0.600` | 2 / 10 | 1 | 0,053 | 0,140 | 67,417 | 99,316 |
| 5 | `pon0` | 2 / 10 | 1 | 0,047 | 0,126 | 88,926 | 141,055 |
| 6 | `pon0.600` | 108 / 11 | 1 | 0,049 | 0,148 | 9,004 | 127,482 |
| 7 | `pon0.600` | 109 / 12 | 1 | 0,049 | 0,120 | 9,369 | 122,850 |
| 8 | `pon0.600` | 109 / 151 | 1 | 0,048 | 0,130 | 16,307 | 91,936 |
| 9 | `pon0.600` | 110 / 152 | 1 | 0,046 | 0,112 | 10,515 | 136,820 |
| 10 | `pon0.600` | 111 / 153 | 1 | 0,049 | 0,095 | 32,522 | 95,752 |
| 11 | `pon0.600` | 112 / 154 | 1 | 0,095 | 0,438 | 14,066 | 75,717 |

Esses tempos incluem a execução emulada e a resposta do par virtual. Não estimam a latência nem a capacidade da fibra.

### Retomadas verificadas

| Falha simulada | Rodadas | Sessão | Geração | Fechamento em ms | Retomada em s |
| --- | --- | --- | --- | ---: | ---: |
| Sinal | 6 → 7 | 108 → 109 | 11 → 12 | 2,518 | 9,884 |
| Alimentação | 8 → 9 | 109 → 110 | 151 → 152 | 2,605 | 9,872 |
| Isolamento | 9 → 10 | 110 → 111 | 152 → 153 | 2,008 | 10,497 |
| Prazo de supervisão | 10 → 11 | 111 → 112 | 153 → 154 | 1,859 | 10,487 |

Os dois intervalos começam no pedido de falha. O primeiro termina com a interface inativa e o segundo com a troca UDP de 1.472 bytes após o retorno. Em cada falha havia um descritor TX pendente, um quadro descartado sem serviço e um endereço IPv4 ainda presente. A nova geração exige a retirada do endereço anterior. As quatro leituras individuais coincidiram com a série. O comparador aceitou os pares originais de `bd2e7550` e `e1e151e9` e rejeitou os dois cruzamentos entre as versões.

### Retomada da bridge virtual

| Interface | Encaminhamento em ms | DHCP em ms | Troca simultânea em ms |
| --- | ---: | ---: | ---: |
| lan1 | 4,894 | 27,471 | 27,567 |
| lan2 | 5,393 | 24,256 | 24,366 |
| lan3 | 5,552 | 27,234 | 27,298 |
| lan4 | 5,801 | 22,260 | 22,378 |
| ap0 | 5,571 | 28,395 | 28,511 |

## Artefatos

| Arquivo | Bytes | SHA-256 |
| --- | ---: | --- |
| `openwrt/UF-WIFI-RAM.uImage` no kit desta versão | 4134375 | `782ec694c18104b319afbc10c5d98ddf653e1c2f3a28ad468bebefafd358a1fa` |
| `openwrt/UF-WIFI.dtb` no kit desta versão | 9511 | `165a7f1f481afd0eafda51b4c2d3cef7c5157bd3b8fd56f674b59fbac6335b9c` |
| `artifacts/UF-WIFI-RAM-e1e151e9.zip` | 4270860 | `123282b9820818c9fdacd7132602b614ea6228396bad3effb37b913ba64f47ac` |
| `artifacts/QEMU-e1e151e9.zip` | 10966 | `05daf354e8c9b633ca35e30d8798e7af4c029841a8a6a660f9ce3ca1e92bc9c6` |
| [gpon/exemplo-trafego.json](../gpon/exemplo-trafego.json) | 19605 | `225a4da558ed196d3d09415cdd25cc3e7b755cfdcfaaae511f900151571e26ca` |
| [gpon/exemplo-protecao.json](../gpon/exemplo-protecao.json) | 3931 | `c5ed7597fc0d8e5fb8fb2dce02bd9bb747d37dfee640a35ee7de2c0207051119` |

O SHA-256 das notas do kernel é `edc373e1c04c89e0546e4a0f4192587eb7c0e20701c0c6dfc6f1048a1a9d3f9d`. O kit contém o registro de tráfego. O ZIP de recuperação é separado para conferir se os arquivos pertencem à mesma execução.

## Cobertura por item

Cada linha resume a evidência de software disponível. Os critérios físicos permanecem abertos no [backlog](../../BACKLOG.md).

| ID | Resultado |
| --- | --- |
| [GPON-01](../../BACKLOG.md#gpon-01) | PC · Diagnóstico com adaptador simulado distinguiu permissão negada, porta ocupada e ferramenta ausente. Nenhuma porta real foi consultada. |
| [GPON-02](../../BACKLOG.md#gpon-02) | PC · O leitor manteve o aviso de byte inválido e o prompt em dados de teste. |
| [GPON-03](../../BACKLOG.md#gpon-03) | PC · Reconstrução idêntica e CRC do carregamento em RAM conferido por simulação. |
| [GPON-04](../../BACKLOG.md#gpon-04) | PC · 23 regiões de registradores, rota do GMAC0 até a CPU 9, GPIO, rádio e configuração sem MTD conferidos na imagem. |
| [GPON-05](../../BACKLOG.md#gpon-05) | PC e MIPS emulado · Três leituras simuladas, oito combinações dos seletores e textos do LuCI conferidos. Troca de inicialização recusada. |
| [GPON-06](../../BACKLOG.md#gpon-06) | LAN virtual · Quatro LANs e um par Ethernet para o AP recuperaram DHCP e tráfego. A bridge entregou 480 quadros sequenciais e 1.920 nas duas matrizes simultâneas. |
| [GPON-07](../../BACKLOG.md#gpon-07) | PC · Registros fictícios antes, em RAM e depois do retorno comparados. Nenhum reinício físico. |
| [GPON-08](../../BACKLOG.md#gpon-08) | Código local · Parâmetros do script arquivado identificados em check_init.py. A revisão física segue desconhecida. |
| [GPON-09](../../BACKLOG.md#gpon-09) | PC e QEMU · O comparador verificou 30 eventos fictícios de proteção. O controlador virtual bloqueou nova partida após desligamento incerto. |
| [GPON-10](../../BACKLOG.md#gpon-10) | PC e MIPS emulado · 30 combinações inválidas de dispositivos e propriedades recusadas. QEMU · Quatro vínculos I²C inválidos, sete disputas pelo segmento e 24 conclusões SMBus inválidas recusadas. |
| [GPON-11](../../BACKLOG.md#gpon-11) | PC e MIPS emulado · 644 contagens de aplicação inválidas recusadas em cada arquitetura. QEMU · Quatro aplicações parciais interrompidas antes da releitura. |
| [GPON-12](../../BACKLOG.md#gpon-12) | PC · Potências fictícias com erro máximo de 0,3 dB em RX e 0,2 dB em TX. Limites e LOS conferidos. |
| [GPON-13](../../BACKLOG.md#gpon-13) | QEMU · 24 falhas após reset recusadas antes de O2. Referência física pendente. |
| [GPON-14](../../BACKLOG.md#gpon-14) | Simulação em CPU · Sequência de clock e reset com controles artificiais conferida. |
| [GPON-15](../../BACKLOG.md#gpon-15) | QEMU · Alarmes LOS, LOF e LOM e cinco falhas de rota de interrupção exercitados. |
| [GPON-16](../../BACKLOG.md#gpon-16) | PC e MIPS emulado · As 97 alterações de bits cobertas pelas máscaras foram detectadas. QEMU exercitou tráfego misto, metadados OMCI e RX de 1.980 bytes. |
| [GPON-17](../../BACKLOG.md#gpon-17) | PC e MIPS emulado · 4.088 conclusões tardias, 128 alterações de configuração e nove casos de retenção por arquitetura. QEMU · IRQ simultânea, NAPI e parada simulada. |
| [GPON-18](../../BACKLOG.md#gpon-18) | QEMU · Quatro ofertas fora do perfil, 76 falhas de leitura das filas e três reservas incorretas recusadas. PC e MIPS emulado · 19 casos de retirada por arquitetura. |
| [GPON-19](../../BACKLOG.md#gpon-19) | PC · As três rotas fictícias do arquivo de filas coincidiram com a tabela em C do convidado. Perfil real da OLT pendente. |
| [GPON-20](../../BACKLOG.md#gpon-20) | PC · Formato de registro testado com atenuação e capacidade de medir rajadas declaradas em dados fictícios. |
| [GPON-21](../../BACKLOG.md#gpon-21) | QEMU · 51 entradas em O5, incluindo 45 ensaios de falha do canal de gerenciamento. |
| [GPON-22](../../BACKLOG.md#gpon-22) | PC · Solicitação simulada em O5, falha do provedor e tratamento sem repetição testados. Método real indefinido. |
| [GPON-23](../../BACKLOG.md#gpon-23) | PC e MIPS emulado · Os 13 e os 42 pedidos OMCI coincidiram com o código C. As 12 ordens de criação e retirada e as 20 recusas previstas foram conferidas por arquitetura. |
| [GPON-24](../../BACKLOG.md#gpon-24) | PC e QEMU · Correspondência de filas por geração, 45 falhas de leitura do GEM recusadas e oito observações virtuais em modo claro conferidas. |
| [GPON-25](../../BACKLOG.md#gpon-25) | QEMU · 352 de 352 ecos UDP e MTU IPv4 de 1.500 bytes. Nas 11 rodadas, cada sentido transferiu 32.768 bytes TCP em sequência e 131.072 no teste simultâneo. |
| [GPON-26](../../BACKLOG.md#gpon-26) | QEMU e MIPS emulado · Oito concessões na VLAN 600 e 14 consultas DNS com origem e interface de retorno confirmadas. IPv4 antigo bloqueado em pon0 e cinco VLANs. |
| [GPON-27](../../BACKLOG.md#gpon-27) | QEMU · Quatro retiradas e retomadas cronometradas. Vínculos, WAN e contadores das rodadas coincidiram com a série de recuperação. O ZIP da execução anterior foi recusado. |
| [GPON-28](../../BACKLOG.md#gpon-28) | Bridge isolada · O par Ethernet do AP participou de 192 quadros sequenciais e 768 nas matrizes simultâneas. DHCP e tráfego voltaram após a queda. Rádio sem ensaio físico. |
| [GPON-29](../../BACKLOG.md#gpon-29) | PC · Kit de 63 arquivos reproduzido e conferido. A conferência local cruzou seis artefatos. Os 29 critérios físicos continuam abertos. |
