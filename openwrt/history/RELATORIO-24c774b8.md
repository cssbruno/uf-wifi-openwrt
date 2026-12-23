# UF-WIFI rev. A · Drenagem das filas e confirmação do serviço

**RAM 24c774b8 · 22 de dezembro de 2026** · [Backlog](../../BACKLOG.md) · [Roteiro](../../ROADMAP.md) · [Matrizes de preparação](../../PREPARO.md)

O [driver da ONU](../gpon/rtl9607c_onu.c) exige sinais independentes de admissão e atividade para RX e TX. O fechamento das filas impede a entrada de novos quadros. A confirmação de repouso informa se os motores já terminaram os acessos que dependem das tabelas do serviço. A publicação agora exige também uma nova leitura da atribuição e do estado do GEM depois da conferência das CAMs e dos anéis.

**A conexão GPON física continua sem comprovação. Mantenha a fibra desconectada.** Faltam o controle elétrico do transceptor, os sinais e as filas físicas do GMAC, o agendador da placa e o registro em OLT de teste. Esta etapa usou o PC, MIPS emulado e QEMU sem interface externa. Não houve acesso à placa, à serial física ou à flash. A última imagem instalada documentada permanece `9c457380`.

## GPON-18 · Quando as tabelas podem mudar

O [agendador](../gpon/rtl9607c_controller.h) precisa fornecer os quatro indicadores na mesma leitura da rota reservada. O [contrato de dados](../gpon/rtl9607c_data.h) distingue a atividade dos motores do agendador da devolução de descritores ao processador pelo GMAC. Uma geração pode ter um descritor à espera de conclusão na CPU mesmo depois que o agendador terminou o uso da tabela.

| Momento da verificação | O que o driver exige | Resposta a uma divergência |
| --- | --- | --- |
| Reserva | RX e TX fechados e ociosos | Interrompe antes do primeiro comando às tabelas |
| Programação e conferência | Mesma geração e rota, ambos fechados e ociosos | Suspende a reserva antes de liberar os fluxos |
| Publicação e supervisão | Ambos abertos e indicações de atividade válidas | Retira a geração rejeitada |
| Parada | Ambos fechados e ociosos depois do comando de suspensão | Preserva as entradas de VLAN e CAM e bloqueia novas reservas se a parada for incerta |

No [teste de retirada](../gpon/test_release.c), cada indicador assumiu quatro condições. A função recebeu 0, 1, um valor fora do intervalo ou uma leitura que omitiu o campo. Nas três fases internas, foram 768 verificações por arquitetura. Apenas uma combinação passou com os fluxos fechados antes de publicar, quatro passaram durante o serviço e uma passou após a parada. Os 25 ensaios de retirada também verificaram se o controlador preservou as tabelas diante de falha.

O [teste compartilhado](../gpon/test_shared.py) reproduziu as decisões da função C nas seis etapas do registro `v3`. Em cada etapa, substituiu as quatro indicações no arquivo de filas por todas as 256 combinações do teste. Em cada arquitetura, as 1.536 decisões coincidiram com `--filas`. Doze casos eram válidos, quatro nas fases fechadas e oito nas duas fases de serviço.

No [QEMU](../gpon/vm/fixture.c), foram 25 falhas em cada uma das três verificações fechadas e 23 em cada uma das duas verificações com o serviço aberto. As 121 falhas interromperam a operação. As quatro combinações válidas de atividade com o serviço aberto passaram. O convidado também recusou quatro ofertas fora da lista autorizada, três reservas inconsistentes e 39 falhas na conferência de tabelas, VLAN e GMAC.

## GPON-24 · Atribuição e estado do GEM

O controlador compara a atribuição atual com o serviço reservado e solicita uma leitura independente ao responsável pelo GEM. Repete a comparação depois das verificações do GMAC, enquanto os fluxos ainda estão fechados. Em seguida verifica as filas antes de publicar. Nos testes, as 30 falhas das duas etapas fechadas impediram a chamada de publicação. As outras 30 ocorreram na primeira confirmação após a abertura ou na revalidação. O controlador rejeitou a reutilização das gerações retiradas.

O [dispositivo virtual](../gpon/vm/tables.h) fornece indicações simuladas. Um estado desconhecido continua pendente na comparação com a OLT. O teste não mede a negociação da criptografia nem o tráfego na fibra.

## GPON-18 e GPON-24 · Registro da reserva

