# UF-WIFI rev. A · Estabilização e corte da alimentação óptica

**RAM a45748e5 · 22 de dezembro de 2026** · [Backlog](../../BACKLOG.md) · [Roteiro](../../ROADMAP.md) · [Preparação](../../PREPARO.md)

O [controlador](../gpon/rtl9607c_controller.c) passou a exigir dois limites adicionais da implementação da placa. O primeiro define por quanto tempo aguardar após confirmar a alimentação. O segundo limita a parada até a última leitura que confirma o corte. O código recusa o preparo automático quando falta qualquer um dos tempos ou quando a estabilização ocupa todo o prazo de partida.

**A conexão GPON física continua pendente. Mantenha a fibra desconectada.** Esta validação usou o PC, MIPS emulado e QEMU sem interface externa. Não houve acesso à placa, à serial física ou à flash. A última imagem instalada documentada permanece `9c457380`. Faltam a identificação elétrica da revisão, o controle do transceptor, as filas e interrupções físicas, o agendador e o registro em OLT de teste.

## GPON-09 e GPON-11 · Sequência do controlador

1. Antes de pedir energia, o controlador confirma a inibição de TX, lê a ausência de alimentação e confere a inibição novamente. Se essa sequência falhar, o controlador libera a referência do barramento sem pedir energia.
2. O prazo global começa antes do comando de alimentação. O [intervalo de estabilização](../gpon/rtl9607c_rxtx.c) começa depois da primeira confirmação independente de alimentação. Entre as verificações de inibição e de alimentação, o controlador solicita esperas de até um milissegundo. A última verificação precisa terminar antes do prazo global. A conferência do perfil só começa depois dessa etapa.
3. A parada mede o tempo desde a entrada na rotina, incluindo o fechamento da admissão e o bloqueio da interrupção quando há sessão ativa. Mesmo se o tempo já esgotou ou se a inibição está incerta, o controlador solicita o corte. Confere a alimentação desligada, a inibição e novamente a alimentação desligada. Uma falha ou demora excessiva bloqueia nova conexão ao controlador e preserva a primeira causa registrada.

O Linux pode demorar para retomar a tarefa ou ficar aguardando uma operação do responsável pela placa. O relógio detecta um retorno tardio. A proteção contínua exige intertravamento elétrico independente e limites próprios de cada operação. Os tempos de simulação não definem esses limites.

O [teste com relógio controlado](../gpon/test_supply.c) executou as funções da imagem recompiladas para PC e MIPS. Em cada arquitetura passaram 28 casos de estabilização e 28 de desligamento. As verificações incluem espera curta ou longa, relógio parado ou regressivo, perda de sinal em cada amostra, falha ao pedir o corte, prazo exato e excesso de um nanossegundo. Os retornos tardios bloquearam a reutilização mesmo quando as duas leituras indicaram alimentação ausente.

O [convidado](../gpon/vm/fixture.c) recusou três configurações de tempo inválidas antes de energizar o modelo. A perda de inibição antes do pedido, a perda do retorno durante a espera, o vencimento da partida e a perda de inibição ao fim da espera impediram a calibração. Em três dessas falhas o modelo já estava energizado e confirmou o corte duas vezes. O primeiro caso terminou antes do pedido de energia.

## GPON-09 · Como interpretar os tempos

O [exemplo v3](../gpon/exemplo-protecao.json) contém sete tentativas e 73 eventos **fictícios**. O [comparador](../measurements.py) inclui a incerteza dos dois extremos de cada intervalo. Em caso de falha, o tempo total começa na falha observada. O tempo do controlador começa na entrada da rotina de parada. Ambos terminam na segunda confirmação do corte. Os máximos de partida cobrem os marcos de cada tentativa até o evento anterior à parada.

| Ensaio fictício | Eventos | Estabilização mínima em µs | Partida máxima em µs | Desligamento total máximo em µs | Parada do controlador máxima em µs |
| --- | ---: | ---: | ---: | ---: | ---: |
| `partida` | 9 | 71 | 129 | 35 | 35 |
| `reset` | 11 | 71 | 179 | 35 | 35 |
| `erro_i2c` | 9 | 71 | 129 | 54 | 35 |
| `perda_alimentacao` | 9 | 71 | 129 | 54 | 35 |
| `dma_antes_reset` | 10 | 71 | 154 | 36 | 30 |
| `dma_apos_reset` | 12 | 71 | 189 | 36 | 30 |
| `dma_antes_o2` | 13 | 71 | 202 | 36 | 30 |

