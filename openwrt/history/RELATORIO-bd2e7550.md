# UF-WIFI rev. A · Filas de dados, tráfego e recuperação

**RAM bd2e7550 · 22 de dezembro de 2026** · [Backlog](../../BACKLOG.md) · [Roteiro](../../ROADMAP.md) · [Matrizes de preparação](../../PREPARO.md)

A nova imagem MIPS exige uma correspondência entre o provisionamento OMCI, os fluxos do agendador e a lista de VLANs. Ela confere o estado das filas na abertura, no uso e na retirada de cada geração. **O controlador ainda não tem um agendador físico associado na placa.** As rotas do ensaio são exclusivas da máquina virtual. Mantenha a fibra desconectada.

A rodada usou o PC, emulação MIPS e uma máquina virtual sem conexão externa. Não houve acesso à serial física, à flash ou a uma OLT real. A última imagem instalada conhecida é `9c457380`. A versão anterior testada em RAM na placa foi `fc70664e`, com a via óptica desligada. Não houve ensaio físico desta nova imagem.

## O que mudou

| Etapa | Comportamento do driver | Evidência |
| --- | --- | --- |
| Associação | O [controlador](../gpon/rtl9607c_controller.c) exige rotas do proprietário das filas e uma função de leitura independente. Recusa chaves duplicadas e o uso do SID de gerenciamento para dados. | Testes de tabela sem rotas, leitor ausente, colisões, campos fora da faixa e combinações ambíguas. |
| Seleção | O [seletor](../gpon/rtl9607c_data.h) cruza T-CONT, GEM CTP, filas, descritores de tráfego, SIDs e a concessão completa de VLANs, inclusive a permissão sem etiqueta. A rota determina a posição física e o tipo de tráfego. | Quatro ofertas fora do perfil foram recusadas sem substituir a concessão vigente. |
| Reserva | O [driver da ONU](../gpon/rtl9607c_onu.c) exige o mesmo mapa de registradores do switch, a posição e o tipo de tráfego autorizados. Verifica as filas fechadas antes da primeira operação na CAM e antes de publicar. | Três reservas divergentes não geraram comandos à CAM. As falhas de leitura na primeira verificação também deixaram a tabela intacta. |
| Uso | Depois de publicar e durante a verificação do serviço, ambas as direções precisam estar abertas e vinculadas à mesma sessão, revisão e geração. | O [convidado](../gpon/vm/fixture.c) injetou 19 falhas em cada um de quatro pontos. As 76 tentativas foram recusadas, sem reativar a geração encerrada. |
| Retirada | A reserva permanece válida até a confirmação da parada. Uma leitura inconclusiva ou uma fila ainda aberta após a parada impede remover as entradas de VLAN e CAM. | O [teste de retirada](../gpon/test_release.c) executou 19 casos em cada arquitetura, com falhas de leitura, encerramento e remoção. |
| Conferência no PC | O [comparador de filas](../queue_routes.py) usa `--filas` junto com `--olt` e `--onu`. A comparação adicional de WAN é opcional. | As três rotas do [exemplo](../gpon/exemplo-filas.json) coincidiram com as declarações em C do [dispositivo virtual](../gpon/vm/tables.h). A leitura fictícia selecionou a segunda rota. |

A observação das filas é separada da observação do estado do GEM. A posição do T-CONT é compartilhada com o gerenciamento somente para a alocação implícita no modo automático. O fluxo de dados não pode ocupar o SID de gerenciamento. Uma nova configuração OMCI pode chegar enquanto a rota anterior termina. O modelo mantém a configuração nova separada da reserva anterior até a liberação.

## Validação local