A [captura das filas](../gpon/exemplo-filas.json) veio do dispositivo virtual durante a sessão 2, revisão 4, geração 9. O [comparador](../queue_routes.py) selecionou a segunda das três rotas pela oferta e pelo vínculo. O formato `v3` acompanha a atividade por sentido nas seis observações. O formato anterior `v2` continua aceito para a sequência e a admissão, com `drenagem_conferida` igual a `false`.

| Etapa | Admissão RX e TX | Motor RX | Motor TX | Instante no relógio monotônico do convidado em ns |
| --- | --- | --- | --- | ---: |
| Reserva | Fechada | Ocioso | Ocioso | 83938384858 |
| Programação | Fechada | Ocioso | Ocioso | 83938522880 |
| Conferência | Fechada | Ocioso | Ocioso | 83938561468 |
| Publicação | Aberta | Ocioso | Ocioso | 83938575480 |
| Supervisão | Aberta | Ocioso | Ocioso | 154213340745 |
| Parada | Fechada | Ocioso | Ocioso | 154214326894 |

Cada leitura descreve o instante da observação. Um motor ocioso na amostra não significa ausência de tráfego ao longo do intervalo. Os registros das três primeiras rodadas e das consultas DNS nas interfaces `pon0`, `pon0.600` e `pon0.303` ficaram entre a abertura e a parada. A geração 10 iniciou seus testes de tráfego depois da parada da geração 9.

## Validação local

| Ambiente | Resultado |
| --- | --- |
| Imagem de RAM | Recompilação idêntica com `bash openwrt/build.sh --recheck`. Kernel MIPS de 9.277.952 bytes, 459 entradas no initramfs e DTB de 9.511 bytes. O compilador da árvore ainda emite o aviso herdado `unit_address_vs_reg` em `/soc`. |
| PC | 267 testes na suíte completa e 245 na rápida, com casos em comum. As duas suítes incluem a conferência dos quatro indicadores de fila e a compatibilidade com os dois formatos anteriores. |
| Backlog | Nove testes do verificador passaram. As quatro tabelas de filas, tráfego, interrupções e contadores OMCI foram comparadas aos valores exportados, incluindo unidades e ordem das rodadas. A conferência incluiu as 20 colunas do CSV, a vinculação das 29 fichas às sete etapas, as dependências e os links locais do backlog. A identificação do kernel também foi comparada ao relatório e às três leituras simuladas. |
| Memória | Oito testes em C passaram com AddressSanitizer, UndefinedBehaviorSanitizer e LeakSanitizer no PC, com fontes somente para leitura e rede isolada. |
| PC e MIPS emulado | O [teste compartilhado](../gpon/test_shared.py) conferiu as filas e os anéis, 30 falhas de rota I²C, 644 contagens inválidas de aplicação do perfil e as sequências OMCI de 13 e 42 solicitações. Cada arquitetura testou 12 ordens de criação e remoção e 20 recusas previstas. |
| MIPS em rede isolada | 38 testes de Wi-Fi, GPON, VLAN e LuCI. A bridge virtual entregou por execução 480 quadros sequenciais, 1.920 no conjunto dos testes por par e 4.800 com os emissores concorrentes, sem cópias para a PON. O par Ethernet do AP representa a bridge. Não houve medição do rádio. |
| QEMU | O [ensaio](../gpon/test_vm.py) terminou com `UF_ONU_VM_OK`. O reprocessamento do registro reproduziu exatamente os registros de filas e tráfego e o ZIP de recuperação. |
| Kit | Duas gerações produziram arquivos idênticos. Depois da extração foram conferidos os 66 arquivos, o manifesto, as comparações individuais, a série completa e os exemplos do kit. A comparação com a série anterior recusou a troca de ZIP. O kit detectou ocupação indevida em RX e em TX na parada e aceitou o registro anterior sem atestar drenagem. |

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
| Sinal | 6 → 7 | 130 → 131 | 11 → 12 | 3,879 | 15,896 |
| Alimentação | 8 → 9 | 131 → 132 | 250 → 251 | 1,867 | 11,412 |
| Isolamento | 9 → 10 | 132 → 133 | 251 → 252 | 2,748 | 12,122 |
| Prazo de supervisão | 10 → 11 | 133 → 134 | 252 → 253 | 2,559 | 9,817 |