A [matriz de tempos](../test_offline.py) conferiu 396 combinações de limites com estes mesmos registros. Vinte atenderam simultaneamente às restrições do controlador, aos limites documentados fictícios e às medições ajustadas. As outras 376 apresentaram divergências.

No erro de I²C, 19 µs transcorreram entre a falha e a entrada na parada simulada. Medir somente o tempo do controlador omitiria esse trecho. Os formatos anteriores continuam legíveis e contêm uma só confirmação do corte. O [guia](../gpon/BANCADA.md) descreve as unidades e os registros independentes.

## GPON-29 · Tentativas registradas

O [histórico desta rodada](TENTATIVAS-a45748e5.csv) contém 38 registros para os 29 itens. O resultado de cada linha vale para o ambiente e o limite indicados. As 30 aprovações correspondem a verificações locais. A coluna de próxima ação registra o trabalho que continua pendente.

| Ambiente de teste | Aprovado | Falhou | Inconclusivo | Não aplicável |
| --- | ---: | ---: | ---: | ---: |
| PC | 13 | 0 | 5 | 0 |
| MIPS emulado | 5 | 0 | 0 | 0 |
| QEMU | 12 | 1 | 2 | 0 |

As cinco conclusões pendentes no PC envolvem a identificação do transceptor, o perfil da OLT, a montagem da bancada, a autenticação adicional e o escopo do rádio. As duas primeiras execuções do QEMU terminaram com código 143 antes da conclusão e permanecem inconclusivas. A terceira falhou ao injetar a perda de isolamento. O registro mostrou erro de protocolo no evento 34, sem detalhar qual verificação interna falhou.

O teste anterior pressupunha que aguardar o trabalhador do kernel garantia a conclusão de uma auditoria. O trabalhador pode reagendar a operação quando outro processo mantém o bloqueio RTNL. O [teste atualizado](../gpon/vm/fixture.c) força um adiamento sob RTNL. Ele confere que o quadro e o cursor ficaram parados e permite até oito chamadas enquanto ambos continuarem iguais. A primeira passagem efetiva precisa retirar o serviço imediatamente. O teste também distingue erros de preparo, parada, isolamento e recepção. Essa mudança não comprova a causa da falha anterior.

Na quarta execução, o convidado completou os ensaios e registrou `UF_ONU_VM_OK` e o desligamento. O processo externo terminou com código 143 antes de exportar os arquivos. A opção `--replay` do [verificador do QEMU](../gpon/test_vm.py) conferiu o cabeçalho, a identidade da imagem, o caminho original do registro e o encerramento do convidado. As verificações completas reproduziram os arquivos de tráfego e filas e o ZIP das quatro recuperações byte a byte. Nove casos inconsistentes foram recusados antes da exportação. As capturas parciais ficaram de fora das comparações.

O [modelo dos 29 itens](../../TENTATIVAS.csv) contém os critérios de aceite e os dados esperados. Os campos de resultado estão vazios. O [verificador](../../scripts/check_backlog.py) mantém separados os totais por ambiente e resultado. Uma tentativa aprovada em simulação não encerra um requisito físico.

## GPON-18 e GPON-24 · Registro da reserva

A [captura das filas](../gpon/exemplo-filas.json) veio do dispositivo virtual durante a sessão 2, revisão 4, geração 9. O [comparador](../queue_routes.py) selecionou a segunda das três rotas pela oferta e pelo vínculo. O formato `v3` acompanha a atividade por sentido nas seis observações. O formato anterior `v2` continua aceito para a sequência e a admissão, com `drenagem_conferida` igual a `false`.

| Etapa | Admissão RX e TX | Motor RX | Motor TX | Instante no relógio monotônico do convidado em ns |
| --- | --- | --- | --- | ---: |
| Reserva | Fechada | Ocioso | Ocioso | 92642513525 |
| Programação | Fechada | Ocioso | Ocioso | 92642644211 |
| Conferência | Fechada | Ocioso | Ocioso | 92642682284 |
| Publicação | Aberta | Ocioso | Ocioso | 92642694860 |
| Supervisão | Aberta | Ocioso | Ocioso | 160479150977 |
| Parada | Fechada | Ocioso | Ocioso | 160480159250 |

