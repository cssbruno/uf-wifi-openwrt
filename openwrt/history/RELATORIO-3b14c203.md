# UF-WIFI rev. A · Partida do DMA e desligamento óptico

**RAM 3b14c203 · 22 de dezembro de 2026** · [Backlog](../../BACKLOG.md) · [Roteiro](../../ROADMAP.md) · [Matrizes de preparação](../../PREPARO.md)

A partida agora confere se os anéis DMA da LAN permanecem configurados durante o reset. Na parada completa, o controlador solicita a inibição e o corte da alimentação antes de esperar o processamento de recepção terminar. As mudanças cobrem parte de [GPON-09](../../BACKLOG.md#gpon-09), [GPON-11](../../BACKLOG.md#gpon-11), [GPON-13](../../BACKLOG.md#gpon-13), [GPON-14](../../BACKLOG.md#gpon-14) e [GPON-17](../../BACKLOG.md#gpon-17).

**A conexão GPON física continua indisponível. Mantenha a fibra desconectada.** A validação usou arquivos locais, o PC, MIPS emulado e um convidado QEMU sem interface externa. Não houve acesso à placa, à UART física ou à flash. A última imagem instalada documentada permanece `9c457380`. Faltam a identificação elétrica do transceptor, o controle dos sinais na placa, a integração das filas e do agendador, além de registro e tráfego comprovados com uma OLT autorizada.

## Antes de iniciar uma sessão

O [controlador](../gpon/rtl9607c_rxtx.c) confere o dispositivo Ethernet, o anel de gerenciamento e o responsável pela recepção. Verifica também se há reservas ou transferências de dados PON e OMCI pendentes. A [leitura compartilhada do GMAC](../gpon/rtl9607c_dma.h) percorre duas vezes oito registradores. A partida interrompe a tentativa em caso de erro, sem liberar uma transferência anterior para abrir espaço.

| Conferência | Erros injetados | Resultado no convidado |
| --- | ---: | --- |
| Perfil conferido, antes de preparar a via | 64 | Nenhuma escrita de preparação ou reset |
| Logo após o reset e a releitura do perfil | 64 | A tentativa terminou sem nova sessão |
| Após verificar isolamento, VLANs e interrupção | 64 | Nenhuma interrupção foi solicitada para a nova sessão |
| Anel diferente, anel ou NAPI ocupado, reserva ou transferência pendente de dados ou gerenciamento | 7 | O estado anterior permaneceu intacto e o reset não começou |

O [teste de partida](../gpon/vm/fixture.c) injeta valor alterado, erro de leitura, retorno positivo inesperado e sucesso sem preencher o resultado. Em cada um dos 192 casos de leitura, confere se a tentativa termina na primeira divergência, sem alteração das tabelas do switch, com a saída bloqueada e a alimentação simulada desligada. Os sete conflitos de recurso são independentes dessa matriz. Os 24 casos anteriores de falha após reset continuam no ensaio.

A primeira execução do QEMU parou porque o verificador ainda esperava uma falha de IRQ como último evento. O [teste atualizado](../gpon/vm/verify.sh) exige `last=dma phase=0 trips=295` após 96 falhas anteriores e os 199 novos casos. A execução completa terminou com 409 falhas induzidas registradas e nova partida bloqueada após desligamento sem confirmação.

## Ordem da parada

1. O controlador interrompe a admissão de quadros e impede o rearmamento da interrupção de gerenciamento. A LAN preserva sua interrupção.
2. Fora do bloqueio da fila, chama `halt`, verifica a inibição, tenta cortar a alimentação e lê as confirmações independentes. Mesmo uma falha de leitura da máscara não elimina o pedido de corte.
3. Só então aguarda a conclusão do NAPI e remove o processamento de recepção. A devolução da memória ainda depende da confirmação de parada do DMA. A simples retirada de uma concessão OMCI mantém a alimentação.

Nas quatro perdas simuladas em O5, a [alimentação virtual](../gpon/vm/guest_lane.h) observou a fila fechada, o despacho de interrupções bloqueado e o NAPI ainda instalado com o anel sob controle da sessão. A inspeção do kernel MIPS compilado confirmou a sequência `uf_omcc_mask_irq`, `uf_optics_shutdown`, `uf_omcc_drain_irq`. A chamada de `napi_disable` está na última função. A [compilação](../build.sh) verifica a presença dessas funções e continua recusando a inclusão do escritor de reset físico.

Essa ordem não determina o tempo de reação do circuito. O bloqueio físico independente, a estabilidade do clock, os prazos e a continuidade dos enlaces de cobre exigem medição.

## Registros de proteção

O [comparador](../measurements.py) aceita os quatro ensaios do formato `v1` e os sete do `v2`. O [exemplo](../gpon/exemplo-protecao.json) contém 59 eventos com tempos fictícios. Os três registros novos distinguem a etapa da falha de DMA pelos marcos anteriores. Todos exigem o primeiro erro de DMA na fase 0, uma única ocorrência adicional, inibição contínua e retorno independente da alimentação.

A duração do desligamento em caso de falha começa na observação do erro. A espera pelo comando faz parte desse intervalo. Os testes cobrem a troca de etapas, uma confirmação final rápida após demora excessiva e a saturação do contador na última leitura. Os limites do arquivo servem apenas para testar a comparação.

## Validação local

| Ambiente | Resultado |
| --- | --- |
| Imagem de RAM | Recompilação idêntica com `bash openwrt/build.sh --recheck`. Kernel MIPS de 9.273.856 bytes, 459 entradas no initramfs e DTB de 9.511 bytes. O compilador da árvore ainda emite o aviso herdado `unit_address_vs_reg` em `/soc`. |
| PC | 249 testes na suíte completa e 227 na rápida, com casos em comum. Ambas conferem o histórico do DMA de gerenciamento, inclusive contagens de respostas ausentes ou indevidas após a retirada. |
| Backlog | Oito testes do verificador passaram. As três tabelas de tráfego, interrupções e contadores OMCI foram comparadas aos valores exportados, incluindo unidades e ordem das rodadas. A conferência incluiu as 20 colunas do CSV, a vinculação das 29 fichas às sete etapas, as dependências e os links locais do backlog. A identificação do kernel também foi comparada ao relatório e às três leituras simuladas. |
| Memória | Sete testes em C passaram com AddressSanitizer, UndefinedBehaviorSanitizer e LeakSanitizer no PC, com fontes somente para leitura e rede isolada. |
| PC e MIPS emulado | O [teste compartilhado](../gpon/test_shared.py) conferiu as filas e os anéis, 30 falhas de rota I²C, 644 contagens inválidas de aplicação do perfil e as sequências OMCI de 13 e 42 solicitações. Cada arquitetura testou 12 ordens de criação e remoção e 20 recusas previstas. |
| MIPS em rede isolada | 38 testes de Wi-Fi, GPON, VLAN e LuCI. A bridge virtual entregou por execução 480 quadros sequenciais, 1.920 no conjunto dos testes por par e 4.800 com os emissores concorrentes, sem cópias para a PON. O par Ethernet do AP representa a bridge. Não houve medição do rádio. |
| QEMU | O [ensaio](../gpon/test_vm.py) terminou com `UF_ONU_VM_OK`. O reprocessamento do registro reproduziu exatamente o JSON de tráfego e o ZIP de recuperação. |
| Kit | Duas gerações produziram arquivos idênticos. Depois da extração foram conferidos os 63 arquivos, o manifesto, as comparações individuais, a série completa e os exemplos do kit. A comparação com a série anterior recusou a troca de ZIP. |

### Recuperação e contadores de gerenciamento

O [comparador](../offline.py) informa a variação dos pedidos aceitos e das respostas concluídas até a falha e durante a retomada. A diferença acumulada entre esses contadores não mede quantos descritores estão pendentes. Um registro individual pode ter outra carga. O teste de dois pedidos e duas respostas por retomada vale para a sequência programada do QEMU.

| Falha | Pedidos até a falha | Respostas concluídas até a falha | Pedidos na retomada | Respostas na retomada |
| --- | ---: | ---: | ---: | ---: |
| Sinal | 1 | 0 | 2 | 2 |
| Alimentação | 1 | 0 | 2 | 2 |
| Isolamento | 0 | 0 | 2 | 2 |
| Prazo de supervisão | 1 | 0 | 2 | 2 |

O convidado adia uma resposta em três dos quatro ensaios e invalida a conclusão anterior após a retirada. Em cada retomada, programa o T-CONT e cria o GEM. A série confirma que não surgiram novos bloqueios por fila cheia, descartes de gerenciamento antigos, recuperações de interrupção, expirações, vencimentos de TO1 ou falhas de IRQ durante essas janelas. O teste também verifica que as respostas concluídas nunca superam os pedidos aceitos nos registros do convidado.

| Falha simulada | Rodadas | Sessão | Geração | Fechamento em ms | Retomada em s |
| --- | --- | --- | --- | ---: | ---: |
| Sinal | 6 → 7 | 126 → 127 | 11 → 12 | 2,156 | 8,859 |
| Alimentação | 8 → 9 | 127 → 128 | 151 → 152 | 1,722 | 9,303 |
| Isolamento | 9 → 10 | 128 → 129 | 152 → 153 | 1,804 | 9,147 |
| Prazo de supervisão | 10 → 11 | 129 → 130 | 153 → 154 | 1,762 | 9,038 |

Os intervalos começam no pedido de falha. O fechamento termina quando a interface fica inativa e a retomada termina após a troca UDP de 1.472 bytes. Em cada falha havia um descritor de dados TX pendente, um quadro descartado sem serviço e um endereço IPv4 residual. A nova geração aguardou a retirada do endereço.

### Tráfego no convidado

As 11 rodadas entregaram 352 de 352 ecos UDP de 1.024 bytes. O teste confirmou oito concessões DHCP na VLAN 600, 14 consultas DNS e MTU IPv4 de 1.500 bytes. Em cada sentido, o convidado transferiu 32.768 bytes no teste TCP sequencial e 26.624 bytes UDP e 131.072 bytes TCP nos testes simultâneos.

| Rodada | Interface | Sessão / geração | DNS | Eco p50 em ms | Eco p95 em ms | UDP simultâneo por sentido em Mbit/s | TCP simultâneo por sentido em Mbit/s |
| ---: | --- | ---: | ---: | ---: | ---: | ---: | ---: |
| 1 | `pon0` | 2 / 9 | 1 | 0,043 | 0,105 | 64,630 | 117,901 |
| 2 | `pon0.600` | 2 / 9 | 4 | 0,047 | 0,126 | 45,068 | 117,786 |
| 3 | `pon0.303` | 2 / 9 | 1 | 0,050 | 0,122 | 92,497 | 134,048 |
| 4 | `pon0.600` | 2 / 10 | 1 | 0,060 | 0,151 | 64,299 | 84,952 |
| 5 | `pon0` | 2 / 10 | 1 | 0,064 | 0,218 | 106,972 | 116,114 |
| 6 | `pon0.600` | 126 / 11 | 1 | 0,048 | 0,109 | 20,896 | 147,495 |
| 7 | `pon0.600` | 127 / 12 | 1 | 0,051 | 0,115 | 27,686 | 106,425 |
| 8 | `pon0.600` | 127 / 151 | 1 | 0,046 | 0,116 | 33,016 | 144,685 |
| 9 | `pon0.600` | 128 / 152 | 1 | 0,046 | 0,087 | 33,121 | 133,093 |
| 10 | `pon0.600` | 129 / 153 | 1 | 0,046 | 0,100 | 17,881 | 97,034 |
| 11 | `pon0.600` | 130 / 154 | 1 | 0,045 | 0,098 | 20,769 | 128,595 |

Os tempos incluem o escalonamento da máquina virtual e a resposta do par. Eles não estimam a latência ou a capacidade da fibra.

### Retomada da bridge virtual

O [teste isolado](../test_bridge.py) passou três vezes com a mesma imagem. A tabela apresenta a mediana de cada tempo a partir do comando para reativar a interface. A troca simultânea termina quando o teste recebe um quadro de 1.514 bytes em cada sentido.

| Interface | Encaminhamento em ms | DHCP em ms | Troca simultânea em ms |
| --- | ---: | ---: | ---: |
| lan1 | 4,846 | 24,388 | 24,443 |
| lan2 | 4,807 | 28,324 | 28,412 |
| lan3 | 4,930 | 24,642 | 24,801 |
| lan4 | 2,597 | 24,856 | 24,932 |
| ap0 | 2,802 | 19,576 | 19,644 |

### Tráfego concorrente durante as quedas

Cada interface ativa enviou 48 quadros para **cada uma** das demais. Uma barreira sincronizou os emissores em quatro rajadas. O teste verificou os bytes e a ordem por caminho, rejeitou cópias extras e manteve a escuta em `pon0` e na interface desativada. Conferiu também os contadores de pacotes, bytes, erros e descartes nas duas pontas de cada par virtual ativo. Os contadores incluem outros protocolos, por isso servem como piso para pacotes e bytes. A contagem exata usa os quadros de teste.

| Estado | Caminhos | Quadros | Bytes por porta e sentido | 1º ensaio em ms | 2º em ms | 3º em ms | Mediana em Mbit/s por porta e sentido |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| Antes das quedas | 20 | 960 | 131.072 | 5,038 | 5,866 | 8,263 | 178,8 |
| lan1 desligada | 12 | 576 | 98.304 | 5,093 | 3,034 | 3,751 | 209,6 |
| lan2 desligada | 12 | 576 | 98.304 | 4,951 | 4,931 | 5,236 | 158,9 |
| lan3 desligada | 12 | 576 | 98.304 | 4,854 | 5,083 | 4,662 | 162,0 |
| lan4 desligada | 12 | 576 | 98.304 | 3,192 | 3,902 | 3,834 | 205,1 |
| ap0 desligada | 12 | 576 | 98.304 | 4,005 | 3,306 | 3,457 | 227,5 |
| Após as retomadas | 20 | 960 | 131.072 | 6,610 | 5,289 | 6,317 | 166,0 |

Cada execução entregou 4.800 de 4.800 quadros em sete janelas de tráfego concorrente, com 2.880 durante as cinco quedas. Nenhum quadro de teste apareceu na interface errada. Os contadores das pontas ativas não indicaram novos erros ou descartes. O par Ethernet do AP participou de 1.920 desses quadros. Os testes anteriores por par e em sequência continuam separados desta contagem.

A taxa usa os bytes após o cabeçalho Ethernet de 14 bytes e o intervalo comum até a última recepção. Inclui o escalonamento do PC, a sincronização e o processamento em Python. É uma referência para repetir este teste virtual. A negociação das LANs, o DMA da placa e o rádio continuam sem medição nesta versão.

### Como conferir sem acessar a placa

Para reproduzir as verificações de transmissão com uma árvore já compilada, execute `python3 -B openwrt/gpon/test_shared.py` com `UF_QEMU_MIPS` apontando para o emulador estático. Para os testes da bridge e do controlador, consulte o [guia de execução](../README.md).

Na raiz do repositório, com os dois arquivos ZIP presentes, execute os seguintes comandos.

```sh
python3 -B openwrt/offline.py --serie-qemu openwrt/history/artifacts/QEMU-3b14c203.zip --json
python3 -B openwrt/offline.py --trafego openwrt/gpon/exemplo-trafego.json --serie-qemu openwrt/history/artifacts/QEMU-3b14c203.zip --json
python3 -B scripts/test_backlog.py
python3 -B scripts/check_backlog.py --artefatos
```

## Artefatos

| Arquivo | Bytes | SHA-256 |
| --- | ---: | --- |
| `openwrt/UF-WIFI-RAM.uImage` no kit desta versão | 4135543 | `ea2dfb6b108f4da81476050f514a2a0cf8e6962b148445e066ed3cb3de78a77e` |
| `openwrt/UF-WIFI.dtb` no kit desta versão | 9511 | `165a7f1f481afd0eafda51b4c2d3cef7c5157bd3b8fd56f674b59fbac6335b9c` |
| `artifacts/UF-WIFI-RAM-3b14c203.zip` | 4274437 | `e3107546432f784a688401b5f015f2a7c3307f52563be5ad76d566ec14ea6918` |
| `artifacts/QEMU-3b14c203.zip` | 10966 | `b9805b159a217a0253f20630d0d208991102fefdbe2c05259275172b641b0883` |
| [gpon/exemplo-trafego.json](../gpon/exemplo-trafego.json) | 19593 | `165f3ebe7a1be73d9fcdebac3faca6478f8ba6bff2f3d1e2cc218fe431a3eca6` |
| [gpon/exemplo-protecao.json](../gpon/exemplo-protecao.json) | 7290 | `e5926c734b090c92efb217e30c44ea25e7530f2f221208db72fa763958d0a3fb` |

As notas do kernel têm SHA-256 `a83d6fdcc8b231297b02023d1893182a38fb32e10088aebb46bb62d694c73704`. O kit inclui os registros de tráfego e o exemplo fictício de proteção. O ZIP das recuperações é separado.

## Cobertura por item

Os [29 itens](../../BACKLOG.md) continuam abertos. Cada linha identifica o alcance das evidências disponíveis.

| ID | Resultado |
| --- | --- |
| [GPON-01](../../BACKLOG.md#gpon-01) | PC · Diagnóstico com adaptador simulado distinguiu permissão negada, porta ocupada e ferramenta ausente. Nenhuma porta real foi consultada. |
| [GPON-02](../../BACKLOG.md#gpon-02) | PC · O leitor manteve o aviso de byte inválido e o prompt em dados de teste. |
| [GPON-03](../../BACKLOG.md#gpon-03) | PC · Reconstrução idêntica e CRC do carregamento em RAM conferido por simulação. |
| [GPON-04](../../BACKLOG.md#gpon-04) | PC · 23 regiões de registradores, rota do GMAC0 até a CPU 9, GPIO, rádio e configuração sem MTD conferidos na imagem. |
| [GPON-05](../../BACKLOG.md#gpon-05) | PC e MIPS emulado · Três leituras simuladas, oito combinações dos seletores e textos do LuCI conferidos. Troca de inicialização recusada. |
| [GPON-06](../../BACKLOG.md#gpon-06) | LAN virtual · Quatro LANs e o par do AP recuperaram DHCP e tráfego. Em cada um dos três ensaios chegaram 480 quadros sequenciais, 1.920 nos testes por par e 4.800 de 4.800 com emissores concorrentes. |
| [GPON-07](../../BACKLOG.md#gpon-07) | PC · Registros fictícios antes, em RAM e depois do retorno comparados. Nenhum reinício físico. |
| [GPON-08](../../BACKLOG.md#gpon-08) | Código local · Parâmetros do script arquivado identificados em check_init.py. A revisão física segue desconhecida. |
| [GPON-09](../../BACKLOG.md#gpon-09) | PC e QEMU · 59 eventos fictícios de proteção. O controlador pediu o corte antes da remoção do NAPI em quatro perdas de serviço e bloqueou nova partida após desligamento incerto. |
| [GPON-10](../../BACKLOG.md#gpon-10) | PC e MIPS emulado · 30 combinações inválidas de dispositivos e propriedades recusadas. QEMU · Quatro vínculos I²C inválidos, sete disputas pelo segmento e 24 conclusões SMBus inválidas recusadas. |
| [GPON-11](../../BACKLOG.md#gpon-11) | PC e MIPS emulado · 644 contagens de aplicação inválidas recusadas em cada arquitetura. QEMU · Quatro aplicações parciais interrompidas antes da releitura. A confirmação do desligamento antecedeu a espera pelo NAPI nas quatro interrupções de serviço simuladas. |
| [GPON-12](../../BACKLOG.md#gpon-12) | PC · Potências fictícias com erro máximo de 0,3 dB em RX e 0,2 dB em TX. Limites e LOS conferidos. |
| [GPON-13](../../BACKLOG.md#gpon-13) | QEMU · 24 falhas após reset e 192 falhas de leitura do GMAC recusadas antes de O2. Referência física pendente. |
| [GPON-14](../../BACKLOG.md#gpon-14) | Simulação em CPU · Ordem de clock e reset conferida. QEMU · Falhas no GMAC antes e depois do reset e após a inspeção das VLANs impediram a nova sessão. |
| [GPON-15](../../BACKLOG.md#gpon-15) | QEMU · Alarmes LOS, LOF e LOM e cinco falhas de rota de interrupção exercitados. |
| [GPON-16](../../BACKLOG.md#gpon-16) | PC e MIPS emulado · 1.026 formatos de TX com 128 alterações por formato. QEMU · 159 devoluções alteradas recusadas por tipo de tráfego, duas devoluções íntegras aceitas e RX de 1.980 bytes. |
| [GPON-17](../../BACKLOG.md#gpon-17) | PC e MIPS emulado · 36.720 configurações de fila TX e 1.893.120 divergências detectadas por arquitetura. RX · 384 leituras de estado, 33 retenções e 4.088 conclusões tardias. QEMU · Sete conflitos recusados, três conferências de DMA antes de O2 e quatro paradas com IRQ mascarada antes do corte óptico simulado. |
| [GPON-18](../../BACKLOG.md#gpon-18) | QEMU · Quatro ofertas fora do perfil, 76 falhas de leitura das filas e três reservas incorretas recusadas. PC e MIPS emulado · 19 casos de retirada por arquitetura. |
| [GPON-19](../../BACKLOG.md#gpon-19) | PC · As três rotas fictícias do arquivo de filas coincidiram com a tabela em C do convidado. Perfil real da OLT pendente. |
| [GPON-20](../../BACKLOG.md#gpon-20) | PC · Formato de registro testado com atenuação e capacidade de medir rajadas declaradas em dados fictícios. |
| [GPON-21](../../BACKLOG.md#gpon-21) | QEMU · 67 entradas automáticas em O5, incluindo 61 ensaios de falha do canal de gerenciamento. Um deles simulou uma resposta pendente sem posição no anel do GMAC. |
| [GPON-22](../../BACKLOG.md#gpon-22) | PC · Solicitação simulada em O5, falha do provedor e tratamento sem repetição testados. Método real indefinido. |
| [GPON-23](../../BACKLOG.md#gpon-23) | PC e MIPS emulado · Os 13 e os 42 pedidos OMCI coincidiram com o código C. As 12 ordens de criação e retirada e as 20 recusas previstas foram conferidas por arquitetura. |
| [GPON-24](../../BACKLOG.md#gpon-24) | PC e QEMU · Correspondência de filas por geração, 45 falhas de leitura do GEM recusadas e oito observações virtuais em modo claro conferidas. |
| [GPON-25](../../BACKLOG.md#gpon-25) | QEMU · 352 de 352 ecos UDP e MTU IPv4 de 1.500 bytes. Nas 11 rodadas, cada sentido transferiu 32.768 bytes TCP em sequência e 131.072 no teste simultâneo. |
| [GPON-26](../../BACKLOG.md#gpon-26) | QEMU e MIPS emulado · Oito concessões na VLAN 600 e 14 consultas DNS com origem e interface de retorno confirmadas. IPv4 antigo bloqueado em pon0 e cinco VLANs. |
| [GPON-27](../../BACKLOG.md#gpon-27) | QEMU · Quatro retiradas e retomadas cronometradas. Cada retomada confirmou dois pedidos e duas respostas OMCI. Os vínculos, a WAN e os contadores coincidiram com as rodadas de tráfego. |
| [GPON-28](../../BACKLOG.md#gpon-28) | Bridge isolada · Por ensaio, o par do AP participou de 192 quadros em sequência, 768 por par e 1.920 com emissores concorrentes. Recuperou DHCP e tráfego. Rádio sem ensaio físico. |
| [GPON-29](../../BACKLOG.md#gpon-29) | PC · Kit de 63 arquivos reproduzido e conferido. A conferência local cruzou seis artefatos. Os 29 critérios físicos continuam abertos. |