Os intervalos começam no pedido de falha. O fechamento termina quando a interface fica inativa e a retomada termina após a troca UDP de 1.472 bytes. Em cada falha havia um descritor de dados TX pendente, um quadro descartado sem serviço e um endereço IPv4 residual. A nova geração aguardou a retirada do endereço.

### Tráfego no convidado

As 11 rodadas entregaram 352 de 352 ecos UDP de 1.024 bytes. O teste confirmou oito concessões DHCP na VLAN 600, 14 consultas DNS e MTU IPv4 de 1.500 bytes. Em cada sentido, o convidado transferiu 32.768 bytes no teste TCP sequencial e 26.624 bytes UDP e 131.072 bytes TCP nos testes simultâneos.

| Rodada | Interface | Sessão / geração | DNS | Eco p50 em ms | Eco p95 em ms | UDP simultâneo por sentido em Mbit/s | TCP simultâneo por sentido em Mbit/s |
| ---: | --- | ---: | ---: | ---: | ---: | ---: | ---: |
| 1 | `pon0` | 2 / 9 | 1 | 0,058 | 0,140 | 39,809 | 101,821 |
| 2 | `pon0.600` | 2 / 9 | 4 | 0,063 | 0,171 | 9,249 | 88,598 |
| 3 | `pon0.303` | 2 / 9 | 1 | 0,048 | 0,142 | 8,709 | 135,245 |
| 4 | `pon0.600` | 2 / 10 | 1 | 0,047 | 0,119 | 17,571 | 85,626 |
| 5 | `pon0` | 2 / 10 | 1 | 0,043 | 0,106 | 106,789 | 145,245 |
| 6 | `pon0.600` | 130 / 11 | 1 | 0,070 | 0,239 | 62,113 | 81,600 |
| 7 | `pon0.600` | 131 / 12 | 1 | 0,271 | 0,572 | 15,740 | 55,428 |
| 8 | `pon0.600` | 131 / 250 | 1 | 0,049 | 0,116 | 20,903 | 90,590 |
| 9 | `pon0.600` | 132 / 251 | 1 | 0,054 | 0,145 | 15,244 | 85,168 |
| 10 | `pon0.600` | 133 / 252 | 1 | 0,046 | 0,108 | 9,548 | 142,840 |
| 11 | `pon0.600` | 134 / 253 | 1 | 0,049 | 0,131 | 8,601 | 137,826 |

Os tempos incluem o escalonamento da máquina virtual e a resposta do par. Eles não estimam a latência ou a capacidade da fibra.

### Retomada da bridge virtual

O [teste isolado](../test_bridge.py) passou três vezes com a mesma imagem. A tabela apresenta a mediana de cada tempo a partir do comando para reativar a interface. A troca simultânea termina quando o teste recebe um quadro de 1.514 bytes em cada sentido.

| Interface | Encaminhamento em ms | DHCP em ms | Troca simultânea em ms |
| --- | ---: | ---: | ---: |
| lan1 | 4,405 | 23,620 | 23,724 |
| lan2 | 4,998 | 25,473 | 25,543 |
| lan3 | 5,146 | 24,697 | 24,842 |
| lan4 | 5,094 | 22,425 | 22,491 |
| ap0 | 3,028 | 28,381 | 28,482 |

### Tráfego concorrente durante as quedas

Cada interface ativa enviou 48 quadros para **cada uma** das demais. Uma barreira sincronizou os emissores em quatro rajadas. O teste verificou os bytes e a ordem por caminho, rejeitou cópias extras e manteve a escuta em `pon0` e na interface desativada. Conferiu também os contadores de pacotes, bytes, erros e descartes nas duas pontas de cada par virtual ativo. Os contadores incluem outros protocolos, por isso servem como piso para pacotes e bytes. A contagem exata usa os quadros de teste.

| Estado | Caminhos | Quadros | Bytes por porta e sentido | 1º ensaio em ms | 2º em ms | 3º em ms | Mediana em Mbit/s por porta e sentido |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| Antes das quedas | 20 | 960 | 131.072 | 5,948 | 6,965 | 7,995 | 150,6 |
| lan1 desligada | 12 | 576 | 98.304 | 3,700 | 9,646 | 3,663 | 212,6 |
| lan2 desligada | 12 | 576 | 98.304 | 3,939 | 4,217 | 5,078 | 186,5 |
| lan3 desligada | 12 | 576 | 98.304 | 5,026 | 4,678 | 4,724 | 166,5 |
| lan4 desligada | 12 | 576 | 98.304 | 3,347 | 4,697 | 4,516 | 174,1 |
| ap0 desligada | 12 | 576 | 98.304 | 4,393 | 4,105 | 5,089 | 179,0 |
| Após as retomadas | 20 | 960 | 131.072 | 5,474 | 16,408 | 6,496 | 161,4 |

