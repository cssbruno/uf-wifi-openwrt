# UF-WIFI rev. A · Confirmação do estado da fila de gerenciamento

**RAM 6a1be235 · 22 de dezembro de 2026** · [Backlog](../../BACKLOG.md) · [Roteiro](../../ROADMAP.md) · [Matrizes de preparação](../../PREPARO.md)

O driver passou a exigir uma leitura independente da abertura da recepção, da máscara da interrupção e da atividade do DMA. Uma confirmação de parada sem essa leitura mantém os descritores e os buffers reservados. A mudança se aplica ao canal de gerenciamento da ONU.

**A conexão GPON física continua indisponível.** O responsável pelo GMAC ainda precisa implementar a leitura dos indicadores físicos e o controle das filas na placa. A imagem mantém o rádio e os dois mestres I²C desativados. Mantenha a fibra desconectada. Esta rodada usou o PC, MIPS emulado e uma máquina virtual sem rede externa. Não houve acesso à serial física, à flash, à placa ou a uma OLT. A última versão instalada conhecida é `9c457380`.

## Alterações nas etapas 17, 21 e 27

A [interface do controlador](../gpon/rtl9607c_controller.h) exige `rx_state` ao associar a fila de gerenciamento. O [código de recepção](../gpon/rtl9607c_controller.c) inicializa os três campos com valores inválidos. A operação precisa preencher todos com 0 ou 1 sem limpar eventos, sem esperar e sem depender da cópia do último comando. A leitura ocorre sob o mesmo bloqueio que protege a interrupção da fila.

| Momento | O que o controlador exige | Resultado se houver divergência |
| --- | --- | --- |
| Antes de armar o anel | Parada confirmada pelo proprietário, NAPI sem vínculo, admissão fechada, interrupção mascarada e motor ocioso | Interrompe antes de escrever descritores |
| Antes e depois de enfileirar a confirmação de Configure_Port-ID | Configuração inalterada, fila fechada, anel intacto, DMA ocioso e interrupção mascarada sem evento pendente | Impede a primeira confirmação ou encerra a sessão sem repetir a já enfileirada |
| Abertura | Configuração do anel preservada, admissão aberta e interrupção ainda mascarada | Interrompe antes de aceitar pedidos |
| Interrupção e processamento | Lê a máscara antes de reconhecer o evento e depois de rearmar. O estado deve acompanhar o NAPI | Registra falha na fila e solicita o encerramento |
| Serviço ativo | Fila aberta, máscara coerente com o estado do NAPI, leitura completa do motor | Interrompe a sessão se o estado divergir |
| Retirada | NAPI desvinculado, confirmação de parada e nova leitura de fila fechada, interrupção mascarada e motor ocioso | Preserva os buffers e impede nova associação enquanto a condição for incerta |

### Falhas exercitadas no convidado

O [teste de ativação](../gpon/vm/guest_activation.h) usou 60 sessões com falhas no canal de gerenciamento. Elas integram as 66 entradas automáticas em O5 observadas no teste completo.

| Grupo | Casos | Condição conferida |
| --- | ---: | --- |
| Antes de enfileirar a confirmação | 25 | Nenhuma confirmação enfileirada e fila fechada |
| Depois de enfileirar a confirmação | 25 | Exatamente uma confirmação e fila fechada |
| Terceira palavra da resposta | 1 | Prazo de supervisão vencido antes do envio |
| Depois do comando de abertura | 4 | Fila que permaneceu fechada, máscara divergente, mudança de configuração ou erro de leitura |
| Canal já ativo | 5 | Mudança do vínculo TX, falha da recepção compartilhada, alteração da admissão, máscara divergente ou erro de leitura |

O [dispositivo virtual](../gpon/vm/fixture.c) também recusou uma associação sem leitor, dois comandos de máscara que retornaram sucesso sem efeito e seis leituras inconclusivas após uma confirmação positiva de parada. Esses testes ocorrem em outros momentos do ensaio. A observação final foi `guard=blocked last=shutdown phase=0 trips=209` após uma falha simulada de desligamento do transceptor.