Cada leitura descreve o instante da observação. Um motor ocioso na amostra não significa ausência de tráfego ao longo do intervalo. Os registros das três primeiras rodadas e das consultas DNS nas interfaces `pon0`, `pon0.600` e `pon0.303` ficaram entre a abertura e a parada. A geração 10 iniciou seus testes de tráfego depois da parada da geração 9.

## Validação local

| Ambiente | Resultado |
| --- | --- |
| Imagem de RAM | Recompilação idêntica com `bash openwrt/build.sh --recheck`. Kernel MIPS de 9.277.952 bytes, 459 entradas no initramfs e DTB de 9.511 bytes. O compilador da árvore ainda emite o aviso herdado `unit_address_vs_reg` em `/soc`. |
| PC | 271 testes na suíte completa e 249 na rápida, com casos em comum. As duas suítes incluem 12 testes de proteção e a leitura dos formatos anteriores. |
| Backlog | 15 testes do verificador passaram. As seis tabelas de histórico, proteção, filas, tráfego, interrupções e contadores OMCI foram comparadas aos valores exportados, incluindo unidades e ordem das rodadas. Outros três testes verificaram a recuperação de uma exportação interrompida. A conferência incluiu as 20 colunas do CSV, a vinculação das 29 fichas às sete etapas, as dependências e os links locais do backlog. A identificação do kernel também foi comparada ao relatório e às três leituras simuladas. |
| Memória | Nove testes em C passaram com AddressSanitizer, UndefinedBehaviorSanitizer e LeakSanitizer no PC, com fontes somente para leitura e rede isolada. |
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
| Sinal | 6 → 7 | 130 → 131 | 11 → 12 | 3,479 | 11,936 |
| Alimentação | 8 → 9 | 131 → 132 | 250 → 251 | 2,271 | 11,799 |
| Isolamento | 9 → 10 | 132 → 133 | 251 → 252 | 1,919 | 10,263 |
| Prazo de supervisão | 10 → 11 | 133 → 134 | 252 → 253 | 1,930 | 9,509 |

Os intervalos começam no pedido de falha. O fechamento termina quando a interface fica inativa e a retomada termina após a troca UDP de 1.472 bytes. Em cada falha havia um descritor de dados TX pendente, um quadro descartado sem serviço e um endereço IPv4 residual. A nova geração aguardou a retirada do endereço.

### Tráfego no convidado

As 11 rodadas entregaram 352 de 352 ecos UDP de 1.024 bytes. O teste confirmou oito concessões DHCP na VLAN 600, 14 consultas DNS e MTU IPv4 de 1.500 bytes. Em cada sentido, o convidado transferiu 32.768 bytes no teste TCP sequencial e 26.624 bytes UDP e 131.072 bytes TCP nos testes simultâneos.

| Rodada | Interface | Sessão / geração | DNS | Eco p50 em ms | Eco p95 em ms | UDP simultâneo por sentido em Mbit/s | TCP simultâneo por sentido em Mbit/s |
| ---: | --- | ---: | ---: | ---: | ---: | ---: | ---: |
| 1 | `pon0` | 2 / 9 | 1 | 0,050 | 0,145 | 81,601 | 123,504 |
| 2 | `pon0.600` | 2 / 9 | 4 | 0,052 | 0,147 | 16,733 | 94,923 |
| 3 | `pon0.303` | 2 / 9 | 1 | 0,055 | 0,128 | 95,857 | 134,569 |
| 4 | `pon0.600` | 2 / 10 | 1 | 0,054 | 0,124 | 9,983 | 139,415 |
| 5 | `pon0` | 2 / 10 | 1 | 0,046 | 0,098 | 73,722 | 122,061 |
| 6 | `pon0.600` | 130 / 11 | 1 | 0,051 | 0,141 | 10,108 | 119,528 |
| 7 | `pon0.600` | 131 / 12 | 1 | 0,050 | 0,132 | 95,978 | 120,731 |
| 8 | `pon0.600` | 131 / 250 | 1 | 0,049 | 0,132 | 8,287 | 131,722 |
| 9 | `pon0.600` | 132 / 251 | 1 | 0,050 | 0,131 | 14,943 | 92,078 |
| 10 | `pon0.600` | 133 / 252 | 1 | 0,046 | 0,117 | 16,676 | 100,053 |
| 11 | `pon0.600` | 134 / 253 | 1 | 0,054 | 0,124 | 16,559 | 97,782 |