Cada execução entregou 4.800 de 4.800 quadros em sete janelas de tráfego concorrente, com 2.880 durante as cinco quedas. Nenhum quadro de teste apareceu na interface errada. Os contadores das pontas ativas não indicaram novos erros ou descartes. O par Ethernet do AP participou de 1.920 desses quadros. Os testes anteriores por par e em sequência continuam separados desta contagem.

A taxa usa os bytes após o cabeçalho Ethernet de 14 bytes e o intervalo comum até a última recepção. Inclui o escalonamento do PC, a sincronização e o processamento em Python. É uma referência para repetir este teste virtual. A negociação das LANs, o DMA da placa e o rádio continuam sem medição nesta versão.

### Como conferir sem acessar a placa

Para reproduzir os testes de retirada do serviço e dos anéis com uma árvore já compilada, execute `python3 -B openwrt/gpon/test_shared.py` com `UF_QEMU_MIPS` apontando para o emulador estático. Para os testes da bridge e do controlador, consulte o [guia de execução](../README.md).

Na raiz do repositório, com os dois arquivos ZIP presentes, execute os seguintes comandos.

```sh
python3 -B openwrt/offline.py --serie-qemu openwrt/history/artifacts/QEMU-24c774b8.zip --json
python3 -B openwrt/offline.py --trafego openwrt/gpon/exemplo-trafego.json --serie-qemu openwrt/history/artifacts/QEMU-24c774b8.zip --json
python3 -B openwrt/offline.py --olt openwrt/gpon/exemplo-olt.json --onu openwrt/gpon/exemplo-onu.txt --filas openwrt/gpon/exemplo-filas.json --wan openwrt/gpon/exemplo-wan.txt --descritores-omci openwrt/gpon/exemplo-descritores.json --json
python3 -B openwrt/offline.py --matriz-lan openwrt/gpon/exemplo-lan.json --json
python3 -B scripts/test_backlog.py
python3 -B scripts/check_backlog.py --artefatos
```

## Artefatos

| Arquivo | Bytes | SHA-256 |
| --- | ---: | --- |
| `openwrt/UF-WIFI-RAM.uImage` no kit desta versão | 4138215 | `b4c825a5b64d3c515fb7d5c89ec2511c91451031815feb7e08151ca8ff6b9746` |
| `openwrt/UF-WIFI.dtb` no kit desta versão | 9511 | `165a7f1f481afd0eafda51b4c2d3cef7c5157bd3b8fd56f674b59fbac6335b9c` |
| `artifacts/UF-WIFI-RAM-24c774b8.zip` | 4288574 | `d48a071574a2da6129252aaf8f43f9de75152222b2049cdbd99a775ee005badc` |
| `artifacts/QEMU-24c774b8.zip` | 10966 | `e7c5113bb8bff5d536fb14c96db88d32a078122e78f5d4f5fac94ba8ee2f594f` |
| [gpon/exemplo-trafego.json](../gpon/exemplo-trafego.json) | 19612 | `55bd7b7d33c9cf874f31165ed51bfb91d39a09a51a33c153b9a9433f136c6874` |
| [gpon/exemplo-protecao.json](../gpon/exemplo-protecao.json) | 7290 | `4f349dc66f1c6f8f77f5689e633f9b2867410e0d819a0982d09558ab40e420f8` |
| [gpon/exemplo-filas.json](../gpon/exemplo-filas.json) | 3944 | `fd35491da87058896ff5fe493ee9e8ff29d0fe122145d2da2ccb047a0942998d` |
| [gpon/exemplo-descritores.json](../gpon/exemplo-descritores.json) | 2144 | `d31ea3fbcbf040224e32f0840367315f4d0b0980c40bd1af46d0894f93e6443a` |

As notas do kernel têm SHA-256 `990dd13b7e0f968d6a84e1b3d4ba40d36a3db4acf4cbea5b7ecb0ae887146e25`. O kit inclui os registros de tráfego e de filas e os exemplos sintéticos de proteção e descritores OMCI. O ZIP das recuperações é separado.

## Cobertura por item

Os [29 itens](../../BACKLOG.md) continuam abertos. Cada linha identifica o alcance das evidências disponíveis.

