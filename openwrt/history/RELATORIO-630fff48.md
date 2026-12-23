# UF-WIFI rev. A · Conferência das filas antes de liberar o tráfego

**RAM 630fff48 · 22 de dezembro de 2026** · [Backlog](../../BACKLOG.md) · [Roteiro](../../ROADMAP.md) · [Matrizes de preparação](../../PREPARO.md)

O [driver da ONU](../gpon/rtl9607c_onu.c) agora confere outra vez o caminho de dados com os dois sentidos fechados. No QEMU, nenhuma das 39 falhas introduzidas durante essa conferência chegou à chamada de publicação. O kit inclui a oferta de uma geração e seis leituras do agendador virtual.

**A conexão GPON física continua sem comprovação. Mantenha a fibra desconectada.** O agendador da placa, os controles do transceptor, a integração física do DMA e o registro em OLT de teste continuam pendentes. Esta etapa usou o PC, MIPS emulado e QEMU sem interface externa. Não houve acesso à placa, à serial física ou à flash. A última imagem instalada documentada permanece `9c457380`.

## GPON-18 · Antes da publicação e na retirada

O driver exige que as filas continuem fechadas depois da instalação das tabelas e da associação ao GMAC. Só então relê na [CAM](../gpon/rtl9607c_tables.c) o Alloc-ID e o GEM, compara o tipo de recepção e o GEM de transmissão, verifica a política de VLAN e confere os anéis compartilhados. Uma última leitura do agendador precisa confirmar a mesma reserva e os dois sentidos fechados. Após a abertura, a supervisão dos fluxos usa os campos diretos sem iniciar operações na CAM.

| Falha injetada com os fluxos fechados | Casos recusados |
| --- | ---: |
| Divergência nos dois resultados da CAM ou nos dois campos diretos | 4 |
| Erro de barramento em cada um dos acessos da nova conferência das tabelas de fluxo | 10 |
| Filtragem global, entrada PON, PVID ou preservação de etiquetas nas portas 5 e 9 | 5 |
| VLAN divergente, leitura física ou cópia da LAN ausente ou retorno positivo inesperado | 4 |
| Erro em cada um dos oito campos do GMAC nas duas passagens | 16 |

O [ensaio de concessões](../gpon/vm/fixture.c) também recusou quatro combinações fora do perfil, três reservas divergentes e 19 falhas de leitura em cada uma das cinco verificações de fila, totalizando 95 falhas de leitura. Em cada retirada por erro, o convidado exigiu a restauração da LAN, a recusa da geração retirada e a preservação do canal de gerenciamento.

O [teste de retirada](../gpon/test_release.c) executou 19 casos no PC e outros 19 em MIPS emulado. O controlador tenta suspender o agendador mesmo quando perdeu a associação ao GMAC. Se não confirma a propriedade das tabelas ou a parada, preserva as entradas e bloqueia novas reservas. Uma remoção incerta da CAM também bloqueia o controlador.

## GPON-18 e GPON-24 · Registro da reserva

A [captura das filas](../gpon/exemplo-filas.json) veio do dispositivo virtual durante a sessão 2, revisão 4, geração 9. O [comparador](../queue_routes.py) usa a oferta e o vínculo para selecionar a segunda das três rotas. Os SIDs 53 e 87 precisam persistir durante as seis observações. Os SIDs 57 e 88 pertencem a outra rota e não podem substituir a oferecida. A prova da reserva vale apenas para o modelo em memória.

| Etapa | RX e TX | Instante no relógio monotônico do convidado em ns |
| --- | --- | ---: |
| Reserva | Fechados | 123640674285 |
| Programação | Fechados | 123640906164 |
| Conferência | Fechados | 123640931454 |
| Publicação | Abertos | 123640955771 |
| Supervisão | Abertos | 203800319099 |
| Parada | Fechados | 203801141727 |

