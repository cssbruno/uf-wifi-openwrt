# UF-WIFI rev. A · Anéis do GMAC e recuperação do serviço

**RAM 0ab3345a · 22 de dezembro de 2026** · [Backlog](../../BACKLOG.md) · [Roteiro](../../ROADMAP.md) · [Guia de bancada](../gpon/BANCADA.md)

**A conexão física GPON continua sem comprovação.** Esta rodada usou arquivos locais, uma rede virtual isolada e emulação. Não houve acesso à UART da placa, à flash, ao transceptor ou a uma OLT real. A última versão instalada conhecida é `9c457380`. A imagem testada anteriormente em RAM na placa foi `fc70664e`. Mantenha a fibra desconectada.

## O que mudou

O [driver do GMAC](../gpon/gmac.patch) fornece uma leitura independente das configurações dos anéis compartilhados. O [controle de DMA](../gpon/rtl9607c_dma.h) verifica o alinhamento e os intervalos de endereço de 32 bits. Ele recusa sobreposição entre os descritores RX e TX ou com a área de descritores e dados do canal de gerenciamento. Sob o bloqueio RTNL, compara duas vezes os campos estáveis de oito registradores com a configuração do driver. A conferência cobre formato, habilitação dos motores, preservação das etiquetas, bases DMA e as duas representações da capacidade RX.

O [controlador](../gpon/rtl9607c_controller.c) exige a conferência ao associar as filas, antes e depois de enfileirar o ACK da atribuição do GEM de gerenciamento, ao configurar dados e durante a supervisão. Uma falha antes do envio impede o ACK. Uma falha depois do envio impede a abertura do canal e evita uma segunda confirmação. A perda de RX na sessão ativa interrompe o serviço simulado.

O diagnóstico `uf-gpon gmac` só lê os campos necessários e devolve um estado sem endereços. A comparação local de portas exige duas confirmações do GMAC, uma antes e outra depois dos três pings. O teste com registradores em memória não prova que o barramento físico aceita a mesma leitura, que a fila OMCI é independente ou que o motor parou.

O kit inclui [três amostras fictícias](../gpon/exemplo-amostras.json) e um [retorno fictício](../gpon/exemplo-retorno.json). O [verificador](../bench_records.py) compara a transcrição do LuCI com os campos da via, o reset e os três seletores. O coletor opcional verifica a continuidade da inicialização e omite o identificador da sessão. A comparação de retorno usa versões, perfil, modo, VLANs, porta, respostas locais e acesso ao LuCI. O programa não observa a origem dos arquivos nem reinicia a placa.

## Validação local

| Ambiente | Resultado observado |
| --- | --- |
| Compilação MIPS | Imagem e DTB idênticos na recompilação. Kernel de 9.265.664 bytes e 459 entradas no initramfs. Persiste o aviso herdado `unit_address_vs_reg` em `/soc`. |
| PC | 223 testes na suíte completa e 201 na rápida. As suítes têm casos em comum. |
| MIPS emulado em rede privada | 38 testes de Wi-Fi, GPON, VLAN e LuCI. |
| Bridge isolada | 480 quadros em 20 caminhos após retorno do enlace. Nenhuma cópia na PON ou nas outras portas. A interface do AP é virtual. |
| [Comparação de registradores](../gpon/test_shared.py) | PC e MIPS emulado, com 1.024 descritores RX e 2.048 TX. Em cada arquitetura, 97 alterações de um bit recusadas e 159 fora das máscaras aceitas. Rejeitada a passagem do anel pelo limite de 32 bits. |
| [QEMU sem placa de rede externa](../gpon/test_vm.py) | 64 falhas de leitura, leitor ausente e sete disposições DMA inválidas recusadas. Seis falhas da via de interrupção no contador GTC e nove vencimentos de TO1. |
| Canal de gerenciamento | 51 entradas automáticas em O5. Incluem 21 falhas em dois momentos cada, uma expiração durante a mensagem e duas falhas com canal aberto. São 45 ensaios de falha incluídos no total. |
| Rede do convidado | 352 respostas UDP para 352 envios. Nas 11 rodadas, cada sentido do TCP transportou 32.768 bytes. Medianas de ida e volta de 0,054 a 1,252 ms e percentis 95 de 0,179 a 4,898 ms. TCP agregado de 11,76 Mbit/s na subida e 22,56 na descida. Estes números dependem do emulador. |
| DHCP e sessões | Oito concessões na VLAN 600. O teste de renovação verificou mudança de DNS, perda da concessão, limpeza e retorno. O convidado descartou 60 quadros RX antigos, quatro sondas durante inatividade e 18 quadros recusados na admissão. |
| Kit extraído | Duas gerações idênticas com 57 arquivos. Manifesto, imagem, exemplos, quatro registros individuais e sequência do QEMU conferidos sem divergência. |

### Quatro recuperações da mesma execução

| Falha virtual | Sessão antes → depois | Geração antes → depois | TX pendente na falha | RX descartado sem serviço |
| --- | --- | --- | --- | --- |
| Perda de sinal | 108 → 109 | 11 → 12 | 1 | 1 |
| Perda da confirmação de alimentação | 109 → 110 | 72 → 73 | 1 | 1 |
| Perda de isolamento | 110 → 111 | 73 → 74 | 1 | 1 |
| Prazo de supervisão vencido | 111 → 112 | 74 → 75 | 1 | 1 |