| Ambiente | Resultado |
| --- | --- |
| Imagem MIPS | Recompilação idêntica com `openwrt/build.sh --recheck`. Kernel de 9.265.664 bytes, 459 entradas no initramfs e DTB de 9.511 bytes. Continua o aviso herdado `unit_address_vs_reg` em `/soc`. |
| PC | Suíte completa com 238 testes e rápida com 216. As duas incluem casos em comum. |
| PC e MIPS emulado | Em cada arquitetura, o [teste do seletor](../gpon/test_core.c) percorreu 16.384 pares de SIDs com duas combinações válidas na sua tabela de teste. Conferiu 4.096 IDs de VLAN com e sem tráfego nativo, além dos 32 valores de tipo de tráfego. |
| Anéis compartilhados | O [teste cruzado](../gpon/test_shared.py) cobriu 1.024 descritores RX, 2.048 TX, limite de 32 bits e as 256 alterações individuais de bits. Nas duas arquiteturas, 97 mudanças afetaram os campos verificados e 159 ficaram fora das máscaras. |
| MIPS em rede isolada | 38 testes de Wi-Fi, GPON, VLAN e LuCI. A bridge virtual entregou 480 quadros em 20 caminhos e 1.920 nas duas matrizes simultâneas. A PON permaneceu separada. |
| QEMU | 51 entradas automáticas em O5, das quais 45 pertencem aos ensaios de falha do canal de gerenciamento. O teste de observação do GEM recusou outras 45 falhas. Os 76 casos de filas foram exercitados por geração de dados. Essas contagens descrevem eventos diferentes. |
| Rede do convidado | Duas execuções completas com onze rodadas cada. Cada execução concluiu oito concessões DHCP na VLAN 600, 14 consultas DNS, 352 ecos UDP e quatro retomadas. A seção de tráfego detalha a primeira execução ampliada. |
| Kit | Duas gerações idênticas, com 62 arquivos. Manifesto conferido depois da extração. O kit permite conferir tráfego com ou sem o ZIP de recuperação. |

### Operações OMCI conferidas no PC e no MIPS

O [comparador de ordem](../omci_profile.py) parte de uma MIB sem objetos dinâmicos. O [teste de sequência](../gpon/test_sequence.py) envia os cinco campos de cada pedido ao [adaptador em C](../gpon/test_omci_sequence.h). O adaptador usa valores fixos de laboratório e chama o mesmo [tratador de quadros](../gpon/rtl9607c_channel.h) do driver. Cada pedido volta a ser enviado com o mesmo identificador de transação. O teste exige a mesma resposta e verifica que a repetição preserva a revisão, o estado da MIB e o número de alterações.

O [exemplo curto](../gpon/exemplo-perfil-omci.json) pediu uma das dez linhas disponíveis na MIB básica. A [sequência completa](../gpon/exemplo-sequencia-omci.json) percorreu os seguintes passos em ambas as arquiteturas.

| Pedidos | Operação e classes | Resultado no teste em C | Contador da MIB |
| --- | --- | --- | --- |
| 1–11 | Upload e Upload Next básicos na classe 2 | Todas as dez linhas devolvidas com instâncias e máscaras esperadas | 0 |
| 12–17 | Get nas classes 5, 7, 256, 257 e 263 | Duas instâncias de software e leituras básicas e estendidas | 0 |
| 18–21 | Set na 262, Create em 268, 272 e 266 | T-CONT, GEM CTP, GAL e interligação Ethernet configurados no modelo | 1 → 4 |
| 22–25 | Get estendido em 266, 268, 272 e 262 | Instâncias presentes e máscaras confirmadas | 4 |
| 26–37 | Upload e Upload Next estendidos na classe 2 | Onze linhas, incluindo as três entidades criadas | 4 |
| 38–40 | Delete em 266, 272 e 268 | Interligação retirada antes dos objetos referenciados | 5 → 7 |
| 41–42 | MIB Reset básico e Get estendido na classe 2 | Configuração removida e contador relido | 0 |

Cada arquitetura também executou seis ordens de criação, seis de remoção e uma série com leituras incompletas, trocas de formato, mudanças durante a leitura e pedidos repetidos como novas transações. Houve dez recusas previstas nos testes de ordem e dez na série adicional. Os valores de sincronização da tabela pertencem aos dados artificiais em C. A ferramenta do kit analisa a ordem, a existência dos objetos e a lista congelada de linhas. Uma máscara isolada não informa qual valor foi escrito. O inventário físico e a interoperabilidade continuam pendentes.

### Medições de tráfego no convidado

A [captura incluída no kit](../gpon/exemplo-trafego.json) contém as leituras de uma execução completa. Cada rodada usou duas pilhas IPv4 isoladas. O [programa do ensaio](../gpon/vm/ip.c) verificou a MTU IPv4 de 1.500 bytes nos dois sentidos. Com fragmentação proibida, 1.472 bytes úteis UDP chegaram e 1.473 foram recusados localmente. Todos os 32 ecos de 1.024 bytes por rodada voltaram íntegros.