| ID | Resultado |
| --- | --- |
| [GPON-01](../../BACKLOG.md#gpon-01) | PC · Com o adaptador simulado, o terminal recusou um seletor divergente, mudança de porta, falta de permissão, porta ocupada e consulta inconclusiva. O diagnóstico e os utilitários interromperam a operação diante de erro. Nenhuma porta real foi consultada. |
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
| [GPON-16](../../BACKLOG.md#gpon-16) | PC e MIPS emulado · 1.026 formatos de TX com 128 alterações por formato. QEMU · 159 devoluções alteradas recusadas por tipo de tráfego, duas devoluções íntegras aceitas e RX de 1.980 bytes. PC · Comparação com o driver em quatro descritores sintéticos, oito controles intactos e 896 alterações de um bit. |
| [GPON-17](../../BACKLOG.md#gpon-17) | PC e MIPS emulado · 36.720 configurações TX e 1.893.120 divergências por arquitetura. RX · Duas passagens de 128 bits, oito omissões, 18 trocas de memória ou configuração, 384 leituras de estado, 33 retenções e 4.088 conclusões tardias. QEMU · Quatro falhas de configuração durante um pedido OMCI impediram a resposta. |
| [GPON-18](../../BACKLOG.md#gpon-18) | QEMU · Quatro ofertas sem autorização, 121 falhas de leitura das filas, três reservas incorretas e 39 falhas antes da publicação recusadas. As quatro combinações de atividade em serviço foram aceitas. PC e MIPS emulado · 768 combinações de admissão e atividade e 25 casos de retirada por arquitetura. |
| [GPON-19](../../BACKLOG.md#gpon-19) | PC · As três rotas fictícias do arquivo de filas coincidiram com a tabela em C do convidado. Perfil real da OLT pendente. |
| [GPON-20](../../BACKLOG.md#gpon-20) | PC · Formato de registro testado com atenuação e capacidade de medir rajadas declaradas em dados fictícios. |
| [GPON-21](../../BACKLOG.md#gpon-21) | QEMU · 71 entradas automáticas em O5, incluindo 65 ensaios de falha do canal de gerenciamento. Um deles simulou uma resposta pendente sem posição no anel do GMAC. PC e MIPS emulado · 70 leituras inválidas recusadas durante a verificação da atribuição simulada. |
| [GPON-22](../../BACKLOG.md#gpon-22) | PC · Solicitação simulada em O5, falha do provedor e tratamento sem repetição testados. Método real indefinido. |
| [GPON-23](../../BACKLOG.md#gpon-23) | PC e MIPS emulado · Os 13 e os 42 pedidos OMCI coincidiram com o código C. As 12 ordens de criação e retirada e as 20 recusas previstas foram conferidas por arquitetura. |
| [GPON-24](../../BACKLOG.md#gpon-24) | PC e QEMU · Seis leituras das filas com admissão e atividade em cada sentido. Três rodadas de tráfego dentro da primeira concessão. O controlador recusou 60 falhas de leitura do GEM e confirmou oito observações virtuais em modo claro. |
| [GPON-25](../../BACKLOG.md#gpon-25) | QEMU · 352 de 352 ecos UDP e MTU IPv4 de 1.500 bytes. Nas 11 rodadas, cada sentido transferiu 32.768 bytes TCP em sequência e 131.072 no teste simultâneo. |
| [GPON-26](../../BACKLOG.md#gpon-26) | QEMU e MIPS emulado · Oito concessões na VLAN 600 e 14 consultas DNS com origem e interface de retorno confirmadas. IPv4 antigo bloqueado em pon0 e cinco VLANs. |
| [GPON-27](../../BACKLOG.md#gpon-27) | QEMU · Quatro retiradas e retomadas cronometradas. Cada retomada confirmou dois pedidos e duas respostas OMCI. Os vínculos, a WAN e os contadores coincidiram com as rodadas de tráfego. |
| [GPON-28](../../BACKLOG.md#gpon-28) | Bridge isolada · Por ensaio, o par do AP participou de 192 quadros em sequência, 768 por par e 1.920 com emissores concorrentes. Recuperou DHCP e tráfego. Rádio sem ensaio físico. |
| [GPON-29](../../BACKLOG.md#gpon-29) | PC · Kit de 66 arquivos reproduzido e conferido. A conferência local cruzou oito artefatos. Os 29 critérios físicos continuam abertos. |