O verificador compara a janela de publicação e parada com os eventos de rede. Os registros de caminho e DNS nas interfaces `pon0`, `pon0.600` e `pon0.303` ficaram dentro dela. A geração 10 só iniciou os testes de tráfego depois da parada da geração 9. Os instantes incluem o custo da emulação e não servem para definir prazos de hardware.

## Validação local

| Ambiente | Resultado |
| --- | --- |
| Imagem de RAM | Recompilação idêntica com `bash openwrt/build.sh --recheck`. Kernel MIPS de 9.277.952 bytes, 459 entradas no initramfs e DTB de 9.511 bytes. O compilador da árvore ainda emite o aviso herdado `unit_address_vs_reg` em `/soc`. |
| PC | 257 testes na suíte completa e 235 na rápida, com casos em comum. Ambas conferem o histórico do DMA de gerenciamento, inclusive contagens de respostas ausentes ou indevidas após a retirada. |
| Backlog | Nove testes do verificador passaram. As quatro tabelas de filas, tráfego, interrupções e contadores OMCI foram comparadas aos valores exportados, incluindo unidades e ordem das rodadas. A conferência incluiu as 20 colunas do CSV, a vinculação das 29 fichas às sete etapas, as dependências e os links locais do backlog. A identificação do kernel também foi comparada ao relatório e às três leituras simuladas. |
| Memória | Oito testes em C passaram com AddressSanitizer, UndefinedBehaviorSanitizer e LeakSanitizer no PC, com fontes somente para leitura e rede isolada. |
| PC e MIPS emulado | O [teste compartilhado](../gpon/test_shared.py) conferiu as filas e os anéis, 30 falhas de rota I²C, 644 contagens inválidas de aplicação do perfil e as sequências OMCI de 13 e 42 solicitações. Cada arquitetura testou 12 ordens de criação e remoção e 20 recusas previstas. |
| MIPS em rede isolada | 38 testes de Wi-Fi, GPON, VLAN e LuCI. A bridge virtual entregou por execução 480 quadros sequenciais, 1.920 no conjunto dos testes por par e 4.800 com os emissores concorrentes, sem cópias para a PON. O par Ethernet do AP representa a bridge. Não houve medição do rádio. |
| QEMU | O [ensaio](../gpon/test_vm.py) terminou com `UF_ONU_VM_OK`. O reprocessamento do registro reproduziu exatamente os registros de filas e tráfego e o ZIP de recuperação. A primeira execução foi interrompida antes das quatro retomadas. Os dados apresentados são da execução completa seguinte. |
| Kit | Duas gerações produziram arquivos idênticos. Depois da extração foram conferidos os 64 arquivos, o manifesto, as comparações individuais, a série completa e os exemplos do kit. A comparação com a série anterior recusou a troca de ZIP. |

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
| Sinal | 6 → 7 | 126 → 127 | 11 → 12 | 2,396 | 9,451 |
| Alimentação | 8 → 9 | 127 → 128 | 209 → 210 | 1,838 | 9,047 |
| Isolamento | 9 → 10 | 128 → 129 | 210 → 211 | 1,999 | 9,133 |
| Prazo de supervisão | 10 → 11 | 129 → 130 | 211 → 212 | 1,884 | 9,669 |

Os intervalos começam no pedido de falha. O fechamento termina quando a interface fica inativa e a retomada termina após a troca UDP de 1.472 bytes. Em cada falha havia um descritor de dados TX pendente, um quadro descartado sem serviço e um endereço IPv4 residual. A nova geração aguardou a retirada do endereço.

### Tráfego no convidado

As 11 rodadas entregaram 352 de 352 ecos UDP de 1.024 bytes. O teste confirmou oito concessões DHCP na VLAN 600, 14 consultas DNS e MTU IPv4 de 1.500 bytes. Em cada sentido, o convidado transferiu 32.768 bytes no teste TCP sequencial e 26.624 bytes UDP e 131.072 bytes TCP nos testes simultâneos.