O [teste simultâneo](../gpon/vm/guest_path.h) enfileirou as duas direções antes de ler qualquer uma. Cada lado recebeu 16 blocos de 8.192 bytes TCP e 32 datagramas UDP com 26.624 bytes úteis no total. Os dois testes usaram marcadores de execução, sentido e sequência. A tabela mostra a taxa por sentido no intervalo comum, em Mbit/s. As colunas de TX e RX contam descritores concluídos e quadros aceitos pelo GMAC durante toda a janela, incluindo controle de rede. Os contadores não indicaram novos descartes ou falhas nessas janelas.

| Nº | Interface | Geração | TX/RX | RTT p50/p95 em ms | TCP separado ↑/↓ | TCP simultâneo | UDP simultâneo |
| ---: | --- | ---: | ---: | ---: | ---: | ---: | ---: |
| 1 | `pon0` | 9 | 221/241 | 0,043/0,121 | 22,902/197,221 | 138,396 | 83,005 |
| 2 | `pon0.600` | 9 | 221/245 | 0,046/0,190 | 157,595/213,148 | 141,458 | 104,089 |
| 3 | `pon0.303` | 9 | 221/221 | 0,046/0,111 | 179,782/241,137 | 155,612 | 102,897 |
| 4 | `pon0.600` | 10 | 221/245 | 0,049/0,110 | 16,720/151,690 | 137,088 | 18,311 |
| 5 | `pon0` | 10 | 221/221 | 0,043/0,082 | 187,580/219,450 | 134,902 | 106,329 |
| 6 | `pon0.600` | 11 | 221/220 | 0,048/0,173 | 27,326/179,218 | 84,708 | 19,146 |
| 7 | `pon0.600` | 12 | 221/220 | 0,046/0,102 | 73,309/181,155 | 101,232 | 55,076 |
| 8 | `pon0.600` | 151 | 221/220 | 0,052/0,223 | 159,472/207,628 | 141,654 | 17,381 |
| 9 | `pon0.600` | 152 | 221/220 | 0,047/0,103 | 32,971/172,452 | 100,213 | 14,352 |
| 10 | `pon0.600` | 153 | 249/220 | 0,050/0,126 | 26,231/181,962 | 123,047 | 21,598 |
| 11 | `pon0.600` | 154 | 256/232 | 0,053/0,132 | 144,538/213,968 | 84,282 | 33,439 |

Considerando apenas as durações das transferências, o TCP em sequência atingiu 43,549 Mbit/s na subida e 193,177 na descida. A carga simultânea atingiu 116,845 Mbit/s por sentido no TCP e 29,794 no UDP. O desempenho depende da carga e do escalonamento da máquina virtual. Esses valores não estimam a capacidade da fibra.

O cliente DNS usou um nome novo por consulta, sem fixar o dispositivo nem a origem. O ensaio confirmou o IPv4 escolhido pelo kernel, o remetente observado pelo par e o índice de interface recebido via `IP_PKTINFO`. Foram 11 consultas nas rodadas e três no teste temporizado do DHCP. O par isolado não tinha rota para o endereço da administração. O teste não demonstra acesso externo nem isolamento do LuCI em uma OLT real.

### Retomada da bridge virtual

O [teste da bridge](../test_bridge.py) usou quatro portas de cobre virtuais, um par Ethernet em lugar do AP e uma PON separada. Cada um dos dez pares trocou 48 quadros por sentido, com 32.768 bytes de carga Ethernet, antes e depois das quedas. As duas matrizes somaram 1.920 quadros. A matriz sequencial de 480 quadros e os cinco pares de sondas de retorno são contagens separadas. O teste não detectou cópias indevidas nem concessão DHCP na PON.

Na repetição final, o relógio partiu do pedido de reabertura de cada porta. A tabela mostra tempos acumulados em milissegundos. Eles incluem a criação dos processos de teste e a espera pela resposta DHCP. O AP foi representado por Ethernet e o rádio ficou fora do ensaio.

| Par virtual | Encaminhamento | Mesmo IPv4 obtido por DHCP | Primeira troca de 1.514 bytes por sentido |
| --- | ---: | ---: | ---: |
| `lan1` | 4,915 | 23,463 | 23,551 |
| `lan2` | 5,231 | 31,226 | 31,306 |
| `lan3` | 4,959 | 35,445 | 35,534 |
| `lan4` | 4,853 | 78,248 | 78,341 |
| `ap0` | 4,833 | 34,541 | 34,605 |