Os tempos incluem o escalonamento da máquina virtual e a resposta do par. Eles não estimam a latência ou a capacidade da fibra.

### Retomada da bridge virtual

O [teste isolado](../test_bridge.py) passou três vezes com a mesma imagem. A tabela apresenta a mediana de cada tempo a partir do comando para reativar a interface. A troca simultânea termina quando o teste recebe um quadro de 1.514 bytes em cada sentido.

| Interface | Encaminhamento em ms | DHCP em ms | Troca simultânea em ms |
| --- | ---: | ---: | ---: |
| lan1 | 5,380 | 23,151 | 23,286 |
| lan2 | 5,679 | 22,188 | 22,312 |
| lan3 | 6,704 | 24,832 | 24,979 |
| lan4 | 6,899 | 31,670 | 31,803 |
| ap0 | 6,153 | 20,331 | 20,454 |

### Tráfego concorrente durante as quedas

Cada interface ativa enviou 48 quadros para **cada uma** das demais. Uma barreira sincronizou os emissores em quatro rajadas. O teste verificou os bytes e a ordem por caminho, rejeitou cópias extras e manteve a escuta em `pon0` e na interface desativada. Conferiu também os contadores de pacotes, bytes, erros e descartes nas duas pontas de cada par virtual ativo. Os contadores incluem outros protocolos, por isso servem como piso para pacotes e bytes. A contagem exata usa os quadros de teste.

| Estado | Caminhos | Quadros | Bytes por porta e sentido | 1º ensaio em ms | 2º em ms | 3º em ms | Mediana em Mbit/s por porta e sentido |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| Antes das quedas | 20 | 960 | 131.072 | 10,469 | 10,382 | 10,526 | 100,2 |
| lan1 desligada | 12 | 576 | 98.304 | 6,201 | 6,078 | 5,661 | 129,4 |
| lan2 desligada | 12 | 576 | 98.304 | 7,900 | 7,039 | 6,064 | 111,7 |
| lan3 desligada | 12 | 576 | 98.304 | 6,961 | 7,477 | 6,514 | 113,0 |
| lan4 desligada | 12 | 576 | 98.304 | 7,679 | 6,512 | 6,983 | 112,6 |
| ap0 desligada | 12 | 576 | 98.304 | 7,143 | 7,070 | 6,248 | 111,2 |
| Após as retomadas | 20 | 960 | 131.072 | 6,045 | 10,832 | 14,133 | 96,8 |

Cada execução entregou 4.800 de 4.800 quadros em sete janelas de tráfego concorrente, com 2.880 durante as cinco quedas. Nenhum quadro de teste apareceu na interface errada. Os contadores das pontas ativas não indicaram novos erros ou descartes. O par Ethernet do AP participou de 1.920 desses quadros. Os testes anteriores por par e em sequência continuam separados desta contagem.

A taxa usa os bytes após o cabeçalho Ethernet de 14 bytes e o intervalo comum até a última recepção. Inclui o escalonamento do PC, a sincronização e o processamento em Python. É uma referência para repetir este teste virtual. A negociação das LANs, o DMA da placa e o rádio continuam sem medição nesta versão.

### Como conferir sem acessar a placa

Para reproduzir os testes de retirada do serviço e dos anéis com uma árvore já compilada, execute `python3 -B openwrt/gpon/test_shared.py` com `UF_QEMU_MIPS` apontando para o emulador estático. Para os testes da bridge e do controlador, consulte o [guia de execução](../README.md).

Na raiz do repositório, com os dois arquivos ZIP presentes, execute os seguintes comandos.

```sh
python3 -B openwrt/offline.py --serie-qemu openwrt/history/artifacts/QEMU-a45748e5.zip --json
python3 -B openwrt/offline.py --trafego openwrt/gpon/exemplo-trafego.json --serie-qemu openwrt/history/artifacts/QEMU-a45748e5.zip --json
python3 -B openwrt/offline.py --olt openwrt/gpon/exemplo-olt.json --onu openwrt/gpon/exemplo-onu.txt --filas openwrt/gpon/exemplo-filas.json --wan openwrt/gpon/exemplo-wan.txt --descritores-omci openwrt/gpon/exemplo-descritores.json --json
python3 -B openwrt/offline.py --protecao openwrt/gpon/exemplo-protecao.json --json
python3 -B openwrt/offline.py --matriz-lan openwrt/gpon/exemplo-lan.json --json
python3 -B openwrt/gpon/test_replay.py
python3 -B scripts/test_backlog.py
python3 -B scripts/check_backlog.py --tentativas openwrt/history/TENTATIVAS-a45748e5.csv
python3 -B scripts/check_backlog.py --artefatos
```