| Rodada | Interface | Sessão / geração | DNS | Eco p50 em ms | Eco p95 em ms | UDP simultâneo por sentido em Mbit/s | TCP simultâneo por sentido em Mbit/s |
| ---: | --- | ---: | ---: | ---: | ---: | ---: | ---: |
| 1 | `pon0` | 2 / 9 | 1 | 0,104 | 0,308 | 71,738 | 86,293 |
| 2 | `pon0.600` | 2 / 9 | 4 | 0,059 | 0,189 | 10,447 | 103,351 |
| 3 | `pon0.303` | 2 / 9 | 1 | 0,052 | 0,117 | 86,702 | 118,689 |
| 4 | `pon0.600` | 2 / 10 | 1 | 0,045 | 0,097 | 78,705 | 124,976 |
| 5 | `pon0` | 2 / 10 | 1 | 0,043 | 0,102 | 22,011 | 146,446 |
| 6 | `pon0.600` | 126 / 11 | 1 | 0,049 | 0,129 | 20,286 | 101,074 |
| 7 | `pon0.600` | 127 / 12 | 1 | 0,047 | 0,104 | 17,676 | 110,484 |
| 8 | `pon0.600` | 127 / 209 | 1 | 0,047 | 0,113 | 20,972 | 149,064 |
| 9 | `pon0.600` | 128 / 210 | 1 | 0,046 | 0,122 | 33,823 | 106,588 |
| 10 | `pon0.600` | 129 / 211 | 1 | 0,046 | 0,127 | 32,127 | 99,927 |
| 11 | `pon0.600` | 130 / 212 | 1 | 0,047 | 0,135 | 16,721 | 122,896 |

Os tempos incluem o escalonamento da máquina virtual e a resposta do par. Eles não estimam a latência ou a capacidade da fibra.

### Retomada da bridge virtual

O [teste isolado](../test_bridge.py) passou três vezes com a mesma imagem. A tabela apresenta a mediana de cada tempo a partir do comando para reativar a interface. A troca simultânea termina quando o teste recebe um quadro de 1.514 bytes em cada sentido.

| Interface | Encaminhamento em ms | DHCP em ms | Troca simultânea em ms |
| --- | ---: | ---: | ---: |
| lan1 | 2,739 | 27,015 | 27,059 |
| lan2 | 2,506 | 24,867 | 24,929 |
| lan3 | 2,552 | 19,979 | 20,012 |
| lan4 | 4,310 | 20,997 | 21,039 |
| ap0 | 2,455 | 19,221 | 19,280 |

### Tráfego concorrente durante as quedas

Cada interface ativa enviou 48 quadros para **cada uma** das demais. Uma barreira sincronizou os emissores em quatro rajadas. O teste verificou os bytes e a ordem por caminho, rejeitou cópias extras e manteve a escuta em `pon0` e na interface desativada. Conferiu também os contadores de pacotes, bytes, erros e descartes nas duas pontas de cada par virtual ativo. Os contadores incluem outros protocolos, por isso servem como piso para pacotes e bytes. A contagem exata usa os quadros de teste.

| Estado | Caminhos | Quadros | Bytes por porta e sentido | 1º ensaio em ms | 2º em ms | 3º em ms | Mediana em Mbit/s por porta e sentido |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| Antes das quedas | 20 | 960 | 131.072 | 4,980 | 4,750 | 5,291 | 210,5 |
| lan1 desligada | 12 | 576 | 98.304 | 3,791 | 3,009 | 3,262 | 241,1 |
| lan2 desligada | 12 | 576 | 98.304 | 3,703 | 4,719 | 3,986 | 197,3 |
| lan3 desligada | 12 | 576 | 98.304 | 3,178 | 3,697 | 4,720 | 212,7 |
| lan4 desligada | 12 | 576 | 98.304 | 3,597 | 3,718 | 3,166 | 218,6 |
| ap0 desligada | 12 | 576 | 98.304 | 4,447 | 3,792 | 3,807 | 206,6 |
| Após as retomadas | 20 | 960 | 131.072 | 6,012 | 5,020 | 5,606 | 187,1 |