### Falhas encontradas e repetições

A primeira execução do convidado parou durante a leitura da WAN. O atributo devolveu `EBUSY`, compatível com a disputa pelo bloqueio RTNL. O [leitor do teste](../gpon/vm/guest_dhcp.h) agora reabre o atributo até dez vezes, com 10 ms entre tentativas, apenas para essa falha inicial. O [teste local](../gpon/test_monitor.py) reproduziu sucesso imediato, ocupação transitória e persistente, erro de entrada e saída, resposta vazia, incompleta e contraditória. A nova execução integral do QEMU terminou com `UF_ONU_VM_OK`.

Uma execução das suítes foi interrompida porque o roteiro foi alterado enquanto o shell ainda o lia. A sintaxe foi conferida com `bash -n`. Os totais acima pertencem à repetição integral, já com o roteiro estável.

### Recuperações verificadas individualmente e em sequência

| Falha simulada | Sessão | Geração | TX pendente na falha | RX descartado sem serviço |
| --- | --- | --- | --- | --- |
| Sinal | 108 → 109 | 11 → 12 | 1 | 1 |
| Confirmação de alimentação | 109 → 110 | 151 → 152 | 1 | 1 |
| Isolamento do switch | 110 → 111 | 152 → 153 | 1 | 1 |
| Prazo de supervisão | 111 → 112 | 153 → 154 | 1 | 1 |

Entre a primeira e a segunda queda, a sessão 109 passou por 139 mudanças de geração. Foram 12 casos do serviço e DMA, 48 do estado do GEM e 79 das filas e reservas. As quatro ofertas recusadas antes da troca de rota não consumiram uma geração. Em cada queda, o modelo bloqueou o uso do endereço IPv4 residual. As oito observações do GEM nos extremos de cada teste coincidiram com o serviço simulado em modo claro. A falha de confirmação da alimentação não equivale a interromper a energia da placa.

O instante inicial é o pedido de falha dentro do convidado. O fechamento corresponde à primeira confirmação da interface inativa. A retomada termina quando as duas pilhas trocam novamente datagramas de 1.472 bytes úteis após o novo registro simulado. Esse intervalo inclui a espera do roteiro, a verificação de isolamento, o provisionamento e o DHCP.

| Evento | Rodadas | Fechamento em ms | Retomada em s |
| --- | --- | ---: | ---: |
| Sinal | 6 → 7 | 2,812 | 9,836 |
| Alimentação | 8 → 9 | 1,937 | 9,889 |
| Isolamento | 9 → 10 | 1,876 | 12,046 |
| Prazo de supervisão | 10 → 11 | 2,026 | 9,619 |

As duas execuções ampliadas concluíram com `UF_ONU_VM_OK`. O [verificador](../offline.py) aceitou cada par de arquivos original. Ao trocar os ZIPs, recusou as duas combinações por SHA-256 e contadores divergentes. A conferência de contadores também recusou as cópias de teste cujo hash foi ajustado. Acompanhe a primeira execução com `python3 -B openwrt/offline.py --trafego openwrt/gpon/exemplo-trafego.json --serie-qemu openwrt/history/artifacts/QEMU-bd2e7550.zip`. Os arquivos do PC e do convidado mudaram sem alterar a imagem de RAM.

## Artefatos

| Arquivo | Bytes | SHA-256 |
| --- | ---: | --- |
| `openwrt/UF-WIFI-RAM.uImage` no kit desta versão | 4134135 | `cf0a468cd7e3a7bedeee06c5120ae127cad4dd5806a59281a81a1c7b8b683d57` |
| `openwrt/UF-WIFI.dtb` no kit desta versão | 9511 | `165a7f1f481afd0eafda51b4c2d3cef7c5157bd3b8fd56f674b59fbac6335b9c` |
| `artifacts/UF-WIFI-RAM-bd2e7550.zip` | 4267015 | `aee5bb64f4ae7be6299ba00c765e4bf60f802befcf113660caf265c563f5306c` |
| `artifacts/QEMU-bd2e7550.zip` | 10966 | `7cccd91408be8ddd085036200f5e97b3db84c03ad25e120e3ea612f048619071` |
| [gpon/exemplo-trafego.json](../gpon/exemplo-trafego.json) | 19598 | `7fa896be7d5b567844dbf07589c4d957ce53cbb4c9325b793caa092f7b6b5699` |

