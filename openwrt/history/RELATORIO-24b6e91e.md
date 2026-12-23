# UF-WIFI rev. A · Devolução de descritores TX e respostas OMCI

**RAM 24b6e91e · 22 de dezembro de 2026** · [Backlog](../../BACKLOG.md) · [Roteiro](../../ROADMAP.md) · [Matrizes de preparação](../../PREPARO.md)

A nova imagem confere os descritores que o GMAC devolve para dados PON e gerenciamento. Também cruza as respostas OMCI pendentes com a fila compartilhada de transmissão. São avanços nos itens [16](../../BACKLOG.md#gpon-16), [17](../../BACKLOG.md#gpon-17) e [21](../../BACKLOG.md#gpon-21).

**A conexão GPON física continua indisponível.** Mantenha a fibra desconectada. A placa ainda precisa de controle elétrico do transceptor, mapeamento das filas e interrupções, agendador e validação com a OLT de teste. Esta rodada usou o PC, o MIPS emulado e uma máquina virtual sem interface de rede externa. Não houve acesso à placa, à UART física ou à flash. A versão instalada mais recente com evidência continua sendo `9c457380`.

## Validação da transmissão

### Quando o GMAC devolve a posse

O [driver DMA](../gpon/rtl9607c_dma.h) espera a devolução de OWN. Após a barreira de leitura, confere o endereço com o mapeamento original e os demais campos com a configuração de envio. A [função que monta o comando](../gpon/rtl9607c_data.h) usa o comprimento salvo na CPU, o tipo de tráfego e a posição no anel. A liberação sempre usa o endereço e o comprimento guardados pelo driver.

| Campo | Dados PON | Resposta OMCI |
| --- | --- | --- |
| Controle sem OWN | Base `0x30800000`, tamanho e indicador de fim do anel | Base `0x38800000`, tamanho e indicador de fim do anel |
| Destino no descritor | Zero, com etiqueta dentro do quadro | Porta 5 em `0x80200000` |
| Rota no descritor | Zero | `0x00b00000` combinado com o SID de sete bits |
| Palavra reservada | Zero | Zero |
| Devolução alterada durante o serviço | Registra falha e descarte, bloqueia novos envios dessa associação | A conclusão comunica falha ao controlador. A resposta não avança o contador de sucesso |

**Hipótese física pendente** — o modo de transmissão precisa preservar esses campos ao devolver a posse. Antes de ativar a PON, a bancada deve identificar quais bits o GMAC modifica na revisão da placa e confirmar o tratamento de CRC, FCS e bit 27. Uma devolução íntegra indica que o driver recuperou o buffer. A recepção na OLT exige evidência própria. Os descritores de cobre mantêm a verificação anterior.

### Antes de processar um pedido ou enviar uma resposta

O [controlador](../gpon/rtl9607c_controller.c) cruza os registros da CPU antes de alterar a MIB, ao preparar a resposta e nas verificações de supervisão. Ele toma primeiro o bloqueio do GMAC e depois o da fila de gerenciamento, na mesma ordem da conclusão. Um índice por identificador de resposta limita o trabalho a oito posições, mesmo quando o anel tem 2.048 entradas. A verificação não acessa a carga útil em trânsito.

- O total pendente precisa coincidir com o da fila OMCI e caber no espaço ocupado junto com os quadros de dados.
- Cada posição precisa estar no trecho ocupado e respeitar a ordem de transmissão, inclusive na passagem pelo fim do anel. Quadros de outras filas podem aparecer entre duas respostas.
- O identificador, a sessão, o fluxo, o GEM e o comprimento devem coincidir. Uma posição de dados não pode confirmar uma resposta OMCI.
- Uma divergência de fila encerra a sessão pelo mecanismo de proteção do DMA. A retirada conserva as regras de retenção de RX da [versão anterior](RELATORIO-6a1be235.md).

### Ensaios específicos

| Ambiente | Exercício | Resultado |
| --- | --- | --- |
| PC e MIPS emulado | [Ordenação das respostas](../gpon/test_omcc_tx.c) em oito tamanhos de anel de 16 a 2.048 posições | Por arquitetura, 36.720 configurações aceitas e 1.893.120 alterações recusadas. O ensaio percorreu cada início de fila, de zero a oito respostas, inclusive o último identificador de 64 bits. |
| PC e MIPS emulado | Devolução com 128 SIDs, quatro comprimentos OMCI, dados PON e posições finais ou intermediárias | 1.026 combinações válidas por arquitetura. Cada uma recusou as 128 inversões individuais nos quatro campos de controle e rota. |
| QEMU | [Anel privado de teste](../gpon/vm/guest_dma.h) usando a API DMA do kernel | 159 alterações individuais em dados e 159 em gerenciamento, incluindo os 32 bits do endereço. Dois controles íntegros passaram. A devolução antes da liberação de OWN foi recusada em todos os 320 casos. |
| QEMU | [Canal ativo](../gpon/vm/guest_activation.h) com uma resposta na fila do controlador e nenhuma no anel | Sessão interrompida pela proteção do DMA com o prazo da resposta ainda válido. |

O [teste de ativação](../gpon/vm/fixture.c) registrou 67 entradas automáticas em O5. Entre elas, 61 cenários de falha do gerenciamento cobriram 25 falhas em dois momentos da confirmação de `Configure_Port-ID`, um prazo vencido na terceira palavra, quatro falhas na abertura e seis no canal ativo. O histórico registrou nove vencimentos de TO1 e seis falhas de interrupção. Ao final, o bloqueio de nova partida após desligamento incerto permaneceu em `guard=blocked last=shutdown phase=0 trips=210`.

## Validação local

| Ambiente | Resultado |
| --- | --- |
| Imagem de RAM | Recompilação idêntica com `bash openwrt/build.sh --recheck`. Kernel MIPS de 9.265.664 bytes, 459 entradas no initramfs e DTB de 9.511 bytes. O compilador da árvore ainda emite o aviso herdado `unit_address_vs_reg` em `/soc`. |
| PC | 247 testes na suíte completa e 225 na rápida, com casos em comum. Ambas conferem o histórico do DMA de gerenciamento, inclusive contagens de respostas ausentes ou indevidas após a retirada. |
| Backlog | Sete testes do verificador passaram. A conferência incluiu as 20 colunas do CSV, a vinculação das 29 fichas às sete etapas, as dependências e os links locais do backlog. A identificação do kernel também foi comparada ao relatório e às três leituras simuladas. |
| Memória | Sete testes em C passaram com AddressSanitizer, UndefinedBehaviorSanitizer e LeakSanitizer no PC, com fontes somente para leitura e rede isolada. |
| PC e MIPS emulado | O [teste compartilhado](../gpon/test_shared.py) conferiu as filas e os anéis, 30 falhas de rota I²C, 644 contagens inválidas de aplicação do perfil e as sequências OMCI de 13 e 42 solicitações. Cada arquitetura testou 12 ordens de criação e remoção e 20 recusas previstas. |
| MIPS em rede isolada | 38 testes de Wi-Fi, GPON, VLAN e LuCI. A bridge virtual entregou por execução 480 quadros sequenciais, 1.920 no conjunto dos testes por par e 4.800 com os emissores concorrentes, sem cópias para a PON. O par Ethernet do AP representa a bridge. Não houve medição do rádio. |
| QEMU | O [ensaio](../gpon/test_vm.py) terminou com `UF_ONU_VM_OK`. O reprocessamento do registro reproduziu exatamente o JSON de tráfego e o ZIP de recuperação. |
| Kit | A primeira montagem recusou o exemplo de três amostras com identificador do kernel anterior. Após atualizar os dois identificadores desse registro simulado, duas gerações produziram arquivos idênticos. Depois da extração foram conferidos os 63 arquivos, o manifesto, as comparações individuais, a série completa e os exemplos do kit. A comparação com a série anterior recusou a troca de ZIP. |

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
| Sinal | 6 → 7 | 126 → 127 | 11 → 12 | 4,011 | 14,169 |
| Alimentação | 8 → 9 | 127 → 128 | 151 → 152 | 16,298 | 61,719 |
| Isolamento | 9 → 10 | 128 → 129 | 152 → 153 | 88,330 | 38,649 |
| Prazo de supervisão | 10 → 11 | 129 → 130 | 153 → 154 | 4,314 | 23,976 |

Os intervalos começam no pedido de falha. O fechamento termina quando a interface fica inativa e a retomada termina após a troca UDP de 1.472 bytes. Em cada falha havia um descritor de dados TX pendente, um quadro descartado sem serviço e um endereço IPv4 residual. A nova geração aguardou a retirada do endereço.

### Tráfego no convidado

As 11 rodadas entregaram 352 de 352 ecos UDP de 1.024 bytes. O teste confirmou oito concessões DHCP na VLAN 600, 14 consultas DNS e MTU IPv4 de 1.500 bytes. Em cada sentido, o convidado transferiu 32.768 bytes no teste TCP sequencial e 26.624 bytes UDP e 131.072 bytes TCP nos testes simultâneos.

| Rodada | Interface | Sessão / geração | DNS | Eco p50 em ms | Eco p95 em ms | UDP simultâneo por sentido em Mbit/s | TCP simultâneo por sentido em Mbit/s |
| ---: | --- | ---: | ---: | ---: | ---: | ---: | ---: |
| 1 | `pon0` | 2 / 9 | 1 | 0,042 | 0,144 | 25,734 | 129,050 |
| 2 | `pon0.600` | 2 / 9 | 4 | 0,047 | 0,107 | 16,699 | 99,912 |
| 3 | `pon0.303` | 2 / 9 | 1 | 0,053 | 0,224 | 82,677 | 108,276 |
| 4 | `pon0.600` | 2 / 10 | 1 | 0,063 | 0,205 | 62,527 | 107,047 |
| 5 | `pon0` | 2 / 10 | 1 | 0,059 | 0,203 | 46,954 | 58,770 |
| 6 | `pon0.600` | 126 / 11 | 1 | 0,053 | 0,161 | 7,279 | 111,270 |
| 7 | `pon0.600` | 127 / 12 | 1 | 0,060 | 0,181 | 9,045 | 89,723 |
| 8 | `pon0.600` | 127 / 151 | 1 | 0,294 | 0,785 | 13,814 | 13,413 |
| 9 | `pon0.600` | 128 / 152 | 1 | 3,219 | 16,873 | 0,730 | 3,254 |
| 10 | `pon0.600` | 129 / 153 | 1 | 0,082 | 0,219 | 9,592 | 62,068 |
| 11 | `pon0.600` | 130 / 154 | 1 | 0,064 | 0,178 | 11,198 | 62,924 |

Os tempos incluem o escalonamento da máquina virtual e a resposta do par. Eles não estimam a latência ou a capacidade da fibra.

### Retomada da bridge virtual

O [teste isolado](../test_bridge.py) passou três vezes com a mesma imagem. A tabela apresenta a mediana de cada tempo a partir do comando para reativar a interface. A troca simultânea termina quando o teste recebe um quadro de 1.514 bytes em cada sentido.

| Interface | Encaminhamento em ms | DHCP em ms | Troca simultânea em ms |
| --- | ---: | ---: | ---: |
| lan1 | 4,897 | 28,037 | 28,151 |
| lan2 | 3,181 | 25,984 | 26,120 |
| lan3 | 7,870 | 25,813 | 25,950 |
| lan4 | 2,575 | 18,821 | 18,887 |
| ap0 | 5,288 | 24,366 | 24,476 |

### Tráfego concorrente durante as quedas

Cada interface ativa enviou 48 quadros para **cada uma** das demais. Uma barreira sincronizou os emissores em quatro rajadas. O teste verificou os bytes e a ordem por caminho, rejeitou cópias extras e manteve a escuta em `pon0` e na interface desativada. Conferiu também os contadores de pacotes, bytes, erros e descartes nas duas pontas de cada par virtual ativo. Os contadores incluem outros protocolos, por isso servem como piso para pacotes e bytes. A contagem exata usa os quadros de teste.

| Estado | Caminhos | Quadros | Bytes por porta e sentido | 1º ensaio em ms | 2º em ms | 3º em ms | Mediana em Mbit/s por porta e sentido |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| Antes das quedas | 20 | 960 | 131.072 | 4,851 | 9,467 | 29,009 | 110,8 |
| lan1 desligada | 12 | 576 | 98.304 | 2,543 | 9,374 | 5,437 | 144,6 |
| lan2 desligada | 12 | 576 | 98.304 | 4,784 | 3,416 | 7,080 | 164,4 |
| lan3 desligada | 12 | 576 | 98.304 | 2,646 | 5,162 | 8,456 | 152,3 |
| lan4 desligada | 12 | 576 | 98.304 | 4,819 | 4,927 | 4,874 | 161,3 |
| ap0 desligada | 12 | 576 | 98.304 | 10,963 | 3,706 | 4,075 | 193,0 |
| Após as retomadas | 20 | 960 | 131.072 | 24,399 | 18,484 | 4,851 | 56,7 |

Cada execução entregou 4.800 de 4.800 quadros em sete janelas de tráfego concorrente, com 2.880 durante as cinco quedas. Nenhum quadro de teste apareceu na interface errada. Os contadores das pontas ativas não indicaram novos erros ou descartes. O par Ethernet do AP participou de 1.920 desses quadros. Os testes anteriores por par e em sequência continuam separados desta contagem.

A taxa usa os bytes após o cabeçalho Ethernet de 14 bytes e o intervalo comum até a última recepção. Inclui o escalonamento do PC, a sincronização e o processamento em Python. É uma referência para repetir este teste virtual. A negociação das LANs, o DMA da placa e o rádio continuam sem medição nesta versão.

### Como conferir sem acessar a placa

Para reproduzir as verificações de transmissão com uma árvore já compilada, execute `python3 -B openwrt/gpon/test_shared.py` com `UF_QEMU_MIPS` apontando para o emulador estático. Para os testes da bridge e do controlador, consulte o [guia de execução](../README.md).

Na raiz do repositório, com os dois arquivos ZIP presentes, execute os seguintes comandos.

```sh
python3 -B openwrt/offline.py --serie-qemu openwrt/history/artifacts/QEMU-24b6e91e.zip --json
python3 -B openwrt/offline.py --trafego openwrt/gpon/exemplo-trafego.json --serie-qemu openwrt/history/artifacts/QEMU-24b6e91e.zip --json
python3 -B scripts/test_backlog.py
python3 -B scripts/check_backlog.py --artefatos
```

## Artefatos

| Arquivo | Bytes | SHA-256 |
| --- | ---: | --- |
| `openwrt/UF-WIFI-RAM.uImage` no kit desta versão | 4135047 | `a97ab2fb4acf16ea4730320a76bf7fb11f16faab6d23db2c313cde2662d9538a` |
| `openwrt/UF-WIFI.dtb` no kit desta versão | 9511 | `165a7f1f481afd0eafda51b4c2d3cef7c5157bd3b8fd56f674b59fbac6335b9c` |
| `artifacts/UF-WIFI-RAM-24b6e91e.zip` | 4273227 | `f1b55c3ace82403b4fe8ad1c7335380298ae7e8f7939f4c77b92f3deef1dff74` |
| `artifacts/QEMU-24b6e91e.zip` | 10966 | `3e5185831be83be53454b71398cfb392fb947cec6059907cd15365e84f8d47ac` |
| [gpon/exemplo-trafego.json](../gpon/exemplo-trafego.json) | 19616 | `b5d763df338ba3560672e24c75bb52794b48a166cba5d0f5d05cb115ad2b2623` |
| [gpon/exemplo-protecao.json](../gpon/exemplo-protecao.json) | 3931 | `bf068462a7224974bf9d1d358893ef0b3250ce0618337ce2b20038a34c50859f` |

As notas do kernel têm SHA-256 `03081e597f9996272c1ce02aa823ee2cf14e28751c34b63aa133b13e3aba6332`. O kit inclui os registros de tráfego e o exemplo fictício de proteção. O ZIP das recuperações é separado.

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
| [GPON-16](../../BACKLOG.md#gpon-16) | PC e MIPS emulado · 1.026 formatos de TX com 128 alterações por formato. QEMU · 159 devoluções alteradas recusadas por tipo de tráfego, duas devoluções íntegras aceitas e RX de 1.980 bytes. |
| [GPON-17](../../BACKLOG.md#gpon-17) | PC e MIPS emulado · 36.720 configurações de fila TX e 1.893.120 divergências detectadas por arquitetura. RX · 384 leituras de estado, 33 retenções e 4.088 conclusões tardias. QEMU · NAPI, IRQ e parada simulados. |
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