### Retenção da memória

O [teste do anel](../gpon/test_omcc_ring.c) exercitou no PC e no MIPS as mesmas rotinas de publicação, releitura e retirada do driver. Os números abaixo se aplicam a cada arquitetura.

- 384 combinações de fase, máscara esperada e três campos observados, incluindo campos omitidos e valores inválidos.
- 33 tentativas de retirada sem liberação prematura, distribuídas por falha de publicação, falha de releitura e publicação concluída.
- 128 alterações individuais dos bits de configuração e quatro omissões, inclusive quando o valor esperado era zero.
- 4.088 conclusões tardias detectadas entre duas leituras de posse nos nove tamanhos de anel de 8 a 2.048 posições.

Os testes usaram memória local. A ordem real dos acessos, os prazos e a coerência da memória na placa ainda precisam de medição.


## Validação local

| Ambiente | Resultado |
| --- | --- |
| Imagem de RAM | Recompilação idêntica com `bash openwrt/build.sh --recheck`. Kernel MIPS de 9.265.664 bytes, 459 entradas no initramfs e DTB de 9.511 bytes. O compilador da árvore ainda emite o aviso herdado `unit_address_vs_reg` em `/soc`. |
| PC | 246 testes na suíte completa e 224 na rápida, com casos em comum. Os testes adicionais incluem a saturação dos contadores de proteção, gerenciamento e GTC. |
| Backlog | Seis testes do verificador passaram. A conferência incluiu as 20 colunas do CSV, a vinculação das 29 fichas às sete etapas, as dependências e os links locais do backlog. |
| Memória | Seis testes em C passaram com AddressSanitizer, UndefinedBehaviorSanitizer e LeakSanitizer no PC, com fontes somente para leitura e rede isolada. |
| PC e MIPS emulado | O [teste compartilhado](../gpon/test_shared.py) conferiu as filas e os anéis, 30 falhas de rota I²C, 644 contagens inválidas de aplicação do perfil e as sequências OMCI de 13 e 42 solicitações. Cada arquitetura testou 12 ordens de criação e remoção e 20 recusas previstas. |
| MIPS em rede isolada | 38 testes de Wi-Fi, GPON, VLAN e LuCI. A bridge virtual entregou 480 quadros sequenciais e 1.920 nos testes por par e 4.800 com todos os emissores ativos em concorrência por execução, sem cópias para a PON. O par Ethernet do AP representa a bridge. Não houve medição do rádio. |
| QEMU | O [ensaio](../gpon/test_vm.py) terminou com `UF_ONU_VM_OK`. O reprocessamento do registro com o comparador atualizado reproduziu exatamente o JSON de tráfego e o ZIP de recuperação. |
| Kit | Duas gerações idênticas. Depois da extração foram conferidos os 63 arquivos, o manifesto, as comparações individuais, a série completa e os exemplos do kit. A comparação com a série anterior recusou a troca de ZIP. |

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
| Sinal | 6 → 7 | 125 → 126 | 11 → 12 | 3,564 | 14,553 |
| Alimentação | 8 → 9 | 126 → 127 | 151 → 152 | 5,655 | 19,776 |
| Isolamento | 9 → 10 | 127 → 128 | 152 → 153 | 3,627 | 18,853 |
| Prazo de supervisão | 10 → 11 | 128 → 129 | 153 → 154 | 2,848 | 16,386 |

Os intervalos começam no pedido de falha. O fechamento termina quando a interface fica inativa e a retomada termina após a troca UDP de 1.472 bytes. Em cada falha havia um descritor de dados TX pendente, um quadro descartado sem serviço e um endereço IPv4 residual. A nova geração aguardou a retirada do endereço.

### Tráfego no convidado

As 11 rodadas entregaram 352 de 352 ecos UDP de 1.024 bytes. O teste confirmou oito concessões DHCP na VLAN 600, 14 consultas DNS e MTU IPv4 de 1.500 bytes. Em cada sentido, o convidado transferiu 32.768 bytes no teste TCP sequencial e 26.624 bytes UDP e 131.072 bytes TCP nos testes simultâneos.