O SHA-256 das notas do kernel é `fe05b9c7fef19250a6faf931917e3c3237c8c0b52ee1f44f550f3543645e235e`. Para conferir a versão na árvore do projeto, use `python3 -B scripts/check_backlog.py --artefatos`. O [guia](../gpon/BANCADA.md) descreve a comparação no kit extraído.

## Cobertura por item

Todas as fichas têm evidência de preparação ou teste local. **Os 29 critérios físicos continuam abertos.** Ainda faltam a revisão e os sinais medidos do transceptor, o acionamento físico da via, as filas e o agendador da placa, a OLT autorizada e as medições de serviço.

| Item | Evidência desta rodada |
| --- | --- |
| [GPON-01](../../BACKLOG.md#gpon-01) | PC · Diagnóstico com adaptador simulado distinguiu permissão negada, porta ocupada e ferramenta ausente. Nenhuma porta real foi consultada. |
| [GPON-02](../../BACKLOG.md#gpon-02) | PC · O leitor manteve o aviso de byte inválido e o prompt em dados de teste. |
| [GPON-03](../../BACKLOG.md#gpon-03) | PC · Reconstrução idêntica e CRC do carregamento em RAM conferido por simulação. |
| [GPON-04](../../BACKLOG.md#gpon-04) | PC · 23 regiões de registradores, rota do GMAC0 até a CPU 9, GPIO, rádio e configuração sem MTD conferidos na imagem. |
| [GPON-05](../../BACKLOG.md#gpon-05) | PC e MIPS emulado · Três leituras simuladas, oito combinações dos seletores e textos do LuCI conferidos. Troca de inicialização recusada. |
| [GPON-06](../../BACKLOG.md#gpon-06) | LAN virtual · Quatro LANs e um par Ethernet para o AP recuperaram DHCP e tráfego. A bridge entregou 480 quadros sequenciais e 1.920 nas duas matrizes simultâneas. |
| [GPON-07](../../BACKLOG.md#gpon-07) | PC · Registros fictícios antes, em RAM e depois do retorno comparados. Nenhum reinício físico. |
| [GPON-08](../../BACKLOG.md#gpon-08) | Código local · Parâmetros do script arquivado identificados em check_init.py. A revisão física segue desconhecida. |
| [GPON-09](../../BACKLOG.md#gpon-09) | QEMU · Perda de alimentação ou de inibição e bloqueio após desligamento incerto exercitados. |
| [GPON-10](../../BACKLOG.md#gpon-10) | QEMU · Leituras SMBus do RTL8290 simulado e oito falhas de barramento exercitadas. |
| [GPON-11](../../BACKLOG.md#gpon-11) | QEMU · Confirmação da alimentação, preparação controlada da via e sete falhas de partida exercitadas. |
| [GPON-12](../../BACKLOG.md#gpon-12) | PC · Potências fictícias com erro máximo de 0,3 dB em RX e 0,2 dB em TX. Limites e LOS conferidos. |
| [GPON-13](../../BACKLOG.md#gpon-13) | QEMU · 24 falhas após reset recusadas antes de O2. Referência física pendente. |
| [GPON-14](../../BACKLOG.md#gpon-14) | Simulação em CPU · Sequência de clock e reset com controles artificiais conferida. |
| [GPON-15](../../BACKLOG.md#gpon-15) | QEMU · Alarmes LOS, LOF e LOM e cinco falhas de rota de interrupção exercitados. |
| [GPON-16](../../BACKLOG.md#gpon-16) | PC e MIPS emulado · As 97 alterações de bits cobertas pelas máscaras foram detectadas. QEMU exercitou tráfego misto, metadados OMCI e RX de 1.980 bytes. |
| [GPON-17](../../BACKLOG.md#gpon-17) | QEMU · 64 falhas de leitura do GMAC, leitor ausente e sete erros de disposição do DMA recusados. Interrupções simultâneas, NAPI e parada simuladas. |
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
| [GPON-29](../../BACKLOG.md#gpon-29) | PC · Kit de 62 arquivos reproduzido e conferido. A conferência local cruzou cinco artefatos. Os 29 critérios físicos continuam abertos. |
