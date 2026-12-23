# UF-WIFI · Preparação dos ensaios GPON

[29 critérios de aceite](BACKLOG.md) · [Conferência da RAM](openwrt/RELATORIO-21d1b9a1.md) · [Guia de arquivos locais](openwrt/gpon/BANCADA.md)

Esta folha separa o que o software compara do que a bancada precisa medir. As tabelas descrevem o modelo atual do repositório. **Nesta revisão, mantenha a fibra desconectada.** Os valores virtuais não definem pinagem, polaridade, potência ou prazos da placa. Para um valor sem evidência, registre “desconhecido”. Não use zero para substituir uma medição ausente.

## GPON-01 a 07 · Referência, console e LAN

| Item | O que registrar em cada tentativa | Como reconhecer uma divergência |
| --- | --- | --- |
| 01 | Ferramentas `sb` e `fuser`, identificação do adaptador sem número de série, permissões de leitura e escrita, resultado da consulta de ocupação | Sem permissão, a consulta de ocupação não confirma disponibilidade. O terminal exige que o CP2102 corresponda ao seletor informado e que o destino permaneça igual depois da consulta. Distinguir porta ocupada, ferramenta ausente e resultado inconclusivo. O [teste local](openwrt/gpon/test_native_id.py) substitui a porta e as consultas por simulações. |
| 02 | [Linhas separadas para U-Boot e Linux](openwrt/gpon/BANCADA.md#console-com-filtro-de-caracteres), taxa, formato, controle de fluxo, prompt reconhecido, presença de `[erro RX]` e instante da primeira falha | A configuração de referência do [terminal](scripts/console.py) é 115200 8N1. Um erro de recepção invalida o trecho afetado. Preservar somente a descrição da fase. |
| 03 | CRC32, SHA-256 e tamanho do arquivo, manifesto, notas do kernel e resultado da transferência | Conferir o [relatório atual](openwrt/RELATORIO-21d1b9a1.md). Um teste entre processos não confirma o boot. |
| 04 | Modelo e revisão, kernel, DTB, GPIO reservados, I²C desativado, rádio, ausência de MTD, estado da bridge e da porta 5 | A [verificação do DTB](openwrt/verify.py) confere o arquivo. Use `--arvore` com uma [cópia local](openwrt/gpon/BANCADA.md#comparação-local-da-árvore-de-dispositivos) e registre divergências, contagem de nós e acréscimos em `/chosen`. Falta comparar a árvore da placa na inicialização observada. |
| 05 | Três linhas de leitura e quatro campos independentes do painel | O [exemplo de amostras](openwrt/gpon/exemplo-amostras.json) separa o kernel, a inicialização, o perfil, o modo, o reset e os seletores. Painel ausente deixa a comparação pendente. |
| 06 | Uma linha por conector, porta aprendida, velocidade e duplex, contadores de ambos os lados, resultado do GMAC antes e depois, respostas, vazão e recuperação | Manter o mesmo equipamento, cabo, protocolo, tamanho e duração. Conferir as quatro referências por sentido com `--matriz-lan`. O [exemplo de LAN](openwrt/gpon/exemplo-lan.json) usa mapeamento e metas fictícios. Os três pings locais não medem vazão. |
| 07 | Versão, modo, integridade, VLANs, painel, porta e respostas antes, em RAM e após o retorno | O [exemplo de retorno](openwrt/gpon/exemplo-retorno.json) exige retorno automático declarado, sem nova carga. Preservar o estado inicial e interromper se houver diferença. |

## GPON-08 a 12 · Transceptor e perfil

| Sinal ou componente | Origem da informação | O que ainda falta comprovar nesta unidade |
| --- | --- | --- |
| Europa e RTL8290 | [Perfil reconhecido pelo driver](openwrt/gpon/rtl8290_profile.h) | Marcação e revisão montadas, documento da peça e tradução de cada bloco para essa revisão |
| TXDIS 2 e TXPWR 4 | [Parâmetros do script arquivado](openwrt/gpon/check_init.py) | Ligação, polaridade, nível no reset, independência entre inibição de TX e alimentação, retorno de estado e condição na falha |
| Interrupção 8 | Mesmo script. Existe conflito possível com a rota de I²C1 | Linha efetiva, multiplexação, polaridade, origem e reconhecimento do evento |
| I²C0 e cliente 0x55 | Hipótese exigida pelo leitor MIPS. Os dois mestres ficam desativados na árvore desta imagem | Esquema da revisão, rota e endereço reais, exclusividade e acesso não destrutivo aos indicadores |

### GPON-08 · Conferir o mapa da revisão

Faça a comparação no PC com o [modelo em branco](openwrt/gpon/mapa-transceptor.json). O [verificador do mapa](openwrt/gpon/wiring.py) lê a cópia local da imagem e do DTB. Ele não abre a placa nem configura pinos. Com o modelo em branco, o código de saída esperado é 1.

```sh
python3 -B openwrt/gpon/wiring.py openwrt/gpon/mapa-transceptor.json
```

Se a árvore local da compilação estiver disponível, acrescente `--pinctrl` com o caminho para `drivers/pinctrl/realtek/pinctrl-rtl9607c.c`. A ferramenta confere a versão pelo SHA-256, seis listas de pinos e a presença dos grupos no driver. Sem essa opção, mostra as referências de software e indica `pinctrl_conferido=false`.

Em uma cópia privada do modelo, mantenha separados o esquema em `documentado` e o levantamento independente em `medido`. Use referências distintas para os dois registros e rótulos locais sem dados de assinantes. Deixe `null` onde faltar evidência. Não copie os pinos de software para preencher o levantamento.

- Registre a revisão da placa, a marcação e a revisão da peça. Para cada sinal, identifique os pontos elétricos de origem e destino, o pino, a exclusividade e o nível no reset. Os níveis aceitos são `alto`, `baixo` e, apenas no reset, `alta_impedancia`.
- Para os comandos, a interrupção e os dois retornos, registre o nível ativo. Para os retornos, registre também a independência da leitura. Usar o mesmo ponto do comando como confirmação gera conflito.
- Para I²C, registre porta, endereço de sete bits em decimal, frequências em Hz e a confirmação de leituras sem efeito colateral. A ferramenta compara os dados com o [leitor opcional](openwrt/gpon/rtl8290_status.h) e verifica a divisão exata do relógio. A lista do grupo I²C0 não basta para atribuir SCL e SDA individualmente.
- O resultado distingue ausências, conflitos de cada fonte com o software e divergências entre as fontes. Código 2 indica arquivo inválido ou versão incompatível. Código 0 indica apenas coerência entre os dados fornecidos e as referências verificadas. A imagem continua passiva.

### GPON-10 · Cliente de estado do transceptor

O [adaptador opcional](openwrt/gpon/rtl8290_status.c) recebe o canal da árvore de dispositivos. A numeração de adaptadores do Linux pode variar. A reserva exige que o canal pertença ao mestre do próprio switch e que o endereço `0x55` esteja livre. O código não varre o barramento. Os dois mestres continuam desligados na imagem de RAM.

- **Antes de habilitar o mestre em uma versão futura** — Confronte pinos, alimentação, níveis elétricos, endereço e efeitos de cada leitura com o esquema e a revisão do transceptor. O driver de barramento selecionado no projeto habilita o relógio e altera um campo de temporização durante a inicialização. O mestre precisa concluir a inicialização antes da reserva.
- **Rota e frequência** — O código verifica mestre `0xb4`, SCL0, SDA0, grupo `i2c0` e ausência de outro mestre ativo. Confira a frequência de referência e a do canal por medição. O teste rejeita divisão fracionária e valores que não cabem nos dez bits do divisor. As frequências do ensaio virtual são fictícias.
- **Ciclo de vida** — Reserve o cliente antes de associá-lo ao controlador. Após o desligamento, confirme a retirada do controlador e só então desfaça o vínculo, libere o cliente e finalize o adaptador. Uma retirada do cliente não confirma o corte de alimentação.
- **Ensaio local** — O [teste da rota](openwrt/gpon/test_status_route.c) confere propriedades e relógio. O [barramento virtual](openwrt/gpon/vm/guest_status_bus.h) confere conflitos e retenção das referências. A validação física ainda exige sinais do instrumento independente.

### Matriz de falhas do transceptor

Use `python3 -B openwrt/offline.py --protecao openwrt/gpon/exemplo-protecao.json --json` para conferir o [exemplo fictício](openwrt/gpon/exemplo-protecao.json) de 73 eventos. Compare os limites documentados com `settle_us`, `startup_timeout_ms` e `shutdown_timeout_us`. Os números do exemplo são fictícios. O [guia](openwrt/gpon/BANCADA.md#registros-do-bloqueio-de-tx-e-da-alimentação) descreve as sete tentativas e o cálculo com a incerteza de cada instante.

| Situação | Verificação do modelo | Evidência física pendente |
| --- | --- | --- |
| Partida | `inhibited` confirma o bloqueio antes e depois de conferir a ausência de alimentação. A espera mínima começa quando `powered` confirma a alimentação após o pedido de `power` | Estado de saída desde o primeiro instante, realimentação da alimentação e tempo até a estabilização |
| Revisão ou perfil incompatível | `validate` deve recusar antes de `stage`. O nome do arquivo não seleciona uma revisão física | Correspondência da revisão e limites fornecidos para a peça |
| Leitura parcial ou barramento indisponível | O controlador exige um cliente registrado e o barramento disponível antes de pedir energia. Cada aplicação deve confirmar 256, 256, 125 e 3 bytes lógicos, respectivamente. A leitura de estado visita 0x83, 0x01, 0x01 e 0x83. O código compara comprimentos e bytes de A0, A2, A4 e potência em ordem direta e inversa. Uma falha no preparo chama `abort_stage` | Ordem e semântica não destrutiva de cada leitura. Registrar apenas bloco, resultado e fase |
| Reset | `prepare_lane` mantém o bloqueio. `qualify` exige confirmação independente. A segunda comparação do perfil ocorre sem novo preparo | Bloqueio durante toda a transição, referência e sincronismo medidos, integridade do perfil após o reset |
| Prazo vencido ou perda de confirmação | A supervisão interrompe a sessão mesmo sem uma nova interrupção de hardware | Prazos da revisão, instante da perda, reação do circuito, estado da LAN e da via |
| Perda de serviço com DMA ativo | O controlador fecha a admissão de quadros, impede o rearmamento da interrupção e pede o corte antes da espera pelo NAPI. A memória fica reservada até a confirmação de parada do motor | Correlacionar o instante da perda com a inibição, a resposta da alimentação, o último acesso do DMA e a continuidade da LAN |
| Falha no desligamento | `halt` precisa funcionar sem o barramento. O controlador exige duas confirmações de corte e uma leitura de inibição entre elas. Se o tempo exceder o máximo, a próxima partida fica bloqueada | Estado independente da saída e da alimentação. Não reiniciar o ensaio em condição desconhecida |

O [controle GPIO](openwrt/gpon/rtl9607c_supply_gpio.h) recebe dois comandos e dois retornos separados. A [integração virtual](openwrt/gpon/vm/guest_gpio.h) usa sinais fictícios. A revisão da placa ainda precisa comprovar a disponibilidade, independência, direção e polaridade de cada linha. Uma saída comandada não serve como retorno físico. Se a revisão não oferecer essas entradas, falta outra fonte de confirmação independente.

A [interface da placa](openwrt/gpon/rtl9607c_controller.h) ainda requer a integração física. Os três prazos opcionais de GPIO podem ser conferidos em uma cópia do exemplo com o [procedimento de retorno](openwrt/gpon/BANCADA.md#prazos-de-retorno-da-alimentação). O teste de [medições](openwrt/measurements.py) usa potência RX e TX, referência, incerteza, atenuação e LOS em três momentos. Os limites do exemplo são fictícios. O método deve discriminar rajadas TX e registrar a referência e a calibração dos instrumentos.

### GPON-11 · Conferir o mapa de calibração sem placa

O [adaptador opcional](openwrt/gpon/rtl8290_calibration.h) serve para áreas voláteis que preservam os bytes. A [configuração do convidado](openwrt/gpon/vm/calibration_map.h) usa quatro áreas de RAM e oito trechos fictícios. Os números dessas áreas não indicam endereços I²C. O código exige confirmação independente da revisão, da alimentação e do bloqueio de TX. Uma revisão que exija conversão de unidades, cálculo de novos valores ou escrita persistente fica fora desse modelo.

```sh
(cd openwrt/gpon && python3 -B -m unittest test_monitor.TestImage.test_calibration)
```

O teste cobre os 640 bytes do perfil e a transição entre páginas. Durante a última partida simulada, o resumo `calmap=v1` deve mostrar 52 escritas, 312 leituras e 730 verificações. As leituras incluem a conferência inicial e duas novas conferências, antes e depois do preparo da via. O resumo fica no console da máquina virtual e não inclui valores de calibração. A retirada do perfil deve limpar as cópias temporárias. A revisão da placa, a origem dos limites e a potência medida continuam pendentes.

O [controle integrado](openwrt/gpon/rtl8290_transceiver.h) vincula a alimentação a uma única transação de calibração por partida. Antes de pedir energia, compara os quatro blocos com uma referência independente aprovada para a unidade e a revisão. Duas cópias iguais do arquivo de fábrica comprovam apenas a integridade. O [teste](openwrt/gpon/test_transceiver.c) troca um byte por vez, simula uma mudança simultânea na origem e no destino e perde a confirmação do descarte. Nessa última situação o controle ainda pede o corte da alimentação e bloqueia nova partida. A imagem passiva fica sem esse módulo.

### GPON-12 · Conferir o desvio de RX com TX inibido

O [cálculo local](openwrt/gpon/rx_calibration.py) trabalha com pares de leituras já registrados. Pode ser usado sem OLT ou dados de transmissão. O [exemplo fictício](openwrt/gpon/exemplo-ajuste-rx.json) demonstra o formato.

```sh
python3 -B openwrt/gpon/rx_calibration.py openwrt/gpon/exemplo-ajuste-rx.json
```

Informe o ponto de comparação, a validade do certificado, os limites do medidor e a tolerância documentada. Use textos decimais em dBm para potência e em dB para incerteza e tolerância. Os tempos em nanossegundos devem estar alinhados ao mesmo relógio monotônico. Inclua a incerteza desse alinhamento em `incerteza_ns` e a da comparação em `incerteza_db`. Cada janela deve conter a leitura da ONU mesmo com a incerteza. A alimentação, a inibição de TX e a presença de sinal precisam estar confirmadas em cada par.

Use de 4 a 64 pares com pelo menos dois níveis distinguíveis em cada fase. Em `ajuste`, o programa calcula a diferença entre referência e ONU e amplia cada intervalo pela incerteza. O ponto médio dos extremos reduz ao mínimo o maior erro possível para uma correção constante. Em `validacao`, testa o mesmo valor em pontos posteriores dentro da faixa de leituras do ajuste. Se o erro máximo aumentar ou superar a tolerância em qualquer fase, o programa omite a correção.

No exemplo, o erro máximo de validação cai de 0,6 para 0,2 dB. O resultado vale apenas para a série simulada. O cálculo não altera o perfil, o APC nem a potência de transmissão. Ainda faltam medições da unidade e o ensaio de rajadas.

## GPON-13 a 15 · Reset e interrupções

O [modelo do reset](openwrt/gpon/reset_flow.h) exige identificação, isolamento, bloqueio de TX e referência antes das transições. O responsável pela via deve especificar, na mesma base de tempo monotônica, os cinco limites absolutos para modo, sincronismo, comando de reset, liberação e conclusão. O prazo global também limita cada fase. Uma espera repetida não prorroga o prazo. O número máximo de consultas não serve como prazo em segundos. A cada fase, manter uma referência da LAN com enlace, erros, descartes e contadores de ida e volta. Uma alteração da LAN invalida a hipótese de isolamento.

O [adaptador da via](openwrt/gpon/rtl9607c_lane.c) usa o relógio de inicialização do Linux, `CLOCK_BOOTTIME`, em nanossegundos. Cada leitura deve trazer uma marca de tempo obtida durante a própria coleta. O controlador confirma a alimentação e a inibição antes e depois de cada leitura válida e das operações da via. O menor prazo entre a fase, o reset e a partida limita a espera. A confirmação elétrica continua necessária, inclusive se o barramento parar de responder.

O [ensaio em memória](openwrt/gpon/test_lane.c) percorre os 16 estados possíveis do MAC. O [convidado](openwrt/gpon/vm/guest_lane.h) interrompe a tentativa depois da mudança do seletor, do comando de reset, da liberação e da leitura final. Registre o último efeito de relógio e de reset em separado. Se faltar a confirmação de uma escrita, preserve a inibição e trate o estado como incerto. No caso de falha entre o comando e a liberação, o MAC pode continuar em reset. Ainda faltam as medições da LAN e o procedimento de recuperação específico da placa.

A [partida](openwrt/gpon/rtl9607c_rxtx.c) verifica o DMA compartilhado imediatamente antes de preparar a via, depois de reler o perfil e após as verificações de VLAN e interrupção. O [ensaio virtual](openwrt/gpon/vm/fixture.c) altera ou omite cada leitura e simula dois tipos de erro de retorno. As duas passagens pelos oito registradores em cada etapa geram 192 casos. A falha deve impedir a nova sessão, preservar as tabelas e pedir o desligamento. Outros sete casos simulam um anel RX diferente, anel ou NAPI ocupado, reservas de dados e de gerenciamento e transmissões pendentes de cada tipo. Nenhum deles permite iniciar o reset ou liberar os recursos da sessão anterior. O teste da LAN física continua necessário.

| Fase | O que comparar | Falha a distinguir |
| --- | --- | --- |
| `WAIT_MODE` e `WAIT_LANE` | Modo e seleção de referência, sincronismo observado e link do cobre | Referência ausente, via parada ou evento de outra porta |
| `WAIT_ASSERT` e `WAIT_RELEASE` | Confirmação da mudança em cada comando. Duas novas leituras do reset em torno da verificação do modo antes da liberação. Sincronismo independente mantido | Reset interrompido, confirmação antiga ou falha de leitura |
| `WAIT_DONE` e `MAC_CONFIRMED` | Término do novo ciclo, estado MAC e nova comparação do perfil | Bit de término antigo, falha após o reset ou efeito no switch |
| `hold`, `resume` e `halt` | Bloqueio durante ajustes e devolução do controle de temporização ao MAC somente após conferência | Perda do bloqueio ou da alimentação em qualquer fase. A parada independe do sucesso do barramento |

| Fonte | Identificação no projeto | Amostras esperadas antes, durante e após o evento |
| --- | --- | --- |
| Módulo | Pino 8 sugerido pelo arquivo de fábrica | Estado da linha, causa e confirmação independentes. A rota real permanece desconhecida. |
| Switch e GTC | Entrada 15 no controlador de interrupções da árvore compilada | Máscaras de cobre e GPON, pendências de cada origem, passagem do contador de superquadros, LOS, LOF, LOM, eventos tratados por IRQ ou supervisão. Um evento da LAN não pode ser consumido como evento óptico. |
| GMAC0 | Entrada 36 na árvore compilada | Pendência de gerenciamento, máscara, confirmação, trabalho NAPI e devolução de descritores. Comparar também a entrega da LAN durante eventos simultâneos. |

### GPON-15 · Como distinguir uma falha de recepção de um evento pendente

O [perfil de recepção](openwrt/gpon/rtl9607c_receiver.h) precisa dos níveis óptico e de recuperação de relógio (CDR) com sinal normal, habilitações, polaridades, filtro, controles de rajada e duração máxima da coleta. Confronte esses campos com as indicações independentes de referência, sincronismo, sinal, alarme do módulo e inibição de TX. Registre a origem de cada valor por revisão. Nenhum valor do convidado serve como configuração da placa.

| Caso | Leituras e eventos a comparar | Resultado exigido |
| --- | --- | --- |
| Mudança entre as duas amostras | Configuração e nível bruto do sinal, estado de reset e parâmetros digitais da rajada | Interromper a tentativa. Preservar a causa e indicar qual leitura mudou. |
| Falha da qualificação durante a supervisão | Evento GPON e mudança de enlace de cobre pendentes ao mesmo tempo | Antes do despacho, as duas pendências e o histórico de eventos permanecem disponíveis. |
| LOS, LOF ou LOM transitório | Estado atual normal e histórico com um único alarme. Comparar a entrega da IRQ com a consulta periódica | O despacho lê os históricos de subida e descida uma vez cada. A proteção interrompe a sessão e preserva a pendência do cobre. |
| Polaridade da interrupção alterada | Rota, linha Linux, máscaras e controle de polaridade antes e depois da amostra | Interromper o uso da rota. No ensaio periódico, preservar as duas pendências e não ler o histórico. |

O [teste em memória](openwrt/gpon/test_receiver.c) cobre a leitura nas duas ordens e o prazo da amostra. O [ensaio virtual](openwrt/gpon/vm/guest_activation.h) separa a qualificação da leitura dos eventos. Na IRQ efetivamente entregue o despachante reconhece a pendência GPON antes de qualificar a recepção. O teste de preservação de ambas as pendências usa a supervisão periódica antes desse reconhecimento.

As entradas da árvore não são números fixos da IRQ Linux. Registrar a associação em execução. O [teste do switch](openwrt/gpon/rtl9607c_irq.c) com evento de cobre não demonstra a chegada de um evento GPON.

## GPON-16 a 18 · Descritores, filas e isolamento

### Formato por sentido

A tabela descreve o [modelo de dados](openwrt/gpon/rtl9607c_data.h), o [controle de DMA](openwrt/gpon/rtl9607c_dma.h) e os [exemplos do convidado](openwrt/gpon/vm/guest_dma.h). SID identifica um fluxo de sete bits. O número da porta GEM tem doze bits. Uma fila da API do fabricante não identifica por si só o anel Linux.

| Fluxo | Campos que o código exige | Caso de teste e hipótese física pendente |
| --- | --- | --- |
| OMCI RX, PON → CPU | Descritor RX de 16 bytes. OWN devolvido, endereço esperado, início e fim no mesmo descritor, sem erros de DMA. Motivo 229 em `opts2[28:21]`, porta 5 em `opts3[19:16]`, SID em `opts3[28:22]`. Sem etiqueta VLAN extraída. Sessão e GEM da fila devem conferir. | Anel virtual com oito posições, passo de 2.048 bytes e deslocamento de 2. Mensagem básica de 48 bytes ou estendida de 14 a 1.980 com capacidade declarada. O modelo rejeita motivo, tamanho ou endereço incorretos. Confirmar na placa alinhamento, porta, motivo, extração, FCS e posição do campo de integridade OMCI. |
| OMCI TX, CPU → PON | Descritor de 20 bytes. `opts1` usa a base `0x38800000` mais comprimento e fim do anel. `opts2` seleciona a porta 5 e `opts3` combina `0x00b00000` e SID. O proprietário publica OWN por último. | A referência arquivada usa índice 4 e consulta pelo bit 0. Confirmar fila, função do bit 27, CRC e FCS, sem projetar o tratamento da Ethernet na mensagem. Verificar fila cheia, conclusão tardia e mudança de endereço. |
| Ethernet RX, switch → CPU | Anel compartilhado com etiqueta ApolloPro em banda. Separar cobre da porta 5. O caminho de dados da PON confere SID, geração, serviço e VLAN antes da entrega. | O teste de configuração MIPS usa 1.024 descritores. O convidado usa um anel menor. Conferir tamanhos, remoção de FCS, posição da etiqueta e preservação do cobre quando há uma conclusão antiga. |
| Ethernet TX, CPU → switch | Anel de transmissão compartilhado. O caminho de dados usa etiqueta ApolloPro de oito bytes, máscara da porta 5, SID e concessão ativa. O cobre não pode indicar destino PON. | O teste MIPS usa 2.048 descritores. O modelo reserva capacidade para respostas OMCI. Medir interferência entre filas, erros e prazo de devolução sob carga. |

Para cada sentido, guardar contagens de enviados, aceitos, rejeitados, pendentes e devolvidos, com instante e motivo da primeira divergência. Descartar o conteúdo dos quadros. Os campos da tabela explicam o parser atual, sem atestar o formato entregue pelo hardware.

Para conferir a [amostra simulada](openwrt/gpon/exemplo-descritores.json), execute `python3 -B openwrt/offline.py --descritores-omci openwrt/gpon/exemplo-descritores.json`. O [comparador](openwrt/omci_descriptors.py) verifica publicação e devolução, inclusive na última posição de cada anel. O [guia de campos](openwrt/gpon/BANCADA.md#descritores-de-gerenciamento-omci) explica como cruzar a amostra com a sessão e as filas sem incluir endereços ou mensagens. As declarações de mapeamento e integridade dependem de medição independente.

O [teste de transmissão](openwrt/gpon/test_omcc_tx.c) percorre anéis de 16 a 2.048 posições, com até oito respostas OMCI entre quadros de dados. Antes de processar um pedido, o controlador compara a sequência de respostas pendentes com o anel usando metadados da CPU. Na devolução, exige que apenas OWN tenha mudado no descritor TX da PON. Compare a escrita do hardware com essa hipótese para dados e gerenciamento em separado. Uma divergência exige caracterização dos campos que o GMAC pode alterar. A aplicação da regra à placa ainda depende dessas medições.

O [teste de retenção](openwrt/gpon/test_omcc_ring.c) usa as funções de publicação e retirada do controlador compilado. Para reproduzir o teste em memória, use `python3 -B openwrt/gpon/test_shared.py` com `UF_QEMU_MIPS` apontando para o emulador local após compilar a imagem. O teste simula a devolução de cada posição entre duas consultas e verifica a preservação dos bytes em falhas de parada. Ele cobre ainda 50 falhas na preparação do anel.

| Momento no preparo de RX | Evidência necessária em caso de falha |
| --- | --- |
| Antes do primeiro descritor | O anel permanece sem dono, sem novas escritas nos descritores e sem publicação do endereço. |
| Após preparar os descritores e antes de informar a base | A publicação permanece bloqueada. O anel continua reservado até a confirmação de parada. |
| Depois da publicação e das duas leituras da configuração | O controlador impede a ativação da fila e do NAPI. Confirmar a parada antes de liberar qualquer memória. |

Nas três etapas, registrar separadamente a situação dos anéis comuns, a interrupção de gerenciamento, a máscara, a admissão e a atividade. O leitor de interrupção deve preservar eventos pendentes. Uma interrupção simultânea da LAN precisa ser atendida somente pelo caminho da LAN.

### Publicação do segundo anel RX

O [adaptador de publicação](openwrt/gpon/rtl9607c_rx_ring.h) usa os quatro deslocamentos do segundo anel presentes no cabeçalho do GMAC. O código depende de uma revisão que tenha dois campos contíguos para a quantidade de descritores menos um. A codificação física desses campos continua em aberto. A validação em QEMU usa [máscaras fictícias](openwrt/gpon/vm/guest_rx_ring.h).

1. Identifique a revisão e a reserva exclusiva do segundo anel. Confira tamanho, limite da CPU, deslocamento atual do descritor, limiar e formato do buffer em fontes independentes do pedido de configuração.
2. Confirme que a fila está fechada, o motor ocioso, a IRQ mascarada, o cursor zerado e o NAPI retirado. O teste rejeita uma interrupção pendente sem dar baixa nela.
3. Confira a ordem das escritas e das leituras de retorno. O adaptador conserva os bits vizinhos ao alterar as duas contagens. Ele relê as duas antes de publicar a base e depois da publicação. O limiar é somente de leitura.
4. Quando a fila estiver fechada, recuse um cursor que tenha avançado em qualquer das duas leituras seguintes. Em serviço, o cursor pode avançar. As contagens, a base e o formato precisam continuar iguais aos da alocação.
5. Em caso de erro, considere que uma escrita pode ter chegado ao dispositivo. Conserve a memória até a confirmação de parada. No teste virtual, use `--gmac` com um novo arquivo de saída para preservar as contagens sem guardar endereços de DMA.

### GPON-17 · Retorno independente de RX2

O [leitor do GMAC](openwrt/gpon/rtl9607c_rx_ring.h) aceita duas fontes alternativas. A placa pode fornecer as funções `engine` e `shape` ou o perfil de leitura `uf_rx_feedback` com ambas as funções e `ctx` vazios. A imagem passiva não seleciona um perfil. Os valores do [convidado](openwrt/gpon/vm/guest_rx_ring.h) são exclusivos da simulação.

| Informação a confirmar na revisão | Condição para usar o leitor por registradores |
| --- | --- |
| Origem das duas leituras | Duas palavras distintas de 32 bits no mesmo GMAC, alinhadas, sem cache e sem efeito colateral. Cada uma precisa de um bit próprio que indique amostra válida em nível alto. |
| Admissão e ociosidade | Dois bits independentes na mesma amostra de estado. Documentar a polaridade de cada um. O bit de comando de RX2 não comprova o fim dos acessos à memória. |
| Formato aplicado | Campos contíguos e separados para o passo de cada buffer e o deslocamento inicial, em bytes. Comparar com a memória reservada pelo GMAC. |
| Retirada da reserva | Conferir a fila fechada e o motor ocioso antes e depois de sincronizar a IRQ. Manter a memória e o vínculo se uma leitura falhar. |

O perfil `UF_RX_FEEDBACK_PACKED_BYTES` exige confirmação de todas essas condições. O adaptador usa a cópia verificada durante a reserva e devolve o ponteiro do anel original ao liberar o vínculo. Conserve o anel original, a fonte de interrupção e a estrutura de controle até a liberação. O resumo `rxfeedback` do QEMU separa leituras de estado, leituras de formato, amostras com admissão aberta e amostras com motor ocupado. Uma amostra pode apresentar os dois estados ao mesmo tempo.

### Admissão do segundo anel e isolamento da LAN

O [adaptador de admissão](openwrt/gpon/rtl9607c_rx_gate.h) compara as oito prioridades de recepção e confere se apenas as prioridades reservadas usam o seletor do segundo anel. O [modelo do convidado](openwrt/gpon/vm/guest_rx_gate.h) usa prioridades e um seletor fictícios. Antes de considerar a integração na placa, verifique os pontos abaixo.

- Confronte a classificação do switch com a rota de cada prioridade. Confirme que a LAN e os demais serviços não podem receber a prioridade reservada para a gerência.
- Confirme a polaridade de RX2, a preservação dos demais bits durante uma escrita mascarada e a indicação independente de admissão. O adaptador exige que o modo de múltiplos anéis esteja configurado. Ele apenas lê o mapa de prioridades.
- Após a confirmação de `Configure_Port-ID`, compare a base, as contagens, o cursor, o formato e o limiar antes e depois de conferir os descritores. A sessão deve ser a mesma, com o cursor na origem e o NAPI desarmado. Confirme que o motor permaneceu parado entre as duas leituras. A primeira interrupção ainda deve estar mascarada ao abrir RX2. Em falha de abertura, confira o pedido de fechamento e a resposta física. Uma resposta inconclusiva bloqueia a reabertura.
- Registre em separado o fechamento da admissão e o fim das transferências de DMA. No convidado, nove testes começam com um fluxo já aberto. A diferença entre fechamentos e aberturas comandadas deve corresponder a esses nove fluxos.

### Interrupções simultâneas e parada do DMA

O [adaptador opcional de IRQ](openwrt/gpon/rtl9607c_rx_irq.h) é compilado à parte. O [GMAC virtual](openwrt/gpon/vm/guest_rx_irq.h) usa posições diferentes para habilitar a fila e confirmar o evento. Os números usados no convidado são fictícios. Antes de associar o adaptador à placa, registre a revisão, a fila reservada, o proprietário de cada bit e a origem das indicações de admissão e fim dos acessos à memória.

| Verificação | Condição para prosseguir | Motivo para manter a fila fechada |
| --- | --- | --- |
| Associação | Mapa de 32 bits sem cache, acesso sem espera, interrupção mascarada nas duas leituras e sem evento próprio pendente entre elas | Bit compartilhado, polaridade desconhecida ou leitura que limpa a causa |
| Evento simultâneo | O gerenciamento confirma apenas seu bit depois de verificar a máscara. A LAN atende o próprio evento. | A confirmação interfere na LAN ou apaga um novo evento |
| Parada | Com NAPI removido, máscara aplicada, admissão fechada e DMA ocioso antes e depois de `synchronize_irq` | Uma leitura falha, falta um campo ou a fila volta a ficar ativa. Conservar o vínculo, os descritores e os buffers. |

O [teste em C](openwrt/gpon/test_rx_irq.c) percorre as cinco posições de habilitação e as 32 posições de evento com 32 combinações dos demais bits. No QEMU, confira as linhas `rxirq` e `rxfence` no encerramento. A primeira registra as transições de máscara e as confirmações simultâneas. A segunda exige seis retenções de memória após falhas na segunda leitura. Essas verificações deixam em aberto a correspondência dos bits e o instante físico em que o DMA termina.

### Vínculo do segundo anel ao GMAC

O [adaptador RX2](openwrt/gpon/rtl9607c_rx2.c) foi compilado à parte. O [ensaio virtual](openwrt/gpon/vm/guest_rx2.h) usa um dispositivo de plataforma fictício com uma interrupção do Linux. Os valores do convidado não identificam a rota da placa.

1. Documente a reserva do classificador, das prioridades, da fila e da causa de interrupção. Identifique o dispositivo que mantém a memória DMA e quais sinais comprovam o formato aplicado, a admissão e o fim das transferências.
2. Na integração do driver, com RTNL adquirido e a interface ativa, prepare a memória antes de associar o controlador. O adaptador consulta o recurso de IRQ de índice zero e o mapa de 32 bits no dispositivo do GMAC. Confirme que essa IRQ pertence ao driver e permanece registrada durante toda a reserva.
3. Associe o [cliente de estado](openwrt/gpon/rtl8290_status.c) e o RX2 ao mesmo controlador. A estrutura `uf_rx2_service` recebe o SID, a posição do T-CONT, o motivo de recepção, os prazos e a função de controle das duas direções. Os valores do convidado servem apenas para simulação.
4. Para cada associação, deixe `management` vazio. Use `uf_rx2_attach_queues` para o agendador integrado ou `uf_rx2_attach` para o externo. A função prepara as sete operações do RX2 e verifica os anéis compartilhados, a memória, a admissão, a máscara e os eventos pendentes antes de chamar `uf_status_attach`. O agendador do chamador permanece inalterado.
5. Confira a abertura durante a configuração do OMCC em O5, com a revisão e a geração atuais e os dados ainda suspensos. O adaptador abre RX com a interrupção mascarada e confere a reserva antes e depois de habilitar TX. O controle de TX precisa atuar apenas sobre o canal de gerenciamento. A LAN pode ter descritores na mesma fila física.
6. Remova o controlador antes de desfazer o vínculo e antes de parar o GMAC. Se a IRQ desaparecer, o motor continuar ativo ou um evento ficar pendente, conserve a memória e a reserva. Só aceite outro controlador depois de confirmar a liberação.

### GPON-17 e GPON-18 · Admissão de TX no canal de gerenciamento

O [controle do SID](openwrt/gpon/rtl9607c_qmap.h) é opcional e fica fora da imagem passiva. Antes de usá-lo, a documentação da revisão e uma medição independente precisam confirmar a função de `PON_SIDVALID`, o efeito da escrita mascarada nos outros fluxos, o seletor, o vínculo da fila ao T-CONT e os sinais de admissão e de fim do DMA. Os números do convidado são fictícios.

1. Escolha uma única fonte de comando em `uf_rx2_service`. Use `tx.set` da placa ou forneça `upstream` com a política `UF_OMCC_SID_EXCLUSIVE`, o mesmo mapa do controlador, SID, posição do T-CONT e fila local. Escolha também uma única fonte de leitura independente de admissão e ociosidade, a função `tx.sense` ou o [perfil de TX por SID](openwrt/gpon/rtl9607c_tx_feedback.h) em `tx_feedback`.
2. Reserve a rota até a liberação do RX2. Confira as oito posições do grupo, os bits dos vizinhos e o seletor da fila antes e depois da abertura. O agendador integrado rejeita uma rota de dados que ocupe a mesma fila física. Um agendador externo precisa garantir essa exclusão.
3. Em caso de retirada da concessão, confira se o fechamento atingiu o SID reservado originalmente. Conserve a reserva enquanto a admissão ou o fim dos acessos à memória estiverem incertos. A releitura do registrador sozinha não autoriza a devolução dos buffers.
4. No QEMU, compare `sidgate` com `omcctx`. Uma abertura sem efeito no motor foi provocada de propósito. Nos dados, a soma dos comandos com o SID de gerenciamento ligado e desligado deve corresponder às aberturas e aos fechamentos efetivos mais o comando descartado pelo simulador.

Use `UF_TX_FEEDBACK_TAGGED` apenas se a revisão fornecer uma palavra de 32 bits sem cache e sem efeitos de leitura no mesmo mapa do GMAC. Ela deve ter um bit de validade ativo em nível alto, campos separados de admissão e de ociosidade e sete bits consecutivos para o SID. O SID precisa continuar legível após o fechamento. Indique em `inverted` apenas os sinais de admissão e ociosidade ativos em nível baixo. Exclua os registradores de controle e os dois endereços de retorno do RX2. O endereço usado no QEMU pertence ao simulador.

Na preparação, confirme que o SID coincide com o da reserva, a admissão está fechada e o motor está ocioso. Na liberação, confira a leitura antes e depois da sincronização da IRQ. Se o SID mudar, a leitura falhar ou faltar validade, mantenha a memória reservada. O [registro GMAC v7](openwrt/GMAC-TX-21d1b9a1.txt) permite comparar as amostras de `txfeedback` com os ciclos confirmados em `omcctx`. Para reproduzir o ensaio, mantenha juntos o cabeçalho e o console de uma mesma execução.

### GPON-17 · Reabertura da IRQ e memória do RX2

A [variante do GMAC](openwrt/gpon/gmac-owner.patch) é aplicada a uma segunda cópia do driver e compilada para MIPS fora da imagem passiva. O [registro da IRQ](openwrt/gpon/rtl9607c_gmac_irq.h) só é publicado depois que o driver obtém a interrupção. A desconexão automática ocorre em `NETDEV_GOING_DOWN`. Se a reserva ainda existir em `ndo_stop`, o driver tenta liberar o RX2 com a IRQ original registrada. Só depois invalida o registro sob a trava do atendimento da fila e para o hardware.

Compare o estado da reserva antes e depois da parada. Se houver transmissão pendente, vínculo ativo, dados residuais ou dúvida sobre a IRQ, preserve a reserva e seus objetos. O desligamento do GMAC prossegue mesmo nessa situação. A reabertura não dá ao novo atendente permissão para liberar uma reserva antiga. Depois de uma liberação confirmada, confira se a nova reserva usa a mesma memória do GMAC com a nova sequência de IRQ. Verifique separadamente o bloqueio de partida após falha de alimentação e a retirada do cliente de estado.

Na simulação, o primeiro registro tem sequência 1. A parada avança para 2 e a reabertura para 3. O número de IRQ e a estrutura da IRQ do Linux permanecem iguais. O adaptador recusa o atendente de outro dispositivo e os pedidos da reserva anterior. Ao esgotar a sequência de 32 bits, a mesma instância do GMAC deixa de aceitar novas reservas RX2. Esse contador é independente da sessão GPON e da geração do serviço.

No [registro GMAC v8](openwrt/GMAC-PARADA-21d1b9a1.txt), leia `irqowner` como a contagem até a primeira parada da interface com a reserva do RX2. A terceira solicitação ocorre na retomada. O campo `released` de `irqstop` inclui também a liberação anterior à primeira troca de atendente. Por isso o total de três liberações corresponde a duas paradas de interface e uma liberação inicial. A sequência 6 indica que o registro 5 já foi revogado.

Após as observações de repouso, a associação inicial, a ligação ao controlador e a liberação verificam também os campos do anel e as duas áreas coerentes de memória. Na liberação, o controlador ainda precisa confirmar a parada e sincronizar a IRQ. Se houver um byte residual, a operação falha sem limpar os dados. A [verificação no PC e no MIPS](openwrt/gpon/test_omcc_ring.c) cobre separadamente cada byte da menor configuração aceita.

O [registro da alocação](openwrt/gpon/rtl9607c_gmac_rx.h) começa quando o GMAC recebe a memória coerente. A chamada `uf_rx2_acquire` recebe a quantidade de posições, o tamanho de cada uma, o deslocamento e a capacidade de OMCI estendido. O GMAC fornece os endereços. Se a segunda conferência dos anéis falhar, o GMAC mantém a memória e o controlador fica sem reserva. A próxima tentativa deve usar a mesma configuração. O teste verifica trocas de ponteiros e endereços antes da primeira reserva e depois da reabertura da IRQ.

Na exportação `--gmac`, a versão 5 inclui a linha `irqowner`. No console, `rxclean=v1` separa as recusas na reserva, na associação e na liberação. A versão `rxclean=v2` acrescenta falhas de preparo inicial, substituições da memória, reutilizações confirmadas e chamadas do agendador com registro de IRQ anterior. Preserve o cabeçalho de `--capture` e o console da mesma rodada. O reprocessamento confere a versão declarada antes de gravar os arquivos. A latência, a continuidade da IRQ e o fim dos acessos ao barramento físico ainda dependem da placa.

Na revisão física, identifique a origem dos sinais usados por `tx.sense` ou `tx_feedback` e o efeito da fonte de comando escolhida no [controle de transmissão](openwrt/gpon/rtl9607c_omcc_gate.h). Registre a admissão real e o fim dos acessos do motor de gerenciamento em separado. Confira os dois sinais durante tráfego simultâneo da LAN. Uma leitura do comando gravado não confirma a parada.

Na rotina de parada da via, confirme o bloqueio independente do transceptor e chame `uf_rx2_halt`. Mantenha a retirada da alimentação mesmo se a confirmação falhar. Se o fechamento de TX for incerto, preserve a reserva e os mapeamentos. Uma nova chamada só observa TX até obter duas leituras consecutivas de admissão fechada e motor ocioso. O GMAC continua responsável por devolver os descritores pendentes. O [teste em memória](openwrt/gpon/test_omcc_gate.c) reproduz a espera e as falhas de leitura e escrita.

Se uma interrupção de gerenciamento chegar após uma falha, apenas o controlador ainda associado à sessão encerrada pode usar `uf_rx2_retire_irq`, antes da remoção. A função exige a época completa de 64 bits, o NAPI desativado, a admissão fechada, a máscara aplicada, duas leituras de repouso em torno da sincronização da IRQ e descritores já liberados. Sem evento próprio, a função retorna `-EAGAIN` e não escreve. Uma tentativa de confirmação impede nova escrita na mesma época, inclusive se a resposta se perder. Em caso de dúvida, preserve a reserva. A associação de uma nova sessão recusa eventos pendentes.

No PC e no MIPS emulado, o [teste de interrupção tardia](openwrt/gpon/test_rx_retire.h) usa o código do adaptador com o barramento em memória. No QEMU, a linha `rxops` identifica as recusas de configuração, operações de outro controlador e chamadas após a liberação. Também separa as tentativas de associação conjunta, os eventos tardios e a preservação da LAN. O teste não determina a posição física dos bits de evento.

### Quem controla cada recurso

Na placa, `rx_state` deve ler os três indicadores da fonte dedicada de forma independente do comando, sob o bloqueio do GMAC e sem espera. A leitura não pode limpar eventos. Identifique na documentação da revisão qual indicação comprova que o motor concluiu os acessos à memória. A ausência de interrupção por si só não comprova essa condição.

| Momento | Admissão RX | Interrupção de gerenciamento | Motor |
| --- | --- | --- | --- |
| Antes de armar e nas duas verificações do ACK | Fechada | Mascarada | Ocioso |
| Logo após a abertura, antes da primeira consulta | Aberta | Mascarada | Ocioso ou ocupado |
| Durante o processamento ou a espera por espaço | Aberta | Mascarada | Ocioso ou ocupado |
| Após rearmar a interrupção | Aberta | Habilitada | Ocioso ou ocupado |
| Antes da devolução de memória | Fechada | Mascarada | Ocioso e com parada confirmada |

| Recurso | Operação disponível | Critério para integrar na placa |
| --- | --- | --- |
| Anéis comuns do GMAC | `read_ring` compara duas vezes o estado de oito registradores. `uf-gpon gmac` resume o resultado. | Confrontar `matched` com a entrega do cobre. Uma base divergente ou formato alterado impede o uso pela PON. |
| RX dedicado de gerenciamento | `gate` controla a admissão. `rx_publish` publica o anel inativo. `rx_readback` compara base, quantidade, passo e deslocamento em duas passagens antes de processar cada pedido e de transmitir a resposta. | O proprietário físico precisa demonstrar ausência de consumo até a confirmação de `Configure_Port-ID`. A leitura dos anéis comuns não mede isso. |
| Interrupção do GMAC e NAPI | `rx_pending`, `rx_mask`, `rx_ack` e `rx_state` pertencem à fonte dedicada, sem espera dentro do bloqueio de IRQ. | Uma conclusão deve ser consumida uma vez. Incluir fila cheia, evento durante a reativação, IRQ ausente e evento simultâneo do cobre. |
| Parada | O driver confere a memória e seu proprietário antes e depois de `rx_fenced`. Exige que o NAPI esteja desvinculado e que `rx_state` indique acesso fechado, IRQ mascarada e DMA ocioso. | Sem confirmação, reter associação e buffers. Verificar prazos de RX, TX e dados separadamente. |
| Agendador e tabelas | `map_path`, `reserve`, `read_queues`, `read_encryption`, `publish`, `quiesce` e `release` associam caminho, filas e geração do serviço. | Traduzir o perfil real para T-CONT, Alloc-ID, GEM, SID de cada sentido e filas. Medir no hardware o estado do serviço antes e depois da publicação. |

O controlador cruza o T-CONT e o GEM CTP do caminho OMCI com as duas filas, os dois descritores, os SIDs e a concessão inteira de VLANs. A posição física e o tipo de tráfego são resultados da seleção. Uma oferta nova que mistura rotas não altera o serviço vigente. A [conferência de filas](openwrt/queue_routes.py) compara o [registro fictício](openwrt/gpon/exemplo-filas.json) com os arquivos de OLT e ONU. Os formatos `v2` e `v3` selecionam a rota pela oferta e pelo vínculo. O `v3` também exige que `read_queues` informe a atividade dos dois motores. Confira `drenagem_conferida` no resultado. Uma fila fechada pode ter trabalho em curso. No hardware faltam a tabela autorizada e a leitura independente de cada recurso.

O [adaptador do agendador](openwrt/gpon/rtl9607c_qmap.h) exige uma correspondência explícita entre a rota autorizada e os dois seletores físicos. Para avaliar uma revisão, documente o dispositivo inferior, o mapa de registradores, a propriedade exclusiva dos SIDs, os valores de repouso de cada seletor e o efeito de `PON_SIDVALID`. Confira em qual dos oito T-CONT do grupo a fila de subida aparece. Uma fila ausente, duplicada ou atribuída a outro T-CONT impede a reserva. A fila física 127 fica fora deste perfil.

Para usar o [agendador integrado](openwrt/gpon/rtl9607c_rx2.c), preencha as rotas de `uf_scheduler` e os pares de `uf_rx2_profile` na mesma ordem. Deixe livres os campos de reserva, publicação, parada, devolução e leitura das filas e do GEM. Confira se rotas que compartilham um seletor usam o mesmo valor de repouso. Se dois T-CONT do mesmo grupo reivindicarem a mesma fila de subida, corrija o perfil antes da associação.

A placa precisa fornecer cinco operações. `claim` reserva o caminho fechado, `receive` controla a admissão de descida, `gem` mede o estado do serviço e `drop` devolve a reserva. Para a quinta operação, escolha `observe` com a leitura completa ou `stage` com a identificação independente da reserva e o [leitor dos motores de dados](openwrt/gpon/rtl9607c_data_feedback.h). Só use `-EAGAIN` em `claim` quando a disputa não tiver provocado nenhum efeito. Uma devolução inconclusiva bloqueia o controlador. No QEMU, compare `queueowner=v1` no console com o total de operações em `qmap=v1`. Uma interrupção antes da primeira escrita devolve a reserva sem restaurar seletores.

Ao usar `data_feedback`, deixe `observe` vazio e confirme se existe uma palavra de 32 bits no mapa do GMAC que conserve os dois SIDs de sete bits mesmo após o fechamento. Ela precisa fornecer uma indicação de validade ativa em nível alto e dois sinais separados de admissão e ociosidade em cada sentido. A leitura deve ser atômica, sem cache nem efeitos colaterais, em endereço distinto dos retornos de RX2 e de TX do OMCC. O endereço e as máscaras do [simulador](openwrt/gpon/vm/guest_data_feedback.h) são fictícios.

Para qualificar a opção `UF_DATA_FEEDBACK_DUPLEX`, meça o intervalo desde a primeira leitura de `stage` até a confirmação da rota depois da consulta ao GMAC. A sessão, a revisão, a geração, os SIDs e os demais campos da rota devem coincidir. A reserva precisa continuar legível até a devolução dos seletores. Mantenha o RX2 e a IRQ do GMAC registrados nesse período. Se a revisão não oferecer essa leitura, use uma implementação independente de `observe`.

A indicação de admissão de descida e os dois sinais de fim de atividade precisam vir da placa. O [convidado](openwrt/gpon/vm/guest_qmap.h) usa sinais simulados. Verifique a devolução dos seletores na ordem inversa da reserva, inclusive após erro entre as aberturas de RX e TX. Use `--scheduler` para separar os totais dessa simulação dos arquivos de tráfego e de filas.

Mantenha `drain.poll_us` e `drain.timeout_us` em zero até obter medições do último acesso DMA nos dois sentidos. Esse perfil exige repouso imediato. Para avaliar uma espera, contabilize os comandos de fechamento, as leituras do switch e duas confirmações espaçadas dentro do prazo. Uma indicação de atividade entre as confirmações reinicia a contagem sem renovar o prazo. Confira que o tempo restante cabe na janela de supervisão ou que a via já está desligada. Um erro de consulta, inclusive `-EBUSY`, bloqueia a reutilização da reserva.

O [ensaio em QEMU](openwrt/gpon/vm/guest_data_feedback.h) usa intervalo de 1 ms e prazo de 5 s exclusivos da simulação. No registro `queues=v4`, compare os ciclos de `queuedrain=v1` com os de `datafeedback=v2`. Cada ciclo tem uma leitura inicial e uma a mais por intervalo. Separe os retornos à atividade das duas leituras finais de repouso por ciclo. Preserve os registros anteriores com a versão original.

Para comparar os três arquivos locais, execute na raiz do repositório.

```sh
python3 -B openwrt/gpon/queue_profile.py \
  --perfil openwrt/gpon/vm/queue-profile.json \
  --filas openwrt/gpon/exemplo-filas.json \
  --onu openwrt/gpon/exemplo-onu.txt
```

O [comparador](openwrt/gpon/queue_profile.py) confere o CRC da imagem de RAM local, o vínculo e o ciclo completo das filas. A opção `--crc32` permite informar o CRC de referência de outra captura. O [perfil fictício](openwrt/gpon/vm/queue-profile.json) contém a tabela inteira de rotas na mesma ordem do arquivo de filas, inclusive os campos de VLAN e tráfego. Cada rota acrescenta quatro números.

| Campo | Significado |
| --- | --- |
| `local_us` | Fila de subida de 0 a 31 dentro do grupo de oito T-CONT. O grupo começa em 0, 32, 64 ou 96. |
| `seletor_ds` | Seletor de descida de 0 a 3 |
| `repouso_us` | Valor anterior do seletor de subida de 0 a 127 |
| `repouso_ds` | Valor anterior do seletor de descida de 0 a 3 |

No exemplo, a rota 2 está ativa na geração 9. As três filas de subida calculadas são 75, 75 e 93. O comparador rejeita uma rota ausente ou trocada, a fila ativa 127, conflitos entre T-CONT e valores de repouso incompatíveis. Um resultado positivo confirma a coerência dos arquivos. A propriedade dos fluxos e a resposta dos registradores dependem de observação na placa.

| Momento | Resultado esperado de `read_queues` |
| --- | --- |
| Após reservar, antes da primeira operação na CAM | Geração, filas e fluxos corretos, RX e TX fechados e ociosos |
| Após programar as tabelas e associar o GMAC | Mesma rota, ainda fechada e ociosa |
| Após reler a CAM, os fluxos, a política de VLAN e os anéis, antes de publicar | Mesma rota, com os dois sentidos fechados e ociosos. Conferir novamente a atribuição e o estado do GEM. Diante de uma divergência, interromper antes de chamar `publish`. |
| Após publicar e nas verificações seguintes | Rota em uso com os dois sentidos abertos. Cada motor pode estar ocioso ou ocupado. |
| Após a parada, antes da remoção das tabelas | Mesma geração retirada, ambos os sentidos fechados e ociosos e reserva mantida até a liberação |

O [controle de VLAN](openwrt/gpon/vlan.patch) mantém a propriedade da LAN com o DSA. O modelo requer filtragem, porta 5 com PVID 0 e preservação de etiquetas nas portas 5 e 9. Uma concessão contém até 17 IDs distintos e ordenados de 1 a 4083. Tráfego sem etiqueta e VID 0 precisam de autorização explícita. Testar os extremos 1 e 4083, os reservados 4084–4094, duplicidade, etiquetas empilhadas, alteração de uma VLAN da LAN e retirada durante erro de barramento. Conferir a tabela completa antes da partida, após reset e na retirada. A criação da interface no LuCI não concede tráfego.

## GPON-19 a 24 · OLT, instrumentação e serviço

A bancada ainda precisa informar fabricante, modelo, versão, porta de teste, perfil, método de autorização, formatos OMCI, inventário, VLAN ou serviço nativo e objetivo de tráfego. Registrar somente características técnicas. Não guardar identificadores de assinante, credenciais ou segredos. Para cada instrumento, registrar faixa, unidade, incerteza, referência de calibração e capacidade de captar rajadas. A montagem prevista é uma OLT de teste isolada, caminho óptico instrumentado com atenuação documentada e ONU em teste. O técnico responsável define limites, condições de interrupção e retorno antes da etapa óptica.

### GPON-19 · Conferir o perfil da OLT, a oferta e a medição

O [verificador](openwrt/gpon/olt_profile.py) lê arquivos locais e confere a imagem de RAM do projeto. Use a árvore de desenvolvimento com a imagem local disponível. A ferramenta não se comunica com a OLT ou a ONU. Não altera tabelas do switch nem habilita a fibra.

Guarde uma cópia da [ficha vazia](openwrt/gpon/perfil-olt.json) fora do repositório. Mantenha o modelo público sem dados da bancada. A [ficha de exemplo](openwrt/gpon/exemplo-perfil-olt.json) é fictícia e usa o [agendador virtual](openwrt/gpon/vm/queue-profile.json). Os valores dela não servem para programar a placa.

| Grupo | Como preencher |
| --- | --- |
| Origem e versão | Conserve `formato`. Use `simulacao` ou `bancada` em `origem` e o CRC32 de oito dígitos hexadecimais minúsculos da RAM em estudo. |
| `olt` | Registre fabricante, modelo e versão. Use referências locais para a porta e o perfil. Omita dados de assinantes. |
| `registro` | Indique `somente_sn`, `sn_com_senha` ou `outro`. Declare separadamente se o escopo foi confirmado, se a ONU tem cadastro próprio e se haverá leitura da OLT. Não inclua números de série, senhas ou chaves. A ficha não comprova a autorização. |
| `atribuicoes` | Use inteiros para valores fixos e `dinamico` para atribuições negociadas. Em `alloc_id`, `onu_id` exige o mesmo valor do ONU-ID e a posição do OMCC. Tanto `dinamico` quanto um inteiro de 256 a 4095 exigem atribuição explícita em outra posição. |
| `servico` | Informe instâncias OMCI, filas, descritores, SIDs, criptografia esperada, tráfego sem etiqueta e VLANs em ordem crescente, sem repetições. Use `ausente` quando GAL, IW ou inventário estiverem comprovadamente ausentes. Confira separadamente o formato da última alteração do serviço e os formatos que o inventário suporta. |
| `acesso` | Use `dhcpv4`, `estatico`, `pppoe` ou `outro`. A VLAN 0 representa o serviço sem etiqueta. A comparação com tráfego do QEMU cobre DHCPv4 na VLAN 600. |
| `metas` | Declare a MTU IPv4 em bytes, as taxas mínimas TCP em kbit/s, a perda máxima de ecos UDP em partes por milhão e o limite do percentil 95 do RTT em microssegundos. Defina os limites com o responsável pelo serviço. |

Deixe `null` em cada informação desconhecida. `false` expressa uma negativa explícita e `0` pode ser um valor de serviço válido. O verificador rejeita campos extras ou repetidos. Os rótulos privados da OLT ficam fora da saída. A indicação `autenticacao_adicional` traduz apenas o método declarado. Um método diferente dos dois previstos mantém GPON-22 em aberto.

Execute os exemplos a partir da raiz do projeto. A primeira chamada deve listar 37 pendências e terminar com código 1. A segunda faz a comparação completa do exemplo com as exportações locais.

```sh
cd openwrt/gpon
python3 -B olt_profile.py --perfil perfil-olt.json

python3 -B olt_profile.py --perfil exemplo-perfil-olt.json \
  --omci exemplo-perfil-omci.json --agendador vm/queue-profile.json \
  --olt exemplo-olt.json --onu exemplo-onu.txt --filas exemplo-filas.json \
  --wan exemplo-wan.txt --trafego exemplo-trafego.json \
  --serie-qemu ../QEMU-21d1b9a1.zip
```

A saída informa até onde a conferência avançou.

1. `ficha` lista as pendências em `ausentes` e os conflitos em `divergencias`. O preenchimento completo permite a análise dos outros arquivos.
2. `planejamento` usa `--omci` e `--agendador` juntos. A sequência precisa conservar o caminho após o último reset. A máscara de um Set não revela o valor programado nem se houve alteração. Uma leitura parcial da MIB aparece com o total disponível e o número de linhas lidas.
3. `captura` acrescenta `--olt`, `--onu` e `--filas`. Compare o serviço observado em O5 com o perfil e veja se a rota selecionada coincide com a prevista. Quando aplicável, junte `--wan` com a leitura v2 da VLAN 600 na mesma geração.
4. `trafego_virtual` exige também a WAN e o par `--trafego` e `--serie-qemu`. O verificador confere o ZIP de recuperações e a sessão, a revisão, a geração, a interface e os horários das três rodadas da primeira reserva. Avalia as metas apenas na rodada DHCPv4 correspondente. A tabela do [relatório](openwrt/RELATORIO-21d1b9a1.md) reproduz o exemplo. A sequência de planejamento e as mensagens OMCI que geraram a captura são evidências separadas.

Para reconstruir os dados a partir de um único console virtual, mantenha o arquivo no caminho original indicado no cabeçalho. As novas capturas incluem o tamanho e o SHA-256 dos bytes do console em `host.log`. Conserve as quebras de linha originais. A comparação detecta uma substituição acidental quando o cabeçalho permanece íntegro. Os pares antigos continuam sujeitos aos controles do formato de origem. Na segunda chamada, mantenha `--perfil`, `--omci`, `--agendador` e `--olt`. Substitua as demais opções por `--captura-qemu caminho/host.log caminho/console.log`. O programa exige a tabela do convidado, valida o encerramento da máquina virtual e reconstitui as exportações em memória. Esse é o único modo que produz `console_conferido=true`. Com arquivos avulsos, números de geração e horários compatíveis não bastam para demonstrar origem comum.

Para conferir as dez saídas já exportadas de uma captura com `gemwindow=v1`, execute o comando abaixo na raiz do projeto, ajustando os caminhos para uma única rodada. O `test_vm.py` retorna 0 na confirmação e 2 ao recusar a comparação. A opção `--verify-exports` só compara os arquivos indicados. Um arquivo ausente ou divergente interrompe a conferência e permanece como estava. Sem essa opção, a reprodução exige caminhos novos para gerar as saídas.

```sh
python3 -B openwrt/gpon/test_vm.py --replay work/minha-rodada/host.log work/minha-rodada/console.log \
    --verify-exports --traffic trafego.json --queues filas.json --recoveries retomadas.zip \
    --omci omci.csv --gmac gmac.txt --scheduler agendador.txt --endpoints pontas.txt \
    --descriptors descritores.json --signal sinal.json --gem gem.json
```

Nas capturas anteriores, omita as opções que não existiam na versão registrada em `host.log`. Uma captura sem `gemwindow=v1` continua apta às conferências originais.

Em `olt_profile.py`, o código 0 indica coerência no nível solicitado, 1 indica pendências ou divergências e 2 indica argumentos ou registros inválidos. A saída sempre mantém `ensaio_fisico=false`. A identificação real da OLT, o cadastro e a entrega do serviço continuam dependendo da bancada.

### GPON-20 · Revisar a documentação do medidor

A [ficha vazia](openwrt/gpon/instrumento.json) tem 29 campos a preencher. Em uma cópia local, use o mesmo rótulo para cada componente em todos os arquivos da rodada. Use referências curtas a documentos locais para o modelo, certificado, diagrama, critérios de interrupção e procedimento de retorno. O programa só verifica o preenchimento e as correspondências entre arquivos. A revisão dos documentos cabe ao responsável pela bancada.

A partir da raiz do projeto, use o primeiro comando para listar o que falta antes de ter leituras. Ele termina com código 1 enquanto houver campos em branco. O segundo confere uma ficha fictícia. O terceiro compara essa ficha aos quatro pares simulados.

```sh
cd openwrt/gpon
python3 -B optical_series.py --instrumento instrumento.json
python3 -B optical_series.py --instrumento exemplo-instrumento.json
python3 -B optical_series.py exemplo-serie-onu.json exemplo-serie-medidor.json \
  --sinal ../SINAL-21d1b9a1.json --instrumento exemplo-instrumento.json
```

- Informe as datas de início e fim da validade declarada e a data da medição como `AAAA-MM-DD`. A comparação inclui os dois dias extremos. Para revisão antecipada, use a data prevista e confira novamente com a data real. O relógio do PC não substitui a data da medição.
- Use identificadores locais de até 48 caracteres, começando por letra ou algarismo. Também são aceitos ponto, hífen e sublinhado. `calibracao` identifica a referência da ONU. `certificado` identifica a referência do instrumento. Deixe os dados desconhecidos como `null`.
- Registre a atenuação da montagem em dB e as limitações do medidor para cada sentido. A incerteza usada na série deve cobrir o mínimo documentado para a potência em dB e para o tempo em ns. Os valores de potência em dBm e as magnitudes em dB são textos decimais. Os tempos são inteiros.
- A margem da faixa usa o intervalo de potência completo, com incerteza. A menor janela garantida desconta a incerteza de tempo nas duas extremidades. A duração mínima da ficha é a exigida pelo instrumento naquele modo. Uma margem zero coincide com o limite declarado. Uma margem negativa mantém o resultado pendente.
- A conferência conjunta exige confirmação de isolamento e de capacidade de medir rajadas nos registros correspondentes. Se houver pendência, os resultados individuais permanecem disponíveis, mas o programa omite os máximos da série e as margens consolidadas. Sem `--instrumento`, a comparação original não avalia a ficha.

As margens descrevem apenas a compatibilidade com o medidor informado. A [ficha de exemplo](openwrt/gpon/exemplo-instrumento.json) não estabelece os limites da placa. A aprovação da montagem e do retorno continua em aberto.

### Como conferir a observação do GEM

O [leitor opcional](openwrt/gpon/rtl9607c_gem.h) precisa de uma indicação independente do motor de dados, com horário de cada coleta em nanossegundos de `CLOCK_BOOTTIME`. Falta identificar a fonte na revisão da placa, verificar quais campos estão disponíveis e medir o tempo de duas observações com a conferência das filas. O prazo de cinco segundos usado no QEMU serve apenas para a emulação. Uma operação travada ainda exige um limite no próprio barramento.

1. Compare a sessão, revisão, geração, ONU-ID, Alloc-ID, GEM e os dois SIDs com a reserva ativa. As filas e a concessão de VLANs precisam continuar válidas até a última leitura.
2. Confira os dois sentidos na fase fechada e repita durante o serviço. Os valores do decodificador de RX e do GEM de TX confirmam a associação. Somente a fonte independente pode indicar se o serviço está em modo claro ou ativo.
3. Correlacione o resultado com a leitura da OLT do mesmo intervalo. Se faltar uma indicação ou houver divergência, registre o motivo e mantenha o aceite pendente. Repita após reconfiguração e recuperação. Registre apenas o estado observado e os identificadores de laboratório necessários à comparação.

#### Série de serviço no mesmo boot

Para testar a conferência com [dados fictícios](openwrt/gpon/exemplo-serie-servico.json), execute na raiz do projeto.

```sh
python3 -B openwrt/gpon/olt_profile.py \
  --perfil openwrt/gpon/exemplo-perfil-olt.json \
  --agendador openwrt/gpon/vm/queue-profile.json \
  --serie-servico openwrt/gpon/exemplo-serie-servico.json
```

Os três registros do exemplo exercitam a concessão inicial, uma reconfiguração e um novo registro. Cada arquivo cobre um único boot. Para um ensaio futuro, use os planos sanitizados do laboratório e a tabela de rotas da revisão correspondente. O programa compara arquivos locais. O código 0 indica coerência entre os dados fornecidos, 1 indica pendência ou divergência e 2 indica entrada inválida.

| Campo | O que registrar |
| --- | --- |
| `origem`, `crc32` e `limite_ns` | Mantenha a mesma origem e imagem nos arquivos. O prazo exclusivo da amostragem vem do leitor qualificado. Os valores do exemplo são fictícios. |
| `olt` | Registre o serviço observado e o intervalo em que a OLT confirmou sua estabilidade. Converta as duas pontas para a escala de `CLOCK_BOOTTIME` da ONU e informe o erro máximo de alinhamento em `erro_ns`. Descontado esse erro de cada extremidade, o intervalo precisa cobrir a leitura inteira da ONU. |
| `onu` | Guarde a saída de `uf-gpon binding` imediatamente antes e depois da medição, com os instantes que delimitam a coleta. A geração e o serviço precisam permanecer iguais. |
| `motor` | Use a leitura independente de `uf_rx2_measure_gem` no formato `gemwindow=v1`. Os quatro instantes delimitam a operação e as duas confirmações. A linha também identifica a sessão, a revisão, a geração, o ONU-ID, o Alloc-ID, o GEM e os SIDs. Informe apenas o estado observado em `encrypted`. Se a fonte estiver indisponível, use `null`. |
| `evento` e `retirada` | Comece com `inicial` e `retirada` nula. Entre duas concessões, registre o instante de `binding=unavailable` após o intervalo anterior e antes do próximo, levando em conta o erro da OLT. A geração precisa avançar. Use `reconfiguracao` para nova revisão na mesma sessão e `novo_registro` para nova sessão. |

Se o plano de serviço mudar, forneça `--perfil-apos` com a segunda ficha. Ela passa a valer a partir da primeira reconfiguração. O verificador exige a mesma bancada, porta e método de registro. Separe em arquivos distintos as trocas de boot. A comparação depende da procedência dos registros e da sincronização informada. A imagem passiva ainda não dispõe da indicação física do motor.

Na máquina virtual, a opção `--gem` de [test_vm.py](openwrt/gpon/test_vm.py) grava as três medições do [agendador integrado](openwrt/GEM-21d1b9a1.json). A conferência com `python3 -B scripts/check_backlog.py --artefatos` relaciona cada uma ao [tráfego](openwrt/GEM-TRAFEGO-21d1b9a1.json) e às [recuperações](openwrt/GEM-RETOMADAS-21d1b9a1.zip) da mesma execução. Essa série com OLT simulada serve para verificar a ordem dos eventos no convidado.

Para verificar exclusivamente os três arquivos do motor virtual sem o console, use o comando abaixo. A saída informa a geração, a duração da leitura em nanossegundos e o estado observado para cada falha.

```sh
python3 -B openwrt/gpon/gem_history.py openwrt/GEM-21d1b9a1.json \
  --trafego openwrt/GEM-TRAFEGO-21d1b9a1.json \
  --serie-qemu openwrt/GEM-RETOMADAS-21d1b9a1.zip
```

### Transições previstas pela implementação

| Transição | Evento e relógio do [modelo de ativação](openwrt/gpon/onu_activation.c) | Correlação futura na OLT de teste |
| --- | --- | --- |
| O1 → O2 | Sincronismo com identidade disponível. Entrada com transmissão inibida. A supervisão do controlador já precisa estar válida. | Registrar sincronismo da ONU e início da janela de descoberta da OLT. |
| O2 → O3 | Recepção válida dos parâmetros de subida. Início de TO1. | Comparar o evento de descoberta e a resposta no intervalo previsto pelo perfil. |
| O3 → O4 | Atribuição de ONU-ID para a ONU de teste. O prazo restante de TO1 é preservado. | Comparar a atribuição e o início do ajuste de atraso. |
| O4 → O5 | `Ranging_Time` para a atribuição ativa. TO1 é encerrado. | Conferir o estado operacional dos dois lados. Registrar à parte autorização, OMCC, OMCI e serviço de dados. |
| O3/O4 → O2 | TO1 esgotado. No modelo o prazo é de 10.000.000 µs. | Atribuição anterior descartada. Uma resposta atrasada não pode reabrir serviço. |
| O5 → O6 | Perda de sincronismo na máquina de estados. TO2 vale 100.000 µs e uma repetição da perda não o renova. | Correlacionar alarme e interrupção do tráfego. O controlador pode encerrar a sessão por proteção antes da recuperação. |
| O6 → O1/O4/O5 | Expiração de TO2, POPUP global ou dirigido, respectivamente. O retorno a O4 inicia novo TO1. | Verificar qual caminho foi observado. A recuperação completa em QEMU usa nova sessão e novo provisionamento. |
| Desativação e O7 | A desativação válida remove a atribuição. O estado de parada exige evento aplicável para sair. | Distinguir encerramento administrativo de perda de sinal. Medir se as filas e a autorização antigas foram retiradas. |

Os prazos acima são constantes do protocolo no código. Os limites elétricos de partida, supervisão e DMA da placa continuam desconhecidos. Conferir origem monotônica do tempo e instantes de entrada, evento, confirmação e encerramento. Descartar eventos de outra sessão. A simulação não determina o método de registro da OLT.

O verificador `--perfil-omci` compara a estrutura do inventário e dos pedidos. Use `--sequencia-omci` com a [sequência de 42 pedidos](openwrt/gpon/exemplo-sequencia-omci.json) para revisar a ordem desde a MIB inicial. Uma linha por nova transação permite distinguir uma leitura parcial da lista completa. Registre separadamente o contador real da MIB e as repetições. Registrar formato, classe, instância, máscara e ordem, sem valores privados. O modelo atual cobre um GEM CTP bidirecional de dados. Qualquer topologia adicional exige separar o que falta implementar do que o perfil não utiliza. Para a verificação de serviço, comparar a observação independente do GEM com o estado da ONU na mesma geração. Um campo desconhecido permanece pendente.

### Conferir o inventário e as repetições do QEMU

A [matriz de OMCI](openwrt/OMCI-21d1b9a1.csv) registra a sessão virtual que começa depois da última retirada do serviço de dados. Para conferir o arquivo local, use o primeiro comando. O segundo compara uma matriz recém-gerada com o trecho de OMCI do console da mesma execução.

```sh
python3 -B openwrt/gpon/omci_history.py openwrt/OMCI-21d1b9a1.csv
python3 -B openwrt/gpon/omci_history.py omci.csv --console work/minha-rodada/console.log
```

Para gerar os arquivos do segundo comando, acrescente `--omci omci.csv --capture work/minha-rodada` ao [ensaio local](openwrt/README.md). Escolha destinos novos. O [verificador](openwrt/gpon/omci_history.py) exige uma sessão nova e independente da última concessão de dados. A matriz guarda apenas metadados da simulação. O cabeçalho e o console completos ficam no PC.

1. Confira as dez linhas básicas antes da configuração. Os pedidos 18 a 21 atribuem o T-CONT e criam o GEM CTP, o GAL e a interligação Ethernet.
2. Compare as leituras com as onze linhas estendidas após a configuração. O convidado compara internamente os atributos com os dados fictícios esperados. O CSV guarda apenas a quantidade de bytes.
3. Nos pedidos 38 a 42, confira as três exclusões, o reinício da MIB e a leitura do contador em zero. A revisão do caminho chega a 10 depois de oito mudanças.
4. A cada linha, RX e TX aumentam duas vezes. A resposta repetida deve ser idêntica e preservar o estado e o relógio da leitura. As colunas em microssegundos incluem o processamento da VM. Use o console da rodada para conferir os tempos exatos.

### Conferir os descritores do inventário no QEMU

O [registro de 168 descritores](openwrt/DESCRITORES-21d1b9a1.json) acompanha a sessão virtual 180. Para produzir outro registro, acrescente `--descriptors descritores.json` à execução de `test_vm.py` ou ao reprocessamento de um console com o bloco `omd=v1`. O arquivo de quatro exemplos do kit é de outra sessão. Use a opção abaixo isoladamente ao conferir o inventário.

```sh
python3 -B openwrt/offline.py --descritores-omci openwrt/DESCRITORES-21d1b9a1.json --json
```

Cada pedido da matriz tem quatro registros consecutivos. Os dois primeiros mostram a recepção do pedido e a transmissão da resposta. Os outros dois mostram a repetição. Compare a última posição de cada anel com o retorno à posição zero. O [decodificador](openwrt/gpon/descriptor_history.py) confere o comprimento dos quadros e as palavras de controle com a sequência prevista. A fila 4 e o comando de consulta vêm do plano de transmissão do driver. O ensaio ainda não determina a porta, os campos de controle ou o tratamento do FCS na revisão física.

O arquivo não demonstra a aceitação pela OLT nem a validade do inventário da placa. Para uma futura comparação de bancada, mantenha a origem e a versão separadas e descarte os valores privados de atributos.

### GPON-12, 15, 20 e 21 · Perda de sinal e recuperação

O [observador do convidado](openwrt/gpon/vm/guest_signal.h) usa as leituras já feitas pelo driver. Ele registra o alarme simulado, o reconhecimento da interrupção da PON com a LAN ainda pendente, os dois deltas, a inibição de TX, o corte, a parada e o pedido de reinício. Depois registra O2, O3, O4, O5 e o retorno do serviço. As cinco amostras de superquadro usam o instante da leitura no convidado. O pedido de reinício não mede o retorno da luz.

Para guardar outra execução, acrescente `--signal sinal.json --traffic trafego.json --recoveries recuperacoes.zip` à chamada de `test_vm.py` ou ao reprocessamento de um console que contenha `opttrace=v1`. Guarde os três arquivos da mesma execução. O [verificador](openwrt/gpon/signal_history.py) cruza as sessões e os horários com os dois arquivos associados e aceita `--console` para comparar também os eventos originais. O ZIP anterior `QEMU-21d1b9a1.zip` pertence a outra rodada.

```sh
python3 -B openwrt/gpon/signal_history.py openwrt/SINAL-21d1b9a1.json \
  --trafego openwrt/SINAL-TRAFEGO-21d1b9a1.json --serie-qemu openwrt/SINAL-RETOMADAS-21d1b9a1.zip
python3 -B openwrt/gpon/optical_series.py openwrt/gpon/exemplo-serie-onu.json \
  openwrt/gpon/exemplo-serie-medidor.json --sinal openwrt/SINAL-21d1b9a1.json
```

O segundo comando compara [leituras da ONU](openwrt/gpon/exemplo-serie-onu.json) com [janelas do instrumento](openwrt/gpon/exemplo-serie-medidor.json). As potências, a referência de retorno, as janelas e os limites são fictícios. Os tempos do QEMU só dão contexto a esse exemplo. Não use esses valores como especificação da placa.

- Identifique uma única rodada com rótulos locais sem dados pessoais. Registre revisão, transceptor, calibração, OLT, instrumento, ponto de medição e procedimento de retorno. A identificação por si só não atesta a qualificação da bancada.
- Nos dois arquivos, use o mesmo CRC, origem, ordem, fase e identificador crescente de rajada. São aceitos de 2 a 64 pares, com leituras antes e depois. Na retomada, sessão e geração avançam uma unidade. Para dados independentes, use `sinal_sha256` nulo e omita `--sinal`. Só uma simulação pode usar o registro do QEMU.
- Todos os instantes são monotônicos em ns. Some `deslocamento_ns` ao relógio do instrumento para expressá-lo na escala da ONU. A incerteza declarada deve cobrir também o erro desse ajuste na rodada. A leitura inteira, incluindo a incerteza, precisa caber na janela mais estreita garantida pelo instrumento. As janelas de um mesmo sentido não podem se sobrepor ou alcançar a interrupção.
- Registre potências em dBm e incertezas e tolerâncias em dB como texto decimal. O desvio absoluto mais a incerteza do instrumento deve caber na tolerância fornecida para cada sentido. O atraso de LOS usa o menor e o maior intervalo possíveis. Os limites de perda e de retorno são independentes.
- Use `null` para uma medição desconhecida. O comparador devolve código 0 quando os valores são coerentes, 1 com pendências e 2 se os arquivos forem inválidos ou incompatíveis. Mesmo com código 0, o programa não executa ensaio físico nem autoriza transmissão.

## GPON-25 a 29 · Rede e registro de resultados

Para revisar os dados já medidos no QEMU, use `python3 -B openwrt/offline.py --trafego openwrt/gpon/exemplo-trafego.json --serie-qemu openwrt/QEMU-21d1b9a1.zip`. O [guia de medições](openwrt/gpon/BANCADA.md#tráfego-e-recuperação-no-qemu) explica o que entra em cada intervalo. No ensaio físico, guarde a referência em cabo e os limites acordados por sentido em registro próprio. Nenhum tempo da máquina virtual constitui limite de aceite.

Para uma nova execução, use a [exportação do QEMU](openwrt/README.md) com `--endpoints pontas.txt --traffic trafego.json --recoveries retomadas.zip`. Confira o conjunto com `python3 -B scripts/check_backlog.py --pontas-qemu pontas.txt trafego.json retomadas.zip`. Os três arquivos precisam vir da mesma execução. A captura anterior do kit não tem o registro das pontas. O formato `v1` contém os contadores das interfaces. O `v2` também registra as rotas consultadas e as rotas alternativas recusadas. O `v3` cruza os contadores de recepção após a retomada com o ZIP e exige um descarte tardio em cada uma das quatro falhas. O `v4` do arquivo de interfaces inclui também as 12 trocas UDP pela LAN. A versão do arquivo de interfaces é independente da versão dos registros de recuperação no ZIP.

A comparação usa as diferenças dos contadores das interfaces de base durante cada rodada. Na subida, confira TX de `pon0`, RX de `ufwan0` e descritores concluídos. Na descida, confira TX de `ufwan0`, RX de `pon0` e quadros admitidos. Um erro ou descarte novo invalida a rodada. O total inclui tráfego de controle. Para vazão útil, consulte os bytes da aplicação e os tempos no JSON.

### GPON-25 · Separar carga TCP, retransmissões e controle

No formato `endpoints=v5`, o [coletor](openwrt/gpon/uf_tcp_stats.h) mede a mesma conexão de cada rodada nas duas pontas. Há três leituras de `TCP_INFO`, uma depois da abertura, uma após as transferências sequenciais e outra após o envio simultâneo. O coletor aguarda que os dois sockets estejam sem dados na fila de envio e sem segmentos por confirmar. As leituras precedem o fechamento da conexão.

Para consultar a rodada arquivada, execute na raiz do projeto.

```sh
python3 -B openwrt/gpon/tcp_history.py openwrt/TCP-PONTAS-21d1b9a1.txt \
  --trafego openwrt/TCP-TRAFEGO-21d1b9a1.json \
  --serie-qemu openwrt/TCP-RETOMADAS-21d1b9a1.zip --csv
```

A saída reproduz a [tabela de 44 medições](openwrt/TCP-MEDICOES-21d1b9a1.csv). Omita `--csv` para incluir a origem, o CRC32 e a indicação de simulação em JSON. Para uma captura nova, use o trio de arquivos do mesmo ensaio. Os formatos v1 a v4 continuam disponíveis com `--pontas-qemu` e não permitem reconstruir estes contadores.

| Colunas da tabela | Interpretação |
| --- | --- |
| Rodada, sessão, revisão, geração, interface e índice | Correlacione a conexão com o serviço. A leitura do vínculo antes e depois deve ser a mesma. |
| Início e fim da coleta | Intervalo em nanossegundos no relógio monotônico do convidado. Inclui a espera pelas confirmações. A segunda janela também contém testes UDP, que não entram nos contadores TCP. |
| Duração da carga e taxa útil | O tempo da aplicação cobre cada transferência sequencial ou a janela compartilhada de carga simultânea. O cálculo usa bytes úteis multiplicados por 8.000.000 e divididos pela duração em ns. A saída em kbit/s descarta a fração final. |
| Enviados, confirmados, recebidos e retransmitidos | Subtraia dos bytes enviados os retransmitidos. O resultado deve coincidir com os bytes úteis confirmados pelo emissor e recebidos no destino. |
| Segmentos | Os segmentos de dados incluem repetições. A diferença para o total indica os segmentos sem dados. A comparação exige o mesmo número de segmentos nas duas pontas e ausência de agregação. |

A comparação do DMA também reserva espaço para os datagramas de MTU, eco, envio simultâneo e DNS. A abertura da conexão, o ARP e outros quadros podem elevar esse total. Para a bancada, confirme separadamente a MTU, a segmentação, a agregação e o escopo dos contadores da placa antes de comparar com os tempos e as metas do enlace.

### GPON-26 · Aguardar a primeira autorização antes de pedir IPv4

Use a candidata em RAM no ambiente virtual, com a fibra desconectada. No LuCI, abra **Internet na ONU** antes da primeira autorização e escolha **Aguardar O5 e iniciar DHCP**. Na linha de comando, a opção equivalente é `uf-ipoe await auto`. Use a seleção automática somente se houver um serviço. Para uma entrega conhecida, substitua `auto` por `untagged` ou pelo número da VLAN confirmado pela operadora. As VLANs dos testes são fictícias.

1. Confira `ipoe=pending` em `/tmp/uf-ipoe/state`. Durante a espera, o cliente mantém a configuração de rede original e não envia DHCP. Para cancelar pelo painel, use **Parar DHCP e cancelar espera**.
2. Simule O5 e o provisionamento do serviço. O cliente aguarda a indicação de criptografia e duas leituras iguais com intervalo mínimo de um segundo. `uf-lease status` permite conferir a autorização, a proteção e as interfaces. Uma autorização ambígua no modo automático encerra a espera.
3. Confira a passagem para `mode=watch` e `phase=active`. Valide o caminho até o gateway, o DNS e o servidor de teste pela interface correta. Retire a autorização e confira a remoção do IPv4 antes de simular uma nova geração.

Os testes `bash scripts/test.sh --candidate --ipoe` e `python3 -B openwrt/gpon/test_vm.py --ipoe --native-tools` exercitam a espera com provedor virtual. O registro físico e o serviço da operadora continuam pendentes.

### GPON-26 · Conferência local de rotas IPv4

O [uf-route](openwrt/gpon/uf-route.c) é um executável MIPS separado, produzido em `work/uf-wifi-build/uf-route`. A imagem de RAM permanece inalterada. Os exemplos abaixo mostram as entradas do laboratório virtual. Os dois comandos correspondem a momentos diferentes da concessão.

```sh
uf-route active pon0.600 198.51.100.101 198.51.100.2 198.51.100.2 198.18.0.53
uf-route withdrawn 198.51.100.2 198.18.0.53
```

* No modo `active`, informe a interface, origem IPv4, par diretamente conectado, próximo salto do DNS e resolvedor. Use `-` no lugar do próximo salto se o resolvedor também estiver diretamente conectado. O nome deve ser `pon0` ou uma VLAN da PON.
* No modo `withdrawn`, o kernel precisa informar que não há rota nem para o par nem para o DNS. Uma rota pela administração, um erro de leitura e uma mudança durante a coleta impedem a confirmação. O código de saída é 0 para a condição confirmada, 1 para uma divergência ou leitura inconclusiva e 2 para argumentos inválidos.
* O [leitor](openwrt/gpon/uf_ipv4_route.h) pede ao kernel a saída IPv4 escolhida para cada destino, sem impor origem ou interface. Ele verifica os dois destinos em ordem direta e inversa, sem enviar pacotes de teste nem alterar rotas. A consulta cobre o perfil de tabela principal do ensaio. Redes com múltiplas tabelas, regras por aplicação, marcação ou túneis exigem análise do perfil real.
* Na bancada, correlacione os resultados com a geração, a concessão, o DNS recém-consultado e a interface em que chegou a resposta. Confira o isolamento da administração e do LuCI à parte. A consulta de rota por si só não comprova filtragem, retorno de tráfego ou acesso ao serviço.

### GPON-26 · Acesso HTTPS pela LAN virtual

Execute a partir da raiz. As três entradas precisam pertencer à mesma execução.

```sh
python3 -B scripts/check_backlog.py --pontas-qemu \
  openwrt/HTTPS-PONTAS-21d1b9a1.txt openwrt/HTTPS-TRAFEGO-21d1b9a1.json \
  openwrt/HTTPS-RETOMADAS-21d1b9a1.zip
```

O formato `endpoints=v6` conserva as rodadas TCP e exige a conferência de 120 quadros sintéticos no [filtro de gerenciamento](openwrt/gpon/rtl9607c_management.h). Na PON virtual, o filtro recusa IPv4 e ARP com origem ou destino na rede administrativa 192.168.58.0/24. Ele depende de uma sub-rede exclusiva. Não cobre IPv6, encapsulamentos nem a configuração física do switch. A [alteração](openwrt/gpon/onu-management.patch) é compilada para o módulo de teste e o objeto MIPS separado. A imagem passiva permanece sem essa alteração.

O [cliente](openwrt/gpon/vm/guest_https.h) consulta a página estática do LuCI pela LAN antes, durante e após cada uma das quatro interrupções. A VM usa um certificado temporário para `uf-wifi-ram` e uma conexão direta a 192.168.58.1. A conferência inclui a identidade pelo nome, o código HTTP 200 e o conteúdo do arquivo. Não há login, CGI nem resolução DNS do nome de teste. A primeira tentativa usando a identidade IPv4 falhou. O gerador MIPS da imagem produziu um campo de endereço com 16 bytes para o IPv4. Continua pendente corrigir e verificar o certificado por IP da imagem antes do aceite.

### GPON-26 · Diagnóstico da renovação DHCPv4 no QEMU

O [verificador](openwrt/gpon/test_vm.py) compara o cliente MIPS com o servidor simulado na concessão de 32 segundos. O registro esperado nas capturas com `sidgate=v2` começa em `Lease bound` e termina em `Lease deconfigured`. As outras concessões ficam fora desse intervalo.

* Na primeira renovação, confira o pedido direto, a nova concessão do mesmo endereço pelo mesmo servidor e `Lease renewed`. Se o cliente relatar perda antes disso, registre a quantidade de pedidos diretos e em difusão. Essa falha impede a aprovação do ensaio.
* Na segunda renovação, o servidor deixa de responder de propósito. Confira a sequência dos pedidos diretos e em difusão, a perda declarada pelo cliente e a retirada do endereço. A soma e a ordem devem coincidir com a observação do servidor e os prazos de `Lease timing`.
* Se houver divergência, preserve juntos o cabeçalho e o console da execução. A próxima medição deve distinguir o envio da resposta pelo servidor, a chegada à interface do cliente e o processamento pelo cliente. O registro atual não localiza uma perda entre esses pontos.

### GPON-27 · Entrega no anel compartilhado

No ensaio do [anel virtual](openwrt/gpon/vm/guest_ingress.h), um quadro da geração antiga fica pronto depois da retirada e aguarda a publicação do novo vínculo. Durante a interrupção e na retomada, a rotina precisa encaminhar dois quadros da LAN ao caminho Ethernet. O verificador compara os contadores de RX nas três fases e confere a ausência de nova admissão antes da carga. O [teste da LAN](openwrt/gpon/vm/ip.c) usa um par Ethernet em outro espaço de rede. Repete a troca antes, durante e após cada falha com oito datagramas por sentido. Confira a sequência das fases, as contagens, os horários e o conteúdo recebido. A entrada usa o anel compartilhado. O retorno usa o enlace virtual do ensaio. As amostras cobrem os instantes observados. Na bancada, os tempos e contadores do cliente conectado à porta LAN precisam demonstrar a continuidade física.

| Item | Condições a combinar antes do ensaio | O que guardar |
| --- | --- | --- |
| 25 | Par de tráfego autorizado, VLAN ou serviço nativo, sentido, protocolo, quantidade, duração, tamanhos, metas de perda, latência e vazão | Referência Ethernet nas mesmas condições, contadores das duas pontas, percentis e vazão útil. Manter resultados virtuais em separado. |
| 26 | Método de acesso, origem da configuração, família IP, rota e resolvedor esperados | Interface, tipo de endereço sem dados de cliente, mudança de concessão, rota selecionada e resposta do DNS. Conferir separadamente acesso local e externo. |
| 27 | Ensaios separados de perda de sinal, energia, saturação, troca de serviço, isolamento e prazo vencido | Instantes de falha, bloqueio e retorno, marcador de tráfego por sessão, saldos DMA e endereços restantes. Usar registros v4 somente para a mesma interface VLAN 600 com IPv4 na mesma inicialização. Um corte real de energia exige registros separados. |
| 28 | Confirmar se o rádio integra a entrega, modo, canal, distância, par de teste e uma única fonte de DHCP | Resultado com cabo e com rádio, perda, vazão e isolamento da administração. A interface virtual do AP não mede RF. |
| 29 | Associar cada tentativa ao ID do backlog, data, versão e ambiente | Usar o [registro de tentativa](BACKLOG.md#registro) e conferir a cópia de [TENTATIVAS.csv](TENTATIVAS.csv) com `--tentativas`. Consultar a [matriz por versão e ambiente](openwrt/MATRIZ-21d1b9a1.csv) ou gerar outra com `--matriz-tentativas`. Marcar falha, pendência ou dispensa justificada. Só atualizar o aceite quando houver evidência correspondente. |

### GPON-28 · Decisão de escopo e registro do cliente Wi-Fi

Use o [verificador local](openwrt/wifi_record.py) com a imagem de RAM disponível. Os comandos abaixo só leem arquivos e imprimem JSON. O [exemplo](openwrt/gpon/exemplo-wifi.json) é fictício.

```sh
python3 -B openwrt/wifi_record.py --modelo
python3 -B openwrt/wifi_record.py --modelo ap wds
python3 -B openwrt/wifi_record.py --registro openwrt/gpon/exemplo-wifi.json
```

O primeiro modelo deixa `modos` em `null` até haver decisão. Se a entrega dispensar o Wi-Fi por usar apenas Ethernet ou um rádio externo, preencha `modos` e `ensaios` com `[]` e use `somente_ethernet` ou `radio_externo` em `dispensa`. Para outra justificativa, documente a decisão na ficha GPON-28. Para testar só um modo, passe `--modelo ap` ou `--modelo wds`. Guarde uma cópia local e confira com `--registro`. Não inclua SSID, chaves, nomes de cliente nem endereços.

Registre cada modo em separado, com a fibra desconectada, a administração isolada, DHCP e HTTPS locais desligados e a mesma estação de teste sem rota alternativa. O rádio deve começar e terminar desligado. No modo AP, use só uma LAN ativa para a rede de teste. No repetidor, mantenha todas as LANs desconectadas e confira em cada fase o par WDS, os quatro endereços e o encaminhamento do cliente pela ponte.

1. Registre a fase inicial sem instantes de queda ou retorno. Repita as verificações após a perda e o retorno do enlace e depois de uma interrupção do AP local.
2. Use o mesmo relógio monotônico em milissegundos ao longo de cada modo. Registre a queda, o retorno e as confirmações de associação, concessão externa válida e tráfego bidirecional. Mesmo que a associação ou o endereço tenham sido mantidos, use a hora da nova confirmação. Verifique uma única fonte de DHCP e o DNS em cada fase.
3. Conte pacotes de teste enviados e recebidos sem duplicatas, por fase e por sentido. A subida parte do cliente. O verificador calcula as perdas e exige entrega em ambos os sentidos. Compare as perdas com as metas do ensaio. O intervalo de retomada começa no retorno do enlace ou do AP e termina na confirmação do tráfego. Deixe `limite_retomada_ms` em `null` se não houver meta acordada.

O campo de saída `ensaio_fisico` permanece falso. A conferência valida a consistência do registro e deixa a comprovação por rádio para a bancada.