| Rodada | Interface | Sessão / geração | DNS | Eco p50 em ms | Eco p95 em ms | UDP simultâneo por sentido em Mbit/s | TCP simultâneo por sentido em Mbit/s |
| ---: | --- | ---: | ---: | ---: | ---: | ---: | ---: |
| 1 | `pon0` | 2 / 9 | 1 | 0,060 | 0,181 | 55,525 | 72,255 |
| 2 | `pon0.600` | 2 / 9 | 4 | 0,057 | 0,185 | 13,570 | 84,634 |
| 3 | `pon0.303` | 2 / 9 | 1 | 0,055 | 0,157 | 85,070 | 115,958 |
| 4 | `pon0.600` | 2 / 10 | 1 | 0,052 | 0,145 | 66,354 | 97,148 |
| 5 | `pon0` | 2 / 10 | 1 | 0,053 | 0,169 | 78,661 | 116,269 |
| 6 | `pon0.600` | 125 / 11 | 1 | 0,049 | 0,098 | 15,384 | 85,597 |
| 7 | `pon0.600` | 126 / 12 | 1 | 0,067 | 0,210 | 12,247 | 60,637 |
| 8 | `pon0.600` | 126 / 151 | 1 | 0,148 | 0,287 | 30,555 | 29,359 |
| 9 | `pon0.600` | 127 / 152 | 1 | 0,121 | 0,336 | 10,244 | 54,770 |
| 10 | `pon0.600` | 128 / 153 | 1 | 0,111 | 0,373 | 19,048 | 44,776 |
| 11 | `pon0.600` | 129 / 154 | 1 | 0,126 | 0,382 | 6,785 | 67,102 |

Os tempos incluem o escalonamento da máquina virtual e a resposta do par. Eles não estimam a latência ou a capacidade da fibra.

### Retomada da bridge virtual

O [teste isolado](../test_bridge.py) passou três vezes com a mesma imagem. A tabela apresenta a mediana de cada tempo a partir do comando para reativar a interface. A troca simultânea termina quando o teste recebe um quadro de 1.514 bytes em cada sentido.

| Interface | Encaminhamento em ms | DHCP em ms | Troca simultânea em ms |
| --- | ---: | ---: | ---: |
| lan1 | 2,319 | 17,353 | 17,471 |
| lan2 | 4,220 | 25,534 | 25,599 |
| lan3 | 2,347 | 20,113 | 20,170 |
| lan4 | 4,509 | 22,323 | 22,378 |
| ap0 | 2,440 | 23,342 | 23,371 |

### Tráfego concorrente durante as quedas

Cada interface ativa enviou 48 quadros para **cada uma** das demais. Uma barreira sincronizou os emissores em quatro rajadas. O teste verificou os bytes e a ordem por caminho, rejeitou cópias extras e manteve a escuta em `pon0` e na interface desativada. Conferiu também os contadores de pacotes, bytes, erros e descartes nas duas pontas de cada par virtual ativo. Os contadores incluem outros protocolos, por isso servem como piso para pacotes e bytes. A contagem exata usa os quadros de teste.

| Estado | Caminhos | Quadros | Bytes por porta e sentido | 1º ensaio em ms | 2º em ms | 3º em ms | Mediana em Mbit/s por porta e sentido |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| Antes das quedas | 20 | 960 | 131.072 | 5,304 | 7,424 | 4,685 | 197,7 |
| lan1 desligada | 12 | 576 | 98.304 | 3,740 | 3,528 | 3,533 | 222,6 |
| lan2 desligada | 12 | 576 | 98.304 | 4,039 | 3,542 | 3,698 | 212,7 |
| lan3 desligada | 12 | 576 | 98.304 | 3,603 | 3,911 | 3,379 | 218,2 |
| lan4 desligada | 12 | 576 | 98.304 | 3,849 | 3,508 | 3,528 | 222,9 |
| ap0 desligada | 12 | 576 | 98.304 | 3,236 | 3,356 | 3,343 | 235,2 |
| Após as retomadas | 20 | 960 | 131.072 | 6,155 | 5,444 | 4,889 | 192,6 |