Cada execução entregou 4.800 de 4.800 quadros em sete janelas de tráfego concorrente, com 2.880 durante as cinco quedas. Nenhum quadro de teste apareceu na interface errada. Os contadores das pontas ativas não indicaram novos erros ou descartes. O par Ethernet do AP participou de 1.920 desses quadros. Os testes anteriores por par e em sequência continuam separados desta contagem.

A taxa usa os bytes após o cabeçalho Ethernet de 14 bytes e o intervalo comum até a última recepção. Inclui o escalonamento do PC, a sincronização e o processamento em Python. É uma referência para repetir este teste virtual. A negociação das LANs, o DMA da placa e o rádio continuam sem medição nesta versão.

### Como conferir sem acessar a placa

Para reproduzir os testes de retirada do serviço e dos anéis com uma árvore já compilada, execute `python3 -B openwrt/gpon/test_shared.py` com `UF_QEMU_MIPS` apontando para o emulador estático. Para os testes da bridge e do controlador, consulte o [guia de execução](../README.md).

Na raiz do repositório, com os dois arquivos ZIP presentes, execute os seguintes comandos.

```sh
python3 -B openwrt/offline.py --serie-qemu openwrt/history/artifacts/QEMU-630fff48.zip --json
python3 -B openwrt/offline.py --trafego openwrt/gpon/exemplo-trafego.json --serie-qemu openwrt/history/artifacts/QEMU-630fff48.zip --json
python3 -B openwrt/offline.py --olt openwrt/gpon/exemplo-olt.json --onu openwrt/gpon/exemplo-onu.txt --filas openwrt/gpon/exemplo-filas.json --wan openwrt/gpon/exemplo-wan.txt --json
python3 -B openwrt/offline.py --matriz-lan openwrt/gpon/exemplo-lan.json --json
python3 -B scripts/test_backlog.py
python3 -B scripts/check_backlog.py --artefatos
```

## Artefatos

| Arquivo | Bytes | SHA-256 |
| --- | ---: | --- |
| `openwrt/UF-WIFI-RAM.uImage` no kit desta versão | 4137863 | `a5cc1b9dfa37e9f1dd152b3d6c2fa3c60e73aeb946b10c09fc04cb5117d8d166` |
| `openwrt/UF-WIFI.dtb` no kit desta versão | 9511 | `165a7f1f481afd0eafda51b4c2d3cef7c5157bd3b8fd56f674b59fbac6335b9c` |
| `artifacts/UF-WIFI-RAM-630fff48.zip` | 4282194 | `4167089ea67023477b47cf24a3d6a2693e6cf6220ca84605e25c76e7e79be2ad` |
| `artifacts/QEMU-630fff48.zip` | 10966 | `062ae8f2b6efcffcb100511f5ccef263dc8c95316747731e23ca3223fda272ed` |
| [gpon/exemplo-trafego.json](../gpon/exemplo-trafego.json) | 19604 | `19ce814644c111a9ccf57173123a7dc5a3a4dc6246c26ce599f3ae425c3efeb1` |
| [gpon/exemplo-protecao.json](../gpon/exemplo-protecao.json) | 7290 | `c4b4d2f02d10dd312df86fcca87f7e7d072a35e05bf6f1be6225ab45850225de` |
| [gpon/exemplo-filas.json](../gpon/exemplo-filas.json) | 3648 | `28e25718d6a352ada69a48206d8e5f2587aef1949a65c23475166bb1df68c8f5` |

As notas do kernel têm SHA-256 `77caa96dd11e44d5e987c60c52cfb0190ca8cd80de26c0a74755d2117fbcd11d`. O kit inclui os registros de tráfego e de filas e o exemplo fictício de proteção. O ZIP das recuperações é separado.