As oito observações virtuais do GEM concordaram com o serviço simulado em modo claro. Cada falha deixou um IPv4 antigo na interface, com o serviço bloqueado. A leitura de alimentação foi alterada no modelo. O ensaio não cortou a energia da placa. Entre a primeira e a segunda falha houve outras mudanças de serviço na mesma sessão. O verificador admite avanços de geração e rejeita regressões.

## Artefatos

| Arquivo | Bytes | SHA-256 |
| --- | ---: | --- |
| `openwrt/UF-WIFI-RAM.uImage` no kit desta versão | 4133751 | `edb557d45768fe1e0179c504d38d780c3e2fd53c7ea37310fe308c2d052236b7` |
| `openwrt/UF-WIFI.dtb` no kit desta versão | 9511 | `165a7f1f481afd0eafda51b4c2d3cef7c5157bd3b8fd56f674b59fbac6335b9c` |
| `artifacts/UF-WIFI-RAM-0ab3345a.zip` | 4251841 | `809cc94371434795dfd3df1659abe75a2e57c8d65e7b4303a787c6566c271a96` |
| `artifacts/QEMU-0ab3345a.zip` | 10915 | `270d876d1ba08b073b0e8d5a766368c1cc79094a7f04819100991a04e3605d4f` |

O SHA-256 das notas do kernel desta imagem é `00c6320ea6c0b4a7e0619ed301daaf24c1bf09698ccb77672740c40c383836d9`. A comparação de notas identifica o kernel. Para detectar um reinício do mesmo kernel, a coleta opcional compara também o identificador de inicialização em memória.

## Cobertura por item

Cada linha descreve uma verificação parcial em software ou a análise da implementação local. **Os 29 critérios de bancada permanecem abertos.** Consulte as [matrizes de preparação](../../PREPARO.md) para as hipóteses de integração e os campos ainda sem medida.

| Item | Evidência desta rodada |
| --- | --- |
| [GPON-01](../../BACKLOG.md#gpon-01) | PC · Diagnóstico com adaptador simulado distinguiu permissão negada, porta ocupada e ferramenta ausente. Nenhuma porta real foi consultada. |
| [GPON-02](../../BACKLOG.md#gpon-02) | PC · O leitor manteve o aviso de byte inválido e o prompt em dados de teste. |
| [GPON-03](../../BACKLOG.md#gpon-03) | PC · Reconstrução idêntica e CRC do carregamento em RAM conferido por simulação. |
| [GPON-04](../../BACKLOG.md#gpon-04) | PC · 23 regiões de registradores, rota do GMAC0 até a CPU 9, GPIO, rádio e configuração sem MTD conferidos na imagem. |
| [GPON-05](../../BACKLOG.md#gpon-05) | PC e MIPS emulado · Três leituras simuladas, oito combinações dos seletores e textos do LuCI conferidos. Troca de inicialização recusada. |
| [GPON-06](../../BACKLOG.md#gpon-06) | LAN virtual · 20 caminhos e 480 quadros após retorno. A comparação exige duas confirmações do GMAC por porta em quatro relatórios artificiais. |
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
| [GPON-18](../../BACKLOG.md#gpon-18) | QEMU · 4.096 entradas de VLAN, cinco verificações de portas e 20 falhas de barramento exercitadas. |
| [GPON-19](../../BACKLOG.md#gpon-19) | PC · Perfil de teste fictício conferido. A OLT real ainda não foi identificada. |
| [GPON-20](../../BACKLOG.md#gpon-20) | PC · Formato de registro testado com atenuação e capacidade de medir rajadas declaradas em dados fictícios. |
| [GPON-21](../../BACKLOG.md#gpon-21) | QEMU · 51 entradas em O5, incluindo 45 ensaios de falha do canal de gerenciamento. |
| [GPON-22](../../BACKLOG.md#gpon-22) | PC · Solicitação simulada em O5, falha do provedor e tratamento sem repetição testados. Método real indefinido. |
| [GPON-23](../../BACKLOG.md#gpon-23) | PC e QEMU · 13 pedidos OMCI em dez classes e formatos básico e estendido exercitados. |
| [GPON-24](../../BACKLOG.md#gpon-24) | QEMU · 45 falhas de leitura do GEM recusadas e oito leituras virtuais em modo claro conferidas. |
| [GPON-25](../../BACKLOG.md#gpon-25) | QEMU · 352 de 352 respostas UDP e 32.768 bytes TCP por sentido nas 11 rodadas. |
| [GPON-26](../../BACKLOG.md#gpon-26) | QEMU e MIPS emulado · Oito concessões DHCP na VLAN 600 e bloqueio de IPv4 antigo em pon0 e cinco VLANs. |
| [GPON-27](../../BACKLOG.md#gpon-27) | QEMU · Quatro falhas e recuperações conferidas individualmente e em sequência sem divergências. |
| [GPON-28](../../BACKLOG.md#gpon-28) | Bridge isolada · A interface que substitui o AP trocou 192 quadros em oito caminhos. Rádio sem ensaio físico. |
| [GPON-29](../../BACKLOG.md#gpon-29) | PC · Kit de 57 arquivos reproduzido e conferido. Cada uma das 29 fichas distingue a evidência local do aceite físico. |