Cada execução entregou 4.800 de 4.800 quadros em sete janelas de tráfego concorrente, com 2.880 durante as cinco quedas. Nenhum quadro de teste apareceu na interface errada. Os contadores das pontas ativas não indicaram novos erros ou descartes. O par Ethernet do AP participou de 1.920 desses quadros. Os testes anteriores por par e em sequência continuam separados desta contagem.

A taxa usa os bytes após o cabeçalho Ethernet de 14 bytes e o intervalo comum até a última recepção. Inclui o escalonamento do PC, a sincronização e o processamento em Python. É uma referência para repetir este teste virtual. A negociação das LANs, o DMA da placa e o rádio continuam sem medição nesta versão.

### Como conferir sem acessar a placa

Para repetir o ensaio de rede virtual, use o [procedimento da bridge](../README.md) com o Bubblewrap e o executável MIPS local.

Na raiz do repositório, com os dois arquivos ZIP presentes, execute os seguintes comandos.

```sh
python3 -B openwrt/offline.py --serie-qemu openwrt/history/artifacts/QEMU-6a1be235.zip --json
python3 -B openwrt/offline.py --trafego openwrt/gpon/exemplo-trafego.json --serie-qemu openwrt/history/artifacts/QEMU-6a1be235.zip --json
python3 -B scripts/test_backlog.py
python3 -B scripts/check_backlog.py --artefatos
```

## Artefatos

| Arquivo | Bytes | SHA-256 |
| --- | ---: | --- |
| `openwrt/UF-WIFI-RAM.uImage` no kit desta versão | 4134615 | `f6e136d2641e28eb201beeb6582e344bcdba5c0bd6222053a54dcb9e560da634` |
| `openwrt/UF-WIFI.dtb` no kit desta versão | 9511 | `165a7f1f481afd0eafda51b4c2d3cef7c5157bd3b8fd56f674b59fbac6335b9c` |
| `artifacts/UF-WIFI-RAM-6a1be235.zip` | 4272407 | `72c8f0adc1d4da5f5282bee7d808be172b547b3c4b49f0780f7b0018b768dab6` |
| `artifacts/QEMU-6a1be235.zip` | 10966 | `5ef8d9bd88341d04cf1603f555a45d97ad923e0695ed718f9578899617e6a00e` |
| [gpon/exemplo-trafego.json](../gpon/exemplo-trafego.json) | 19619 | `b2b9c3f420dbcac2a21404df7f98e325403b8ce6c2aea69d4e5cab0e541ad84b` |
| [gpon/exemplo-protecao.json](../gpon/exemplo-protecao.json) | 3931 | `8393aa042d58bcd7a846b9ab4aa27c21cb13cdd6a57405c29fd620cef2b16c7c` |