## Cobertura por item

Os [29 itens](../../BACKLOG.md) continuam abertos. Cada linha identifica o alcance das evidências disponíveis.

| ID | Resultado |
| --- | --- |
| [GPON-01](../../BACKLOG.md#gpon-01) | PC · Diagnóstico com adaptador simulado distinguiu permissão negada, porta ocupada e ferramenta ausente. Nenhuma porta real foi consultada. |
| [GPON-02](../../BACKLOG.md#gpon-02) | PC · O leitor manteve o aviso de byte inválido e o prompt em dados de teste. |
| [GPON-03](../../BACKLOG.md#gpon-03) | PC · Reconstrução idêntica e CRC do carregamento em RAM conferido por simulação. |
| [GPON-04](../../BACKLOG.md#gpon-04) | PC · 23 regiões de registradores, rota do GMAC0 até a CPU 9, GPIO, rádio e configuração sem MTD conferidos na imagem. |
| [GPON-05](../../BACKLOG.md#gpon-05) | PC e MIPS emulado · Três leituras simuladas, oito combinações dos seletores e textos do LuCI conferidos. Troca de inicialização recusada. |
| [GPON-06](../../BACKLOG.md#gpon-06) | LAN virtual · Quatro LANs e o par do AP recuperaram DHCP e tráfego. Em cada um dos três ensaios chegaram 480 quadros sequenciais, 1.920 nos testes por par e 4.800 de 4.800 com emissores concorrentes. PC · Matriz simulada com 16 medições de vazão e perda, quatro tempos de retorno e confronto com quatro relatórios. |
| [GPON-07](../../BACKLOG.md#gpon-07) | PC · Registros fictícios antes, em RAM e depois do retorno comparados. Nenhum reinício físico. |
| [GPON-08](../../BACKLOG.md#gpon-08) | Código local · Parâmetros do script arquivado identificados em check_init.py. A revisão física segue desconhecida. |
| [GPON-09](../../BACKLOG.md#gpon-09) | PC e QEMU · 59 eventos fictícios de proteção. O controlador pediu o corte antes da remoção do NAPI em quatro perdas de serviço e bloqueou nova partida após desligamento incerto. |
| [GPON-10](../../BACKLOG.md#gpon-10) | PC e MIPS emulado · 30 combinações inválidas de dispositivos e propriedades recusadas. QEMU · Quatro vínculos I²C inválidos, sete disputas pelo segmento e 24 conclusões SMBus inválidas recusadas. |
| [GPON-11](../../BACKLOG.md#gpon-11) | PC e MIPS emulado · 644 contagens de aplicação inválidas recusadas em cada arquitetura. QEMU · Quatro aplicações parciais interrompidas antes da releitura. A confirmação do desligamento antecedeu a espera pelo NAPI nas quatro interrupções de serviço simuladas. |
| [GPON-12](../../BACKLOG.md#gpon-12) | PC · Potências fictícias com erro máximo de 0,3 dB em RX e 0,2 dB em TX. Limites e LOS conferidos. |
| [GPON-13](../../BACKLOG.md#gpon-13) | PC e MIPS emulado · Prazos independentes verificados em 25 pontos de cinco fases e 40 mudanças de modo recusadas. QEMU · Cinco prazos vencidos, 24 falhas após reset e 192 falhas do GMAC impediram O2. Referência física pendente. |
| [GPON-14](../../BACKLOG.md#gpon-14) | PC e MIPS emulado · Três comandos sem mudança confirmada e seis leituras instáveis de reset recusados. O autoteste aceitou a conclusão na primeira leitura após a liberação. |
| [GPON-15](../../BACKLOG.md#gpon-15) | QEMU · Alarmes LOS, LOF e LOM e cinco falhas de rota de interrupção exercitados. PC e MIPS emulado · Leituras vazias ou com retorno positivo recusadas nas nove posições do GTC e nas 31 da preparação. |
| [GPON-16](../../BACKLOG.md#gpon-16) | PC e MIPS emulado · 1.026 formatos de TX com 128 alterações por formato. QEMU · 159 devoluções alteradas recusadas por tipo de tráfego, duas devoluções íntegras aceitas e RX de 1.980 bytes. |
| [GPON-17](../../BACKLOG.md#gpon-17) | PC e MIPS emulado · 36.720 configurações de fila TX e 1.893.120 divergências detectadas por arquitetura. RX · 384 leituras de estado, 33 retenções e 4.088 conclusões tardias. QEMU · Sete conflitos recusados, três conferências de DMA antes de O2 e quatro paradas com IRQ mascarada antes do corte óptico simulado. |
| [GPON-18](../../BACKLOG.md#gpon-18) | QEMU · Quatro ofertas sem autorização, 95 falhas de leitura das filas, três reservas incorretas e 39 falhas antes da publicação recusadas. Seis leituras da reserva à parada. PC e MIPS emulado · 19 casos de retirada por arquitetura. |
| [GPON-19](../../BACKLOG.md#gpon-19) | PC · As três rotas fictícias do arquivo de filas coincidiram com a tabela em C do convidado. Perfil real da OLT pendente. |
| [GPON-20](../../BACKLOG.md#gpon-20) | PC · Formato de registro testado com atenuação e capacidade de medir rajadas declaradas em dados fictícios. |
| [GPON-21](../../BACKLOG.md#gpon-21) | QEMU · 67 entradas automáticas em O5, incluindo 61 ensaios de falha do canal de gerenciamento. Um deles simulou uma resposta pendente sem posição no anel do GMAC. PC e MIPS emulado · 70 leituras inválidas recusadas durante a verificação da atribuição simulada. |
| [GPON-22](../../BACKLOG.md#gpon-22) | PC · Solicitação simulada em O5, falha do provedor e tratamento sem repetição testados. Método real indefinido. |
| [GPON-23](../../BACKLOG.md#gpon-23) | PC e MIPS emulado · Os 13 e os 42 pedidos OMCI coincidiram com o código C. As 12 ordens de criação e retirada e as 20 recusas previstas foram conferidas por arquitetura. |
| [GPON-24](../../BACKLOG.md#gpon-24) | PC e QEMU · Seis leituras das filas comparadas à oferta. Três rodadas de tráfego dentro da primeira concessão, 45 falhas de leitura do GEM recusadas e oito observações virtuais em modo claro conferidas. |
| [GPON-25](../../BACKLOG.md#gpon-25) | QEMU · 352 de 352 ecos UDP e MTU IPv4 de 1.500 bytes. Nas 11 rodadas, cada sentido transferiu 32.768 bytes TCP em sequência e 131.072 no teste simultâneo. |
| [GPON-26](../../BACKLOG.md#gpon-26) | QEMU e MIPS emulado · Oito concessões na VLAN 600 e 14 consultas DNS com origem e interface de retorno confirmadas. IPv4 antigo bloqueado em pon0 e cinco VLANs. |
| [GPON-27](../../BACKLOG.md#gpon-27) | QEMU · Quatro retiradas e retomadas cronometradas. Cada retomada confirmou dois pedidos e duas respostas OMCI. Os vínculos, a WAN e os contadores coincidiram com as rodadas de tráfego. |
| [GPON-28](../../BACKLOG.md#gpon-28) | Bridge isolada · Por ensaio, o par do AP participou de 192 quadros em sequência, 768 por par e 1.920 com emissores concorrentes. Recuperou DHCP e tráfego. Rádio sem ensaio físico. |
| [GPON-29](../../BACKLOG.md#gpon-29) | PC · Kit de 64 arquivos reproduzido e conferido. A conferência local cruzou sete artefatos. Os 29 critérios físicos continuam abertos. |
