# UF-WIFI rev. A · Prazos de reset, leituras do controlador e recuperação da LAN

**RAM b7b0a20e · 22 de dezembro de 2026** · [Backlog](../../BACKLOG.md) · [Roteiro](../../ROADMAP.md) · [Matrizes de preparação](../../PREPARO.md)

Esta versão interrompe a inicialização simulada quando expira o prazo de uma das cinco fases. O leitor do controlador rejeita respostas incompletas e preserva a última amostra válida. O kit também compara medições de LAN anteriores e posteriores à queda de cada enlace.

**A conexão GPON física continua sem comprovação. Mantenha a fibra desconectada.** A equipe de bancada ainda precisa identificar e medir o circuito do transceptor, definir os limites físicos, integrar o controle da via e das filas DMA e verificar o serviço em uma OLT autorizada. Esta rodada usou testes locais, MIPS emulado e QEMU sem interface externa. Não houve acesso à placa, à serial física ou à flash. A última imagem instalada documentada permanece `9c457380`.

## Reset da via e do MAC

Em [GPON-13](../../BACKLOG.md#gpon-13) e [GPON-14](../../BACKLOG.md#gpon-14), o [controlador de reset](../gpon/reset_writer.c) recebe cinco prazos absolutos na mesma base monotônica. Cada fase respeita também o prazo total. Uma nova consulta não reinicia a contagem. Os testes rejeitam um limite ausente ou uma sequência que regride. Os números de tempo usados nos testes são artificiais.

| Fase | Pontos de vencimento no autoteste | Escritas realizadas antes do vencimento no cenário do QEMU |
| --- | ---: | --- |
| Seleção do modo | 3 | Nenhuma |
| Espera de sincronismo | 6 | Nenhuma |
| Clock e início do reset | 9 | Apenas o clock |
| Liberação do reset | 3 | Clock e início do reset. O bit de reset permanece ativo |
| Espera da conclusão | 4 | Clock, início e liberação do reset |

O [autoteste](../gpon/test_reset.c) verificou os 25 pontos das cinco fases e os 28 pontos do prazo global, incluindo as verificações fora dessas fases. Também simulou 40 mudanças de modo com a indicação independente de sincronismo ainda positiva. Em cada uma, o teste exigiu a interrupção da sequência e a retenção do resultado.

O escritor agora exige que o barramento confirme a mudança em cada um dos três comandos. Nos três testes em que o valor final parecia correto mas a operação não registrou alteração, a tentativa terminou sem repetição. A sequência verifica o clock antes de concluir a preparação e confirma o reset ativo em três leituras antes da liberação. Os seis casos de mudança inesperada dos dois bits impediram o comando de liberação. Uma conclusão válida já na primeira leitura após a liberação é contabilizada uma única vez.

O [modelo da via](../gpon/vm/guest_lane.h) e o [controlador virtual](../gpon/vm/fixture.c) verificaram os cinco vencimentos da tabela. Nenhum abriu uma nova sessão ou tentou uma escrita de recuperação. O teste seguinte foi recusado no mesmo vínculo. O histórico inicial acumulou 300 falhas induzidas e a última leitura registrou 414, com nova partida bloqueada após desligamento sem confirmação.

A [compilação](../build.sh) manteve o escritor de reset fora do kernel da placa. O comando `uf-gpon test-reset` executa o [binário MIPS verificado](../gpon/reset.sha256) sobre uma cópia em memória. O [verificador](../gpon/replay_reset.py) exige as três mensagens de sucesso em ordem e uma confirmação de saída. A via física e os tempos de rajada exigem validação independente.

## Leituras de estado

A compilação otimizada revelou que uma leitura sem valor poderia deixar um campo indefinido. A correção foi aplicada em [uf_word](../gpon/rtl9607c_gpon.h), usado também pelo diagnóstico do driver. Uma leitura começa com o marcador inválido de todos os bits em um. O destino só recebe o valor após retorno zero e preenchimento válido.

O [teste compartilhado](../gpon/test_core.c) exercitou os casos abaixo em cada arquitetura para [GPON-15](../../BACKLOG.md#gpon-15) e [GPON-21](../../BACKLOG.md#gpon-21).

| Sequência | Sem valor | Retorno positivo com valor plausível |
| --- | ---: | ---: |
| Estado GTC | 9 | 9 |
| Preparação | 31 | 31 |
| Confirmação da atribuição de ONU-ID em O5 | 35 | 35 |

Os 150 casos por arquitetura interromperam a sequência na leitura injetada. O autoteste de partida também interrompeu a transação quando uma das 353 leituras do percurso de referência falhou, retornou todos os bits em um, omitiu o valor ou indicou retorno positivo. A versão intermediária `a214b9fc` ficou fora do kit final. Os registros abaixo pertencem à nova execução da imagem corrigida.

## LAN antes e depois da queda

Para [GPON-06](../../BACKLOG.md#gpon-06), a opção `--matriz-lan` compara os quatro conectores, as portas lógicas e os PHY com a árvore da placa. O [exemplo](../gpon/exemplo-lan.json) contém 16 medições fictícias de vazão e perda, uma por sentido antes e depois de cada queda. O tempo de retorno vai da reconexão à confirmação de tráfego nos dois sentidos.

O [comparador](../bench_records.py) aplica as metas antes de arredondar e sinaliza conectores repetidos, erros, descartes, quadros na porta errada, carga acima da capacidade negociada e mudança de velocidade ou duplex. Os testes cruzaram as medições com quatro relatórios artificiais do monitor. Sem relatórios, o campo `portas_conferidas` permanece falso. Os valores do exemplo não definem metas para a placa. A bridge virtual tem resultados próprios abaixo.

## Validação local

| Ambiente | Resultado |
| --- | --- |
| Imagem de RAM | Recompilação idêntica com `bash openwrt/build.sh --recheck`. Kernel MIPS de 9.277.952 bytes, 459 entradas no initramfs e DTB de 9.511 bytes. O compilador da árvore ainda emite o aviso herdado `unit_address_vs_reg` em `/soc`. |
| PC | 254 testes na suíte completa e 232 na rápida, com casos em comum. Ambas conferem o histórico do DMA de gerenciamento, inclusive contagens de respostas ausentes ou indevidas após a retirada. |
| Backlog | Oito testes do verificador passaram. As três tabelas de tráfego, interrupções e contadores OMCI foram comparadas aos valores exportados, incluindo unidades e ordem das rodadas. A conferência incluiu as 20 colunas do CSV, a vinculação das 29 fichas às sete etapas, as dependências e os links locais do backlog. A identificação do kernel também foi comparada ao relatório e às três leituras simuladas. |
| Memória | Oito testes em C passaram com AddressSanitizer, UndefinedBehaviorSanitizer e LeakSanitizer no PC, com fontes somente para leitura e rede isolada. |
| PC e MIPS emulado | O [teste compartilhado](../gpon/test_shared.py) conferiu as filas e os anéis, 30 falhas de rota I²C, 644 contagens inválidas de aplicação do perfil e as sequências OMCI de 13 e 42 solicitações. Cada arquitetura testou 12 ordens de criação e remoção e 20 recusas previstas. |
| MIPS em rede isolada | 38 testes de Wi-Fi, GPON, VLAN e LuCI. A bridge virtual entregou por execução 480 quadros sequenciais, 1.920 no conjunto dos testes por par e 4.800 com os emissores concorrentes, sem cópias para a PON. O par Ethernet do AP representa a bridge. Não houve medição do rádio. |
| QEMU | O [ensaio](../gpon/test_vm.py) terminou com `UF_ONU_VM_OK`. O reprocessamento do registro reproduziu exatamente o JSON de tráfego e o ZIP de recuperação. |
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
| Sinal | 6 → 7 | 126 → 127 | 11 → 12 | 2,586 | 8,721 |
| Alimentação | 8 → 9 | 127 → 128 | 151 → 152 | 1,989 | 9,027 |
| Isolamento | 9 → 10 | 128 → 129 | 152 → 153 | 1,959 | 8,913 |
| Prazo de supervisão | 10 → 11 | 129 → 130 | 153 → 154 | 1,796 | 8,598 |

Os intervalos começam no pedido de falha. O fechamento termina quando a interface fica inativa e a retomada termina após a troca UDP de 1.472 bytes. Em cada falha havia um descritor de dados TX pendente, um quadro descartado sem serviço e um endereço IPv4 residual. A nova geração aguardou a retirada do endereço.

### Tráfego no convidado

As 11 rodadas entregaram 352 de 352 ecos UDP de 1.024 bytes. O teste confirmou oito concessões DHCP na VLAN 600, 14 consultas DNS e MTU IPv4 de 1.500 bytes. Em cada sentido, o convidado transferiu 32.768 bytes no teste TCP sequencial e 26.624 bytes UDP e 131.072 bytes TCP nos testes simultâneos.

| Rodada | Interface | Sessão / geração | DNS | Eco p50 em ms | Eco p95 em ms | UDP simultâneo por sentido em Mbit/s | TCP simultâneo por sentido em Mbit/s |
| ---: | --- | ---: | ---: | ---: | ---: | ---: | ---: |
| 1 | `pon0` | 2 / 9 | 1 | 0,040 | 0,179 | 15,240 | 90,857 |
| 2 | `pon0.600` | 2 / 9 | 4 | 0,045 | 0,094 | 20,990 | 155,175 |
| 3 | `pon0.303` | 2 / 9 | 1 | 0,045 | 0,102 | 92,367 | 137,291 |
| 4 | `pon0.600` | 2 / 10 | 1 | 0,052 | 0,101 | 71,039 | 127,378 |
| 5 | `pon0` | 2 / 10 | 1 | 0,041 | 0,103 | 115,024 | 151,652 |
| 6 | `pon0.600` | 126 / 11 | 1 | 0,047 | 0,127 | 97,001 | 142,756 |
| 7 | `pon0.600` | 127 / 12 | 1 | 0,048 | 0,121 | 10,588 | 149,942 |
| 8 | `pon0.600` | 127 / 151 | 1 | 0,046 | 0,126 | 106,638 | 151,269 |
| 9 | `pon0.600` | 128 / 152 | 1 | 0,050 | 0,113 | 18,261 | 102,857 |
| 10 | `pon0.600` | 129 / 153 | 1 | 0,049 | 0,106 | 53,946 | 98,348 |
| 11 | `pon0.600` | 130 / 154 | 1 | 0,044 | 0,108 | 27,585 | 133,808 |

Os tempos incluem o escalonamento da máquina virtual e a resposta do par. Eles não estimam a latência ou a capacidade da fibra.

### Retomada da bridge virtual

O [teste isolado](../test_bridge.py) passou três vezes com a mesma imagem. A tabela apresenta a mediana de cada tempo a partir do comando para reativar a interface. A troca simultânea termina quando o teste recebe um quadro de 1.514 bytes em cada sentido.

| Interface | Encaminhamento em ms | DHCP em ms | Troca simultânea em ms |
| --- | ---: | ---: | ---: |
| lan1 | 5,183 | 24,661 | 24,777 |
| lan2 | 5,560 | 22,941 | 23,078 |
| lan3 | 7,689 | 29,062 | 29,186 |
| lan4 | 5,856 | 24,863 | 24,984 |
| ap0 | 5,311 | 26,616 | 26,708 |

### Tráfego concorrente durante as quedas

Cada interface ativa enviou 48 quadros para **cada uma** das demais. Uma barreira sincronizou os emissores em quatro rajadas. O teste verificou os bytes e a ordem por caminho, rejeitou cópias extras e manteve a escuta em `pon0` e na interface desativada. Conferiu também os contadores de pacotes, bytes, erros e descartes nas duas pontas de cada par virtual ativo. Os contadores incluem outros protocolos, por isso servem como piso para pacotes e bytes. A contagem exata usa os quadros de teste.

| Estado | Caminhos | Quadros | Bytes por porta e sentido | 1º ensaio em ms | 2º em ms | 3º em ms | Mediana em Mbit/s por porta e sentido |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| Antes das quedas | 20 | 960 | 131.072 | 7,616 | 5,733 | 7,240 | 144,8 |
| lan1 desligada | 12 | 576 | 98.304 | 7,005 | 9,008 | 3,664 | 112,3 |
| lan2 desligada | 12 | 576 | 98.304 | 8,338 | 10,580 | 3,113 | 94,3 |
| lan3 desligada | 12 | 576 | 98.304 | 4,277 | 6,229 | 4,470 | 175,9 |
| lan4 desligada | 12 | 576 | 98.304 | 9,105 | 8,333 | 6,420 | 94,4 |
| ap0 desligada | 12 | 576 | 98.304 | 6,026 | 5,548 | 6,824 | 130,5 |
| Após as retomadas | 20 | 960 | 131.072 | 11,295 | 8,031 | 9,836 | 106,6 |

Cada execução entregou 4.800 de 4.800 quadros em sete janelas de tráfego concorrente, com 2.880 durante as cinco quedas. Nenhum quadro de teste apareceu na interface errada. Os contadores das pontas ativas não indicaram novos erros ou descartes. O par Ethernet do AP participou de 1.920 desses quadros. Os testes anteriores por par e em sequência continuam separados desta contagem.

A taxa usa os bytes após o cabeçalho Ethernet de 14 bytes e o intervalo comum até a última recepção. Inclui o escalonamento do PC, a sincronização e o processamento em Python. É uma referência para repetir este teste virtual. A negociação das LANs, o DMA da placa e o rádio continuam sem medição nesta versão.

### Como conferir sem acessar a placa

Para reproduzir as verificações de transmissão com uma árvore já compilada, execute `python3 -B openwrt/gpon/test_shared.py` com `UF_QEMU_MIPS` apontando para o emulador estático. Para os testes da bridge e do controlador, consulte o [guia de execução](../README.md).

Na raiz do repositório, com os dois arquivos ZIP presentes, execute os seguintes comandos.

```sh
python3 -B openwrt/offline.py --serie-qemu openwrt/history/artifacts/QEMU-b7b0a20e.zip --json
python3 -B openwrt/offline.py --trafego openwrt/gpon/exemplo-trafego.json --serie-qemu openwrt/history/artifacts/QEMU-b7b0a20e.zip --json
python3 -B openwrt/offline.py --matriz-lan openwrt/gpon/exemplo-lan.json --json
python3 -B scripts/test_backlog.py
python3 -B scripts/check_backlog.py --artefatos
```

## Artefatos

| Arquivo | Bytes | SHA-256 |
| --- | ---: | --- |
| `openwrt/UF-WIFI-RAM.uImage` no kit desta versão | 4137783 | `bd0e922f35fa0fb6d0a72a8e35d06f22ef8c557214060d2ff79d7957e67a2e0a` |
| `openwrt/UF-WIFI.dtb` no kit desta versão | 9511 | `165a7f1f481afd0eafda51b4c2d3cef7c5157bd3b8fd56f674b59fbac6335b9c` |
| `artifacts/UF-WIFI-RAM-b7b0a20e.zip` | 4280350 | `9c766e4dd89bebf5b2cf26f29328a9a7025d7c4f755580f77ad1cc475d9b9872` |
| `artifacts/QEMU-b7b0a20e.zip` | 10966 | `3583b2e0586b28719b0fc52987724a5f4b5a8ff5aeefa320a6aac44e80c5f723` |
| [gpon/exemplo-trafego.json](../gpon/exemplo-trafego.json) | 19605 | `707dacecc104e034e7e94e7aad9f6f8ce1603520874e9198a4138886a29cab39` |
| [gpon/exemplo-protecao.json](../gpon/exemplo-protecao.json) | 7290 | `feee2f9065a65b594fa19414c8e021c0bedd3f769447c3e2770e00006dddb0a2` |

As notas do kernel têm SHA-256 `d394fbdc71e669de0b71faa484a0ed9d224d1e79d4b28d87d5fc91519f9c7fa8`. O kit inclui os registros de tráfego e o exemplo fictício de proteção. O ZIP das recuperações é separado.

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
| [GPON-18](../../BACKLOG.md#gpon-18) | QEMU · Quatro ofertas fora do perfil, 76 falhas de leitura das filas e três reservas incorretas recusadas. PC e MIPS emulado · 19 casos de retirada por arquitetura. |
| [GPON-19](../../BACKLOG.md#gpon-19) | PC · As três rotas fictícias do arquivo de filas coincidiram com a tabela em C do convidado. Perfil real da OLT pendente. |
| [GPON-20](../../BACKLOG.md#gpon-20) | PC · Formato de registro testado com atenuação e capacidade de medir rajadas declaradas em dados fictícios. |
| [GPON-21](../../BACKLOG.md#gpon-21) | QEMU · 67 entradas automáticas em O5, incluindo 61 ensaios de falha do canal de gerenciamento. Um deles simulou uma resposta pendente sem posição no anel do GMAC. PC e MIPS emulado · 70 leituras inválidas recusadas durante a verificação da atribuição simulada. |
| [GPON-22](../../BACKLOG.md#gpon-22) | PC · Solicitação simulada em O5, falha do provedor e tratamento sem repetição testados. Método real indefinido. |
| [GPON-23](../../BACKLOG.md#gpon-23) | PC e MIPS emulado · Os 13 e os 42 pedidos OMCI coincidiram com o código C. As 12 ordens de criação e retirada e as 20 recusas previstas foram conferidas por arquitetura. |
| [GPON-24](../../BACKLOG.md#gpon-24) | PC e QEMU · Correspondência de filas por geração, 45 falhas de leitura do GEM recusadas e oito observações virtuais em modo claro conferidas. |
| [GPON-25](../../BACKLOG.md#gpon-25) | QEMU · 352 de 352 ecos UDP e MTU IPv4 de 1.500 bytes. Nas 11 rodadas, cada sentido transferiu 32.768 bytes TCP em sequência e 131.072 no teste simultâneo. |
| [GPON-26](../../BACKLOG.md#gpon-26) | QEMU e MIPS emulado · Oito concessões na VLAN 600 e 14 consultas DNS com origem e interface de retorno confirmadas. IPv4 antigo bloqueado em pon0 e cinco VLANs. |
| [GPON-27](../../BACKLOG.md#gpon-27) | QEMU · Quatro retiradas e retomadas cronometradas. Cada retomada confirmou dois pedidos e duas respostas OMCI. Os vínculos, a WAN e os contadores coincidiram com as rodadas de tráfego. |
| [GPON-28](../../BACKLOG.md#gpon-28) | Bridge isolada · Por ensaio, o par do AP participou de 192 quadros em sequência, 768 por par e 1.920 com emissores concorrentes. Recuperou DHCP e tráfego. Rádio sem ensaio físico. |
| [GPON-29](../../BACKLOG.md#gpon-29) | PC · Kit de 64 arquivos reproduzido e conferido. A conferência local cruzou seis artefatos. Os 29 critérios físicos continuam abertos. |