As notas do kernel têm SHA-256 `05197969dfae5c1045fa4196b00d0a5c6b879300a126a1ab87cbc61f4cf5ae29`. O kit inclui os registros de tráfego e o exemplo fictício de proteção. O ZIP das recuperações é separado.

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
| [GPON-09](../../BACKLOG.md#gpon-09) | PC e QEMU · O comparador verificou 30 eventos fictícios de proteção. O controlador virtual bloqueou nova partida após desligamento incerto. |
| [GPON-10](../../BACKLOG.md#gpon-10) | PC e MIPS emulado · 30 combinações inválidas de dispositivos e propriedades recusadas. QEMU · Quatro vínculos I²C inválidos, sete disputas pelo segmento e 24 conclusões SMBus inválidas recusadas. |
| [GPON-11](../../BACKLOG.md#gpon-11) | PC e MIPS emulado · 644 contagens de aplicação inválidas recusadas em cada arquitetura. QEMU · Quatro aplicações parciais interrompidas antes da releitura. |
| [GPON-12](../../BACKLOG.md#gpon-12) | PC · Potências fictícias com erro máximo de 0,3 dB em RX e 0,2 dB em TX. Limites e LOS conferidos. |
| [GPON-13](../../BACKLOG.md#gpon-13) | QEMU · 24 falhas após reset recusadas antes de O2. Referência física pendente. |
| [GPON-14](../../BACKLOG.md#gpon-14) | Simulação em CPU · Sequência de clock e reset com controles artificiais conferida. |
| [GPON-15](../../BACKLOG.md#gpon-15) | QEMU · Alarmes LOS, LOF e LOM e cinco falhas de rota de interrupção exercitados. |
| [GPON-16](../../BACKLOG.md#gpon-16) | PC e MIPS emulado · As 97 alterações de bits cobertas pelas máscaras foram detectadas. QEMU exercitou tráfego misto, metadados OMCI e RX de 1.980 bytes. |
| [GPON-17](../../BACKLOG.md#gpon-17) | PC e MIPS emulado · 384 combinações de leitura de estado, 33 retenções de memória, 128 alterações de configuração e 4.088 conclusões tardias em cada arquitetura. QEMU · NAPI, IRQ e parada simulados. |
| [GPON-18](../../BACKLOG.md#gpon-18) | QEMU · Quatro ofertas fora do perfil, 76 falhas de leitura das filas e três reservas incorretas recusadas. PC e MIPS emulado · 19 casos de retirada por arquitetura. |
| [GPON-19](../../BACKLOG.md#gpon-19) | PC · As três rotas fictícias do arquivo de filas coincidiram com a tabela em C do convidado. Perfil real da OLT pendente. |
| [GPON-20](../../BACKLOG.md#gpon-20) | PC · Formato de registro testado com atenuação e capacidade de medir rajadas declaradas em dados fictícios. |
| [GPON-21](../../BACKLOG.md#gpon-21) | QEMU · 66 entradas automáticas em O5, incluindo 60 ensaios de falha do canal de gerenciamento. |
| [GPON-22](../../BACKLOG.md#gpon-22) | PC · Solicitação simulada em O5, falha do provedor e tratamento sem repetição testados. Método real indefinido. |
| [GPON-23](../../BACKLOG.md#gpon-23) | PC e MIPS emulado · Os 13 e os 42 pedidos OMCI coincidiram com o código C. As 12 ordens de criação e retirada e as 20 recusas previstas foram conferidas por arquitetura. |
| [GPON-24](../../BACKLOG.md#gpon-24) | PC e QEMU · Correspondência de filas por geração, 45 falhas de leitura do GEM recusadas e oito observações virtuais em modo claro conferidas. |
| [GPON-25](../../BACKLOG.md#gpon-25) | QEMU · 352 de 352 ecos UDP e MTU IPv4 de 1.500 bytes. Nas 11 rodadas, cada sentido transferiu 32.768 bytes TCP em sequência e 131.072 no teste simultâneo. |
| [GPON-26](../../BACKLOG.md#gpon-26) | QEMU e MIPS emulado · Oito concessões na VLAN 600 e 14 consultas DNS com origem e interface de retorno confirmadas. IPv4 antigo bloqueado em pon0 e cinco VLANs. |
| [GPON-27](../../BACKLOG.md#gpon-27) | QEMU · Quatro retiradas e retomadas cronometradas. Cada retomada confirmou dois pedidos e duas respostas OMCI. Os vínculos, a WAN e os contadores coincidiram com as rodadas de tráfego. |
| [GPON-28](../../BACKLOG.md#gpon-28) | Bridge isolada · Por ensaio, o par do AP participou de 192 quadros em sequência, 768 por par e 1.920 com emissores concorrentes. Recuperou DHCP e tráfego. Rádio sem ensaio físico. |
| [GPON-29](../../BACKLOG.md#gpon-29) | PC · Kit de 63 arquivos reproduzido e conferido. A conferência local cruzou seis artefatos. Os 29 critérios físicos continuam abertos. |