## Artefatos

| Arquivo | Bytes | SHA-256 |
| --- | ---: | --- |
| `openwrt/UF-WIFI-RAM.uImage` no kit desta versão | 4138519 | `806ed2155db9fd9156624b19c7bee875813dacfa68a41d955f0c4bcc07e80c50` |
| `openwrt/UF-WIFI.dtb` no kit desta versão | 9511 | `165a7f1f481afd0eafda51b4c2d3cef7c5157bd3b8fd56f674b59fbac6335b9c` |
| `artifacts/UF-WIFI-RAM-a45748e5.zip` | 4290376 | `12eeb4e992caa531463a5ff50f25aa385bdbad8c57cfb7f1a0be233ab2241b4d` |
| `artifacts/QEMU-a45748e5.zip` | 10966 | `b0dbfcf3445a43306d0eb6536f37ad31604b9a1dbd3bcb95bab9bce0fb24daf7` |
| [gpon/exemplo-trafego.json](../gpon/exemplo-trafego.json) | 19600 | `577529b770e703c5aa9df76a74e624859122f7975d2908da9c13fc3593b865f1` |
| [gpon/exemplo-protecao.json](../gpon/exemplo-protecao.json) | 8649 | `f7e24c97ec14292a21c892475605fd5193db7874ee2a442069df2bc554386ec4` |
| [gpon/exemplo-filas.json](../gpon/exemplo-filas.json) | 3944 | `b50340c2f818b2ff378ac3d3e37f9689127755f73c86fb54ad903d009cbd27be` |
| [gpon/exemplo-descritores.json](../gpon/exemplo-descritores.json) | 2144 | `72201683dc8ba698af6ad8b73511a805918f3ba601c8ba1280d55c5dbee02178` |

As notas do kernel têm SHA-256 `f725d43e3ef458c9b049216098d84be1fb9d2319eedd0079fe01846cc7d3c2fc`. O kit inclui os registros de tráfego e de filas e os exemplos sintéticos de proteção e descritores OMCI. O ZIP das recuperações é separado.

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
| [GPON-09](../../BACKLOG.md#gpon-09) | PC e MIPS emulado · 28 cenários de estabilização e 28 de desligamento em cada arquitetura. PC · 73 eventos fictícios em sete ensaios com duas confirmações do corte. QEMU · Corte antes da remoção do NAPI nas quatro perdas de serviço. |
| [GPON-10](../../BACKLOG.md#gpon-10) | PC e MIPS emulado · 30 combinações inválidas de dispositivos e propriedades recusadas. QEMU · Quatro vínculos I²C inválidos, sete disputas pelo segmento e 24 conclusões SMBus inválidas recusadas. |
| [GPON-11](../../BACKLOG.md#gpon-11) | PC e MIPS emulado · 644 contagens de aplicação inválidas recusadas por arquitetura. QEMU · Três configurações de tempo inválidas e quatro falhas antes da calibração recusadas. Quatro aplicações parciais interrompidas antes da releitura. Nova partida bloqueada após corte incerto. |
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
| [GPON-27](../../BACKLOG.md#gpon-27) | QEMU · Quatro retiradas e retomadas cronometradas. Cada retomada confirmou dois pedidos e duas respostas OMCI. Os vínculos, a WAN e os contadores coincidiram com as rodadas de tráfego. O teste de isolamento exercitou o adiamento por contenção de RTNL e exigiu a retirada na primeira auditoria efetiva. |
| [GPON-28](../../BACKLOG.md#gpon-28) | Bridge isolada · Por ensaio, o par do AP participou de 192 quadros em sequência, 768 por par e 1.920 com emissores concorrentes. Recuperou DHCP e tráfego. Rádio sem ensaio físico. |
| [GPON-29](../../BACKLOG.md#gpon-29) | PC · Kit de 66 arquivos reproduzido e conferido. O verificador cruzou oito artefatos e seis tabelas, gerou o modelo dos 29 critérios e separou tentativas por ambiente e resultado. Os 29 critérios físicos continuam abertos. |
