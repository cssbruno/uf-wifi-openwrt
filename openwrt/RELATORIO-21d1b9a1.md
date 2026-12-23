# UF-WIFI rev. A · Recepção de gerenciamento e agendamento de filas

**RAM 21d1b9a1 · 22 e 23 de dezembro de 2026** · [Backlog](../BACKLOG.md) · [Roteiro](../ROADMAP.md) · [Preparação](../PREPARO.md)

O [controlador](gpon/rtl9607c_controller.c) agora interrompe o preparo do anel de recepção OMCI quando detecta uma interrupção pendente, uma mudança nos anéis compartilhados ou uma conclusão antecipada de DMA. Se o erro ocorrer depois de armar os descritores, o controlador retém a memória até confirmar uma nova parada.

**A conexão GPON física continua pendente. Mantenha a fibra desconectada.** Esta validação usou o PC, MIPS emulado e QEMU sem interface externa. Não houve acesso à placa, à serial física ou à flash. A última imagem instalada documentada permanece `9c457380`. Faltam a identificação elétrica da revisão, o controle do transceptor, as filas e interrupções físicas, o agendador e o registro em OLT de teste.

## GPON-17 · Em que ponto o controlador fecha a recepção

| Momento da conferência | Estado exigido | Efeito de uma recusa |
| --- | --- | --- |
| Após a espera pela parada | Mesmo controlador e mesmo consumidor NAPI após a espera. Fila livre, fechada e ociosa, com a interrupção mascarada e sem evento pendente. | O controlador deixa os descritores intactos. |
| Após armar os descritores | Cada posição conserva o endereço, o tamanho, a indicação de fim do anel e a posse esperada. | O controlador conserva o vínculo da memória e interrompe a publicação. |
| Após publicar e reler a configuração duas vezes | A base, o número de posições, o passo e o deslocamento conferem. A fila permanece fechada e o anel continua intacto. | A recepção fica fechada. O controlador mantém a reserva até confirmar a parada. |

Nos três pontos, o controlador confere o vínculo entre a interface, a porta do GMAC e o consumidor NAPI. Lê duas vezes os oito registradores dos anéis compartilhados e verifica se as regiões de memória são distintas. Antes de iniciar o NAPI e de abrir a recepção, volta a conferir a fila e a interrupção. A consulta de evento pendente nunca dá baixa na interrupção. Um retorno igual a 1 impede o avanço com `EBUSY`, valores positivos maiores indicam erro de leitura e erros negativos preservam a causa.

O [teste das filas](gpon/test_omcc_ring.c) provocou 50 recusas por arquitetura no PC e em MIPS emulado. O [teste no kernel virtual](gpon/vm/fixture.c) injetou quatro tipos de falha em cada uma das 16 leituras dos anéis comuns em cada ponto, totalizando 192 falhas. Na [fila dedicada](gpon/vm/guest_dma.h), foram nove ocorrências relacionadas à interrupção e duas conclusões de descritor antes da abertura. Nos três casos com uma interrupção de gerenciamento pendente, a LAN atendeu a própria interrupção e o evento de gerenciamento continuou pendente.

### Interrupção do GMAC e retenção da memória

O [adaptador de interrupção](gpon/rtl9607c_rx_irq.h) lê a máscara e o evento pelo mapa de 32 bits. Reserva ROK1 para a LAN. O responsável pelo GMAC informa separadamente o bit de habilitação em IMR0 e o de evento em ISR1. A confirmação exige máscara ativa e evento próprio pendente. A escrita contém apenas o bit desse evento. Uma nova leitura conclui a operação sem repetir a escrita se outro evento chegar.

A [compilação MIPS](build.sh) comparou os deslocamentos e as máscaras com o cabeçalho do driver e verificou as referências a `regmap` e `synchronize_irq`. O objeto permaneceu fora do kernel de RAM. A primeira compilação do [teste no PC](gpon/test_rx_irq.c) detectou que o simulador podia devolver sucesso sem preencher o valor. A injeção de falha agora exige um erro diferente de zero. Uma execução das suítes terminou com erro de leitura porque o script foi alterado em uso. A repetição com o script estável passou.

No PC e no MIPS emulado, cada arquitetura percorreu 5.120 combinações de habilitação, evento e bits vizinhos. O teste preservou o evento que voltou a ocorrer durante a confirmação. Conferiu 23 recusas de associação, 18 erros de acesso, duas alterações de máscara sem efeito, cinco chamadas inválidas de sincronização e 13 falhas de cada lado da espera pela IRQ.

Nas duas execuções do [GMAC virtual](gpon/vm/guest_rx_irq.h), a associação recusou uma fonte habilitada e uma interrupção pendente sem modificar o mapa. A coluna de simultaneidade conta as confirmações do gerenciamento enquanto havia também uma interrupção da LAN. Os números são do convidado e não identificam os bits da placa.

| Execução | Habilitações | Bloqueios | Leituras de ISR1 | Confirmações | Simultâneas | Eventos atendidos pela LAN |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| 1 | 73 | 73 | 821 | 50 | 9 | 37 |
| 2 | 73 | 73 | 821 | 50 | 9 | 37 |

A segunda execução acrescentou a espera pela IRQ do GMAC entre duas verificações de parada. O [controlador virtual](gpon/vm/fixture.c) confirmou a parada 508 vezes. Em seis testes, a segunda leitura indicou admissão aberta, motor ocupado, erro de leitura, retorno inválido, campo ausente ou valor fora do domínio. Nos seis casos, o controlador conservou o proprietário, o descritor e o conteúdo do buffer e recusou a realocação. A espera pela conclusão do atendimento da IRQ preservou os eventos pendentes antes da abertura da fila.

Cada execução terminou com 71 entradas simuladas em O5, 352 ecos UDP, 14 consultas DNS e quatro recuperações. Os arquivos de referência do kit continuam os da série publicada anteriormente.

A simulação cobre o contrato que a implementação da placa precisa cumprir. Faltam os indicadores físicos de admissão, máscara, interrupção pendente e motor ocioso, além da comprovação de que as leituras preservam os eventos. As três conferências são amostras. A garantia de que o motor permanece parado entre elas depende do GMAC físico.

### Publicação do segundo anel e leituras de retorno

O [adaptador de publicação](gpon/rtl9607c_rx_ring.h) é opcional e foi compilado separadamente para MIPS. Os deslocamentos dos quatro registradores e a habilitação ROK2 coincidiram com o cabeçalho do GMAC. O responsável pela placa precisa comprovar que os dois campos de contagem aceitam o número de descritores menos um, fornecer suas máscaras e identificar a origem do passo e do deslocamento do buffer. O adaptador não altera o limiar, a rota ou a admissão da fila. A imagem de RAM não seleciona um perfil físico.

Na primeira compilação do [teste local](gpon/test_rx_ring.c), o compilador sinalizou que o valor anterior à escrita mascarada podia estar sem inicialização no simulador. O teste passou a inicializá-lo com o complemento do valor pedido. No PC e no MIPS emulado, cada execução percorreu 4.356 configurações entre 8 e 2.048 descritores. Em serviço, 62 alterações de bits relevantes causaram recusa e 66 alterações externas às máscaras foram toleradas. Também foram verificados 52 erros de acesso, três escritas sem efeito, 29 mudanças durante a publicação e 38 recusas antes de qualquer escrita. Em três novos ensaios, o adaptador detectou a fila aberta, o motor ocupado ou a interrupção pendente antes de ler o primeiro descritor.

O [GMAC virtual](gpon/vm/guest_rx_ring.h) substituiu a cópia do pedido por leituras independentes de registradores simulados. A primeira execução registrou 204 escritas, 159 delas na base, e 3.775 leituras completas. A segunda acrescentou duas falhas de cursor, uma em cada leitura após a publicação. Nos dois casos, o controlador manteve a fila fechada e conservou a alocação até a parada confirmada. As duas execuções recusaram cada um dos 26 erros injetados nos acessos da publicação e das duas leituras seguintes. Uma falha de escrita ocorreu após o dispositivo simulado receber o valor.

A tabela reproduz a segunda execução com o novo adaptador. O [registro do GMAC](GMAC-21d1b9a1.txt) guarda o CRC da imagem e três linhas de contadores. As escritas da base estão incluídas no total de escritas. As paradas incluem as verificações de preparo e retirada. Os totais dependem do percurso do convidado.

| Contador do GMAC virtual | Total |
| --- | ---: |
| Habilitações de IRQ | 73 |
| Bloqueios de IRQ | 73 |
| Leituras de ISR1 | 1535 |
| Confirmações seletivas | 50 |
| Confirmações com LAN pendente | 9 |
| Eventos atendidos pela LAN | 37 |
| Paradas confirmadas | 566 |
| Escritas no segundo anel | 206 |
| Escritas da base | 161 |
| Leituras completas da configuração | 3742 |

A nova leitura do console reproduziu os três arquivos de tráfego, filas e recuperações dessa execução. O [exportador](gpon/test_vm.py) aceita `--gmac` com um arquivo novo. A validação atual exige os dois ensaios de cursor no encerramento. Capturas anteriores sem esses contadores permanecem no histórico e não passam pela nova validação.

### Admissão de gerenciamento após a confirmação da OLT virtual

O [controle de RX2](gpon/rtl9607c_rx_gate.h) compara o mapa de oito prioridades e verifica se o seletor reservado recebe exatamente as prioridades autorizadas. O adaptador altera apenas a habilitação do segundo anel. O proprietário ainda precisa programar e qualificar o classificador, o modo de múltiplos anéis e a admissão de transmissão. O controle de recepção continua fora do kernel de RAM.

No PC e no MIPS emulado, o [teste](gpon/test_rx_ring.c) percorreu 2.032 mapas por arquitetura. São oito seletores e 254 conjuntos de prioridades. Conferiu os 24 bits de rota, oito bits reservados, 25 recusas antes de uma escrita, 16 falhas na abertura e três no fechamento. O adaptador verificou o estado antes de ler os descritores e de novo antes da escrita. Na primeira série, uma mudança durante a leitura impediu a abertura em seis casos envolvendo a rota, o NAPI, a interrupção pendente, a atividade do motor, a máscara e a geração da sessão.

A segunda série acrescentou a conferência da configuração do anel nos dois momentos, sob o mesmo bloqueio usado pelo NAPI. Os sete casos adicionais alteraram a base, o cursor, uma das duas contagens, o passo, o deslocamento ou o limiar. O adaptador recusou os 13 casos. Outros 16 erros simularam retornos positivos inesperados e falhas de leitura em cada um dos quatro registradores, antes e depois de examinar os descritores. Nenhum desses erros gerou uma escrita de admissão. Quando o dispositivo recebeu a abertura, mas falhou ao responder, o adaptador pediu o fechamento. Se esse pedido também falhou, a próxima abertura ficou bloqueada até o fechamento confirmado.

O [convidado](gpon/vm/guest_rx_gate.h) simulou cinco falhas após enfileirar a confirmação de gerenciamento. Houve mudança de prioridade, perda do modo de múltiplos anéis, escrita aplicada com erro de retorno, escrita sem efeito e divergência de rota após a abertura. A sexta falha alterou a rota durante o serviço. Cada falha interrompeu a sessão. O controlador não repetiu a confirmação. As 77 entradas em O5 incluíram 71 ensaios de falha do canal de gerenciamento. O convidado completou 11 rodadas de tráfego, 352 ecos UDP sem perda, 14 consultas DNS e quatro recuperações.

O [segundo registro do GMAC](GMAC-ADMISSAO-21d1b9a1.txt) inclui as transições de admissão. As 23 aberturas comandadas e os nove fluxos que já estavam abertos nos testes isolados do NAPI explicam os 32 fechamentos. Nessa rodada, a opção `--gmac` exportou o formato v2. Mesmo sem essa opção, a validação exigiu os quatro grupos de contadores na ordem `rxgate`, `rxirq`, `rxfence` e `rxring`, imediatamente antes de `UF_ONU_VM_OK`. O verificador confere a tabela anterior com o registro v1 e esta tabela com o registro v2. Capturas antigas sem os testes de admissão continuam no histórico. O verificador atual exige esses testes ao reprocessar o console.

| Contador com admissão do segundo anel | Total |
| --- | ---: |
| Habilitações de IRQ | 74 |
| Bloqueios de IRQ | 74 |
| Leituras de ISR1 | 1824 |
| Confirmações seletivas | 50 |
| Confirmações com LAN pendente | 9 |
| Eventos atendidos pela LAN | 37 |
| Paradas confirmadas | 578 |
| Escritas no segundo anel | 212 |
| Escritas da base | 167 |
| Leituras completas da configuração | 3778 |
| Aberturas pelo adaptador | 23 |
| Fluxos já abertos no teste | 9 |
| Fechamentos pelo adaptador | 32 |

Ao reprocessar uma captura completa sem pedir o arquivo de contadores, o verificador recusou 35 alterações nas quatro linhas finais. A sequência original passou. As demais 23 ordens falharam, assim como a remoção, a duplicação ou a inserção de texto após cada uma das quatro linhas. Os [testes de reprocessamento](gpon/test_replay.py) repetem esses casos com e sem exportação.

## GPON-17 · Reserva exclusiva do segundo anel

O [adaptador RX2](gpon/rtl9607c_rx2.c) associa um controlador ao dispositivo de DMA, à fila, à interrupção e à alocação original de descritores e buffers. O adaptador foi compilado para MIPS fora da imagem de RAM. O [teste no Linux convidado](gpon/vm/guest_rx2.h) usou um dispositivo de plataforma fictício, uma IRQ do GMAC distinta da IRQ do switch e um mapa de registradores em memória.

Na primeira tentativa, a ativação terminou com erro `-67` e retorno a O1. A condição de abertura exigia o caminho de dados ativo durante a revisão do serviço, quando o controlador o mantém suspenso. A correção exige O5 supervisionado com dados suspensos, sem falha e com geração e revisão atuais. A segunda execução completou a ativação. A terceira acrescentou dois testes de disputa pelo dispositivo e a perda da referência da IRQ após a sincronização.

* As 20 associações inválidas deixaram a fila e os eventos intactos. Entre elas estavam uma IRQ sem tratador, uma rota conflitante, o motor ocupado e a ausência da alocação.
* Em 14 falhas de parada, o controlador reteve a memória. O teste conferiu o bit de posse do descritor e o conteúdo do buffer. As cinco tentativas de abertura em estado inválido falharam antes de qualquer comando.
* O segundo controlador não conseguiu reservar o mesmo GMAC, inclusive depois que um evento pendente impediu a liberação. Uma nova associação passou quando o dispositivo voltou ao repouso e a liberação terminou.

O [registro v3](GMAC-RX2-21d1b9a1.txt) contém as cinco linhas do GMAC. No console, `rxowner` precede os resumos de GPIO e agendamento. As quatro linhas seguintes do GMAC antecedem o marcador final. A opção `--gmac` gravou o formato v3 nessa execução. O verificador do backlog também confere os dois registros anteriores nas tabelas próprias.

| Contador com vínculo do GMAC | Total |
| --- | ---: |
| Habilitações de IRQ | 74 |
| Bloqueios de IRQ | 74 |
| Leituras de ISR1 | 1841 |
| Confirmações seletivas | 50 |
| Confirmações com LAN pendente | 9 |
| Eventos atendidos pela LAN | 37 |
| Paradas confirmadas | 578 |
| Escritas no segundo anel | 212 |
| Escritas da base | 167 |
| Leituras completas da configuração | 3774 |
| Aberturas pelo adaptador | 23 |
| Fluxos já abertos no teste | 9 |
| Fechamentos pelo adaptador | 32 |
| Vínculos recusados | 20 |
| Retenções por divergência do vínculo | 14 |
| Aberturas recusadas antes do comando | 5 |
| Conflitos entre controladores | 2 |
| Novos vínculos após liberação | 1 |

O reprocessamento da terceira execução reproduziu os arquivos de filas, tráfego, recuperações, agendador e GMAC, byte a byte. O verificador recusou cinco omissões, cinco duplicações, cinco mudanças de posição, cinco alterações dos contadores do vínculo e dois consoles com falha, sem exportar o GMAC ou o agendador. As 11 rodadas virtuais tiveram 352 respostas UDP sem perda, 14 consultas DNS e quatro recuperações. A tabela de tempos da série arquivada permanece vinculada ao ZIP original.

### Troca de memória durante a associação e a liberação

O controlador agora guarda a identidade da alocação antes das leituras iniciais. No PC e no MIPS emulado, o [teste do anel](gpon/test_rx_ring.c) retirou o anel ou o substituiu por uma cópia com o mesmo formato durante a leitura do motor ou do formato. Cada arquitetura recusou os oito casos, quatro durante a publicação e quatro durante a releitura. O primeiro teste esperava que a conferência do formato antecedesse a leitura dos descritores. O teste corrigido considera a ordem real e exige zero escritas nos dois caminhos de falha. O teste isolado no PC também passou com AddressSanitizer, UndefinedBehaviorSanitizer e LeakSanitizer.

Na quarta execução do QEMU, a troca de buffer impediu as quatro associações e preservou a reserva nas dez tentativas de liberação. Essas falhas são adicionais às da tabela anterior. A linha `rxstorage=v1 bind=4 unbind=10` aparece no console imediatamente antes de `rxowner`. O autoteste fica fora do arquivo compacto v3. O verificador exige a linha ao reprocessar o console atual. Reproduziu os cinco arquivos da quarta execução e recusou 25 alterações nas seis linhas de teste e dois consoles com falha.

Ainda faltam o classificador e as máscaras da revisão física, a confirmação da origem e da duração do registro da IRQ, a leitura independente de atividade do DMA e a confirmação da coordenação com TX sob carga da LAN física. A presença de um tratador de interrupção no Linux, isoladamente, não identifica quem o registrou.

### GPON-10 e GPON-17 · Associação do RX2 ao controlador e ao cliente de estado

O [adaptador RX2](gpon/rtl9607c_rx2.c) preenche as sete operações de recepção do canal de gerenciamento. Antes de solicitar energia, `uf_rx2_attach` confere se o anel e o cliente de estado pertencem ao mesmo controlador e se o alvo corresponde à calibração. Nesse ensaio, o perfil virtual forneceu a classificação dos quadros, os prazos e a função que coordenava a abertura e a parada dos dois sentidos. A seção de coordenação de TX e RX descreve a integração posterior dessa função ao adaptador.

O primeiro módulo de teste não compilou porque duas estruturas usavam o nome `guest_rx2_ops`. Após a separação dos nomes, o convidado parou em O1 ao receber uma reserva ausente. O adaptador passou a distinguir argumento ausente de reserva vencida. A terceira execução confirmou as recusas e as 11 rodadas de tráfego com as operações intermediadas pelo teste.

Na primeira retomada com associação direta, a perda de sinal deixou pendente uma interrupção de gerenciamento. O controlador recusou a próxima sessão no evento 30. A correção em `uf_rx2_retire_irq` permite que o titular da sessão encerrada confirme apenas essa causa antes de liberar a reserva. A função confere a época de 64 bits, o estado de falha, a parada do DMA, a máscara, o NAPI e os descritores. Uma escrita de resultado incerto ou uma nova interrupção impede a repetição da escrita na mesma época.

| Ensaio no [convidado](gpon/vm/guest_rx2.h) | Resultado da quinta execução |
| --- | --- |
| Preparo das operações | 20 configurações inválidas recusadas sem alterar a saída |
| Titularidade | 16 chamadas de outro controlador e oito após a liberação recusadas |
| Associação conjunta | 36 recusas antes do pedido de energia, sem novas transferências I²C |
| Retomada do serviço | Quatro associações diretas concluídas |
| Interrupção tardia | 28 confirmações indevidas recusadas. Três eventos tratados e uma retomada sem pendência |
| LAN na mesma IRQ | Os quatro eventos permaneceram disponíveis para o tratador da LAN |

O [teste da rotina de confirmação](gpon/test_rx_retire.h) exerceu oito descritores ocupados e 18 falhas de acesso em cada arquitetura, no PC e no MIPS emulado. O caso de reaparecimento da interrupção verificou que o segundo evento não foi apagado. O teste no PC também passou com AddressSanitizer e UndefinedBehaviorSanitizer.

O [verificador](gpon/test_vm.py) exige o resumo `rxops=v1` antes da exportação. O reprocessamento do console reproduziu os seis arquivos de tráfego, recuperações, filas, agendador, GMAC e pontas. Treze alterações do resumo e o console anterior à associação direta foram recusados sem gerar arquivos parciais. A primeira exportação usou os formatos GMAC v3 e pontas v4. Ao reprocessar o mesmo console com a nova versão do exportador, somente o GMAC mudou de formato. As cinco linhas da versão anterior continuam idênticas.

O [registro GMAC v4](GMAC-OMCC-21d1b9a1.txt) reúne as oito linhas de contadores da quinta execução. As três confirmações tardias estão incluídas nas 12 confirmações com a LAN pendente. Os quatro eventos preservados também aparecem nos 41 atendimentos da LAN. Os dois vínculos I²C contam associações do cliente ao controlador. As quatro retomadas reutilizam o cliente já reservado.

| Contador com associação do RX2 ao cliente de estado | Total |
| --- | ---: |
| Habilitações de IRQ | 74 |
| Bloqueios de IRQ | 74 |
| Leituras de ISR1 | 1899 |
| Confirmações seletivas | 53 |
| Confirmações com LAN pendente | 12 |
| Eventos atendidos pela LAN | 41 |
| Paradas confirmadas | 578 |
| Escritas no segundo anel | 212 |
| Escritas da base | 167 |
| Leituras completas da configuração | 3888 |
| Aberturas pelo adaptador | 23 |
| Fluxos já abertos no teste | 9 |
| Fechamentos pelo adaptador | 32 |
| Vínculos recusados | 20 |
| Retenções por divergência do vínculo | 14 |
| Aberturas recusadas antes do comando | 5 |
| Conflitos entre controladores | 2 |
| Novos vínculos após liberação | 1 |
| Configurações de recepção recusadas | 20 |
| Chamadas de outro controlador | 16 |
| Chamadas após liberação | 8 |
| Associações conjuntas recusadas | 36 |
| Associações diretas concluídas | 4 |
| Interrupções tardias confirmadas | 3 |
| Eventos da LAN preservados | 4 |
| Confirmações indevidas recusadas | 28 |
| Reservas I²C recusadas | 11 |
| Conflitos de endereço I²C | 2 |
| Reservas I²C liberadas | 3 |
| Vínculos I²C concluídos | 2 |
| Falhas na verificação prévia do cliente | 5 |
| Remoções do cliente bloqueadas | 2 |
| Trocas de memória ao associar | 4 |
| Trocas de memória ao liberar | 10 |

O objeto MIPS do adaptador foi compilado em separado. A imagem passiva de RAM manteve o CRC32 `21d1b9a1`. Ainda é preciso confirmar na placa o mapa de interrupções, os sinais de parada do DMA e os parâmetros do transceptor. O ensaio usou um barramento simulado e uma OLT virtual.

### GPON-17 e GPON-21 · Coordenação do canal de gerenciamento nos dois sentidos

Na execução anterior, a placa ainda precisava fornecer toda a sequência de abertura de TX e RX. O [adaptador RX2](gpon/rtl9607c_rx2.c) agora coordena as duas direções. Na série abaixo, a placa precisava fornecer os dois métodos do [controle de transmissão](gpon/rtl9607c_omcc_gate.h). A alternativa com o SID do switch conserva a exigência de sinais independentes de admissão e de repouso da fila de gerenciamento. O controle continua separado do bloqueio físico do transceptor.

1. Antes de preparar a alimentação, o controlador confere o anel, o bloqueio de acesso e a ausência de uma reserva ou resposta de gerenciamento pendente. A LAN pode continuar usando a fila compartilhada.
2. Em O5, após a confirmação de configuração, o controlador confere o vínculo da transmissão e abre RX com a interrupção mascarada. Em seguida, habilita TX. A fila só aceita pedidos após a conferência final. Uma falha de TX nessa janela fecha a admissão de RX.
3. Na parada, o responsável pela via solicita o bloqueio físico independente. O adaptador tenta fechar TX e RX, mesmo se o primeiro fechamento falhar. Quando há dúvida sobre o fechamento de TX, o controlador conserva a reserva. Uma nova chamada verifica duas amostras de repouso sem repetir o comando. As devoluções de descritores continuam a cargo do GMAC.

No PC e no MIPS emulado, o [teste em memória](gpon/test_omcc_gate.c) exercitou 24 falhas de leitura e oito de escrita por arquitetura. No PC também passaram AddressSanitizer, UndefinedBehaviorSanitizer e LeakSanitizer. A compilação MIPS conferiu a referência a `uf_rx2_halt` no objeto opcional. A imagem de RAM permaneceu com CRC32 `21d1b9a1`.

A primeira execução com o novo adaptador repetiu as 77 ativações anteriores. A segunda acrescentou dez cenários no [convidado](gpon/vm/guest_activation.h). As 87 entradas simuladas em O5 incluíram 81 casos de falha do canal de gerenciamento. A terceira repetiu os casos com captura local do console.

| Ponto de controle | Resultado no QEMU |
| --- | --- |
| Antes da associação | 12 recusas sem alterar a saída nem comandar a transmissão |
| Depois da confirmação | Seis falhas de abertura fecharam RX sem repetir a confirmação |
| Durante o serviço | Quatro falhas interromperam a sessão |
| Ao fechar TX | Em dois dos quatro casos, uma escrita incerta ou o motor ocupado impediu a liberação até uma parada independente |
| Transmissão | 28 admissões e 28 fechamentos observados |
| Recepção | 33 aberturas pelo adaptador e nove fluxos de teste preexistentes para 42 fechamentos |

As cinco aberturas adicionais de RX ocorreram antes de TX entrar em serviço. Duas falharam no próprio controle de RX. As outras três encontraram TX ocupado, uma observação incompleta ou uma escrita sem efeito. A tabela do [registro GMAC v4](GMAC-OMCC-21d1b9a1.txt) preserva os contadores da execução que antecedeu o novo controle de TX. O resumo `omcctx` dessa execução ficou no console. As execuções simuladas não demonstram registro na OLT física nem comprovam o comportamento elétrico das filas.

### GPON-17 · Continuidade da IRQ e memória inativa

O [adaptador opcional do GMAC](gpon/gmac-owner.patch) registra uma [sequência de abertura](gpon/rtl9607c_gmac_irq.h) após a reserva da interrupção pelo Linux. O fechamento invalida a sequência antes de retirar o atendente. O [controlador RX2](gpon/rtl9607c_rx2.c) permite parar a sessão que acaba de perder a IRQ, mas impede que a sessão antiga use a fila depois da reabertura, mesmo se o número da IRQ e a estrutura do Linux forem iguais. Quando o contador se esgota, o adaptador recusa novas reservas da fila de gerenciamento.

Em cada arquitetura, os [testes da IRQ](gpon/test_gmac_owner.c) cobriram 4.099 ciclos e sete transições inválidas. O [teste do anel](gpon/test_omcc_ring.c) alterou separadamente cada um dos 512 bytes do menor anel do ensaio, cinco campos de controle e oito vínculos com a memória. Os dois testes também passaram com verificação de memória, comportamento indefinido e vazamentos no PC.

Três execuções do QEMU confirmaram duas reservas da mesma IRQ virtual pelo Linux e a recusa de outro atendente. O [ensaio do convidado](gpon/vm/guest_rx2.h) reapresentou o vínculo da abertura anterior e verificou a recusa das 11 operações. Na última execução, `rxclean=v1` confirmou dez recusas na reserva, dez na associação e dez na liberação. O controlador preservou o conteúdo residual. Somente o ensaio retirou os dados sintéticos para repetir a operação.

O [registro GMAC v5](GMAC-IRQ-21d1b9a1.txt) contém os contadores da terceira rodada da série de reabertura da IRQ. O cabeçalho da captura exige também o resumo de memória no console. O [reprocessamento](gpon/test_vm.py) reproduziu as nove saídas originais, inclusive na captura anterior com GMAC v4. A conferência recusou 24 alterações nos dois blocos novos e dez conflitos de destino ou opções sem substituir os registros originais.

| GMAC após reabertura da IRQ | Total |
| --- | ---: |
| Habilitações de IRQ | 163 |
| Bloqueios de IRQ | 163 |
| Leituras de ISR1 | 2473 |
| Confirmações seletivas | 137 |
| Confirmações com LAN pendente | 12 |
| Eventos atendidos pela LAN | 41 |
| Paradas confirmadas | 600 |
| Escritas no segundo anel | 223 |
| Escritas da base | 178 |
| Leituras completas da configuração | 4394 |
| Aberturas pelo adaptador | 34 |
| Fluxos já abertos no teste | 9 |
| Fechamentos pelo adaptador | 43 |
| Vínculos recusados | 20 |
| Retenções por divergência do vínculo | 14 |
| Aberturas recusadas antes do comando | 5 |
| Conflitos entre controladores | 2 |
| Novos vínculos após liberação | 1 |
| Configurações de recepção recusadas | 20 |
| Chamadas de outro controlador | 16 |
| Chamadas após liberação | 8 |
| Associações conjuntas recusadas | 36 |
| Associações diretas concluídas | 4 |
| Interrupções tardias confirmadas | 3 |
| Eventos da LAN preservados | 4 |
| Confirmações indevidas recusadas | 28 |
| Reservas I²C recusadas | 11 |
| Conflitos de endereço I²C | 2 |
| Reservas I²C liberadas | 3 |
| Vínculos I²C concluídos | 2 |
| Falhas na verificação prévia do cliente | 5 |
| Remoções do cliente bloqueadas | 2 |
| Trocas de memória ao associar | 4 |
| Trocas de memória ao liberar | 10 |
| Registros do GMAC na IRQ | 2 |
| Registros de outro atendente recusados | 1 |
| Operações com o registro anterior recusadas | 11 |
| Primeira sequência | 1 |
| Sequência após a reabertura | 3 |

A recompilação da imagem de RAM e da árvore de dispositivos preservou os arquivos originais. O adaptador permanece fora da imagem. A fonte da interrupção, a coerência dos buffers e o fim das transferências ainda precisam ser medidos na placa.

### GPON-17 · Leitura independente do motor e do formato de RX2

O [adaptador](gpon/rtl9607c_rx_ring.h) ganhou uma opção de leitura por dois registradores do GMAC. No [convidado](gpon/vm/guest_rx_ring.h), a primeira reserva usou as funções externas. A segunda usou duas palavras fictícias. Uma indicou se a fila admitia quadros e se o motor estava ocupado. A outra informou o passo e o deslocamento em bytes. A alteração posterior do perfil de entrada não afetou a cópia mantida pelo [vínculo](gpon/rtl9607c_rx2.c).

Nos testes de falha, o convidado simulou um erro de acesso e uma amostra sem indicação de validade em cada leitura. As quatro posições na entrada produziram oito recusas. Na liberação, dez posições de leitura produziram 20 retenções da reserva. O teste incluiu amostras antes e depois da sincronização da IRQ. A desmontagem do módulo confirmou a devolução do ponteiro original após a liberação.

No PC e no MIPS emulado, o [teste em C](gpon/test_rx_ring.c) verificou 15.872 combinações de posição, estado e polaridade por arquitetura. Das 90 disposições de campos de formato, cada uma foi aceita com os valores corretos e recusada ao mudar o passo ou o deslocamento. Também foram recusados 18 perfis, 40 usos de endereços reservados e dez leituras inválidas. No PC, o teste passou com AddressSanitizer, UndefinedBehaviorSanitizer e LeakSanitizer.

O [registro GMAC v6](GMAC-RETORNO-21d1b9a1.txt) veio da reprodução dessa captura. Os dois reprocessamentos geraram as mesmas nove saídas, byte a byte. A exportação inicial usou o formato v5. As nove linhas de contadores desse arquivo foram preservadas na versão 6, que acrescenta uma linha de retorno do RX2. As outras oito saídas também coincidiram com as originais.

| GMAC com leitura independente do RX2 | Total |
| --- | ---: |
| Habilitações de IRQ | 163 |
| Bloqueios de IRQ | 163 |
| Leituras de ISR1 | 2520 |
| Confirmações seletivas | 137 |
| Confirmações com LAN pendente | 12 |
| Eventos atendidos pela LAN | 41 |
| Paradas confirmadas | 600 |
| Escritas no segundo anel | 223 |
| Escritas da base | 178 |
| Leituras completas da configuração | 4440 |
| Aberturas pelo adaptador | 34 |
| Fluxos já abertos no teste | 9 |
| Fechamentos pelo adaptador | 43 |
| Vínculos recusados | 20 |
| Retenções por divergência do vínculo | 14 |
| Aberturas recusadas antes do comando | 5 |
| Conflitos entre controladores | 2 |
| Novos vínculos após liberação | 1 |
| Configurações de recepção recusadas | 20 |
| Chamadas de outro controlador | 16 |
| Chamadas após liberação | 8 |
| Associações conjuntas recusadas | 36 |
| Associações diretas concluídas | 4 |
| Interrupções tardias confirmadas | 3 |
| Eventos da LAN preservados | 4 |
| Confirmações indevidas recusadas | 28 |
| Reservas I²C recusadas | 11 |
| Conflitos de endereço I²C | 2 |
| Reservas I²C liberadas | 3 |
| Vínculos I²C concluídos | 2 |
| Falhas na verificação prévia do cliente | 5 |
| Remoções do cliente bloqueadas | 2 |
| Trocas de memória ao associar | 4 |
| Trocas de memória ao liberar | 10 |
| Registros do GMAC na IRQ | 2 |
| Registros de outro atendente recusados | 1 |
| Operações com o registro anterior recusadas | 11 |
| Primeira sequência | 1 |
| Sequência após a reabertura | 3 |
| Vínculos recusados por falha de leitura | 8 |
| Liberações retidas por falha de leitura | 20 |
| Leituras de estado do motor | 11298 |
| Leituras de formato dos buffers | 5320 |
| Amostras com admissão aberta | 6209 |
| Amostras com motor ocupado | 46 |

As amostras com admissão aberta e com motor ocupado podem coincidir. As leituras incluem verificações antes da publicação, durante o serviço e nas quatro recuperações simuladas. A contagem de abertura do canal mede transições. A contagem de amostras mede consultas de estado. A imagem de RAM permanece passiva, com CRC32 `21d1b9a1`. A placa ainda precisa de um mapa comprovado, confirmação das polaridades, evidência da unidade dos campos e observação do fim dos acessos DMA.

### GPON-17, GPON-18 e GPON-23 · Confirmação de TX pelo SID do OMCC

O [leitor de TX](gpon/rtl9607c_tx_feedback.h) confere em uma única amostra o SID de sete bits, a validade, a admissão e a ociosidade do motor. O [adaptador](gpon/rtl9607c_rx2.c) conserva o perfil e o SID da reserva. O teste usou primeiro o comando da placa simulada e depois o comando do switch. Nos dois casos a indicação do motor veio de uma palavra independente do GMAC virtual. A palavra fictícia precisa identificar o fluxo mesmo durante a parada.

O [teste em C](gpon/test_rx_ring.c) passou no PC e no MIPS emulado. Cada execução conferiu 53.248 combinações de posição, SID, estado e polaridade e recusou 23.296 observações de outro SID. Vinte entradas inválidas foram rejeitadas antes do acesso ao mapa. Seis leituras com falha preservaram as duas saídas. No PC, o teste também passou com AddressSanitizer, UndefinedBehaviorSanitizer e LeakSanitizer.

O [convidado](gpon/vm/guest_rx2.h) simulou erro de acesso, indicação de validade ausente, outro SID, admissão aberta, motor ocupado e leitura com todos os bits em 1. As seis condições impediram a preparação inicial. Repetidas antes e depois da sincronização da IRQ, elas impediram 12 liberações da reserva. Quatro erros de leitura com o canal ativo preservaram a saída de RX e a contagem de comandos. A execução recuperou o serviço nas quatro interrupções simuladas.

O [registro GMAC v7](GMAC-TX-21d1b9a1.txt) inclui `txfeedback` e `omcctx` da mesma execução. As 3.849 amostras com admissão aberta são consultas, enquanto as 29 aberturas são transições confirmadas. No switch houve 30 comandos de abertura e 30 de fechamento. Uma abertura deliberadamente sem efeito no motor explica a diferença. As nove saídas do reprocessamento coincidiram byte a byte com as originais. O leitor aceitou os seis pares originais de cabeçalho e console e recusou as 30 combinações trocadas.

| GMAC com retorno de TX por SID | Total |
| --- | ---: |
| Habilitações de IRQ | 163 |
| Bloqueios de IRQ | 163 |
| Leituras de ISR1 | 2551 |
| Confirmações seletivas | 137 |
| Confirmações com LAN pendente | 12 |
| Eventos atendidos pela LAN | 41 |
| Paradas confirmadas | 600 |
| Escritas no segundo anel | 223 |
| Escritas da base | 178 |
| Leituras completas da configuração | 4394 |
| Aberturas pelo adaptador | 34 |
| Fluxos já abertos no teste | 9 |
| Fechamentos pelo adaptador | 43 |
| Vínculos recusados | 20 |
| Retenções por divergência do vínculo | 14 |
| Aberturas recusadas antes do comando | 5 |
| Conflitos entre controladores | 2 |
| Novos vínculos após liberação | 1 |
| Configurações de recepção recusadas | 20 |
| Chamadas de outro controlador | 16 |
| Chamadas após liberação | 8 |
| Associações conjuntas recusadas | 36 |
| Associações diretas concluídas | 4 |
| Interrupções tardias confirmadas | 3 |
| Eventos da LAN preservados | 4 |
| Confirmações indevidas recusadas | 28 |
| Reservas I²C recusadas | 11 |
| Conflitos de endereço I²C | 2 |
| Reservas I²C liberadas | 3 |
| Vínculos I²C concluídos | 2 |
| Falhas na verificação prévia do cliente | 5 |
| Remoções do cliente bloqueadas | 2 |
| Trocas de memória ao associar | 4 |
| Trocas de memória ao liberar | 10 |
| Registros do GMAC na IRQ | 2 |
| Registros de outro atendente recusados | 1 |
| Operações com o registro anterior recusadas | 11 |
| Primeira sequência | 1 |
| Sequência após a reabertura | 3 |
| Vínculos recusados por falha de leitura | 8 |
| Liberações retidas por falha de leitura | 20 |
| Leituras de estado do motor | 11233 |
| Leituras de formato dos buffers | 5278 |
| Amostras com admissão aberta | 6144 |
| Amostras com motor ocupado | 46 |
| Vínculos recusados na leitura inicial de TX | 6 |
| Controles de TX divergentes recusados | 10 |
| Sobreposições com o retorno de RX2 recusadas | 2 |
| Liberações retidas por falha no TX | 12 |
| Falhas de leitura de TX em serviço | 4 |
| Leituras de TX por SID | 5477 |
| Amostras com TX aberto | 3849 |
| Amostras com TX ocupado | 3 |
| Aberturas confirmadas no TX do OMCC | 29 |
| Fechamentos confirmados no TX do OMCC | 29 |

O CRC32 da imagem passiva continuou em `21d1b9a1`. A opção de leitura exige um registro real qualificado para a revisão da placa. Permanecem pendentes o endereço, as máscaras, a polaridade, a persistência do SID após o fechamento e a comparação do sinal de repouso com o fim das transferências DMA.

### GPON-17 e GPON-27 · Liberação do RX2 no desligamento do GMAC

Na [variante do GMAC](gpon/gmac-owner.patch), a rotina de parada tenta devolver a reserva do RX2 antes de revogar o registro da IRQ. O [adaptador](gpon/rtl9607c_rx2.c) confere porta, interface, controlador e sequência de registro sob RTNL. O atendimento da fila fica destravado durante a sincronização. A liberação exige controlador desconectado, ausência de vínculo de dados e de transmissões GPON pendentes, motores parados, interrupção mascarada e memória sem resíduos. Uma falha mantém a reserva. A IRQ é revogada mesmo se a liberação falhar.

O [teste local](gpon/test_gmac_owner.c) passou no PC e no MIPS emulado por 4.099 ciclos de reabertura e sete transições inválidas. A rotina de parada foi testada com cinco erros de liberação, quatro registros inválidos e uma mudança de sequência. O [build](build.sh) ligou 16 objetos MIPS em um arquivo relocável separado, incluindo GMAC, RX2, controlador, switch e adaptadores da placa. Não houve referência interna pendente entre esses componentes. Essa verificação não carrega o arquivo no equipamento. A imagem passiva manteve o CRC32 `21d1b9a1`.

No [convidado](gpon/vm/guest_rx2.h), a primeira reserva foi liberada antes de trocar o atendente da IRQ. A segunda acompanhou o serviço até a queda de `ufpeer0`. O kernel desconectou o controlador e chamou `ndo_stop`. A terceira reserva reutilizou as mesmas áreas de memória, com um novo registro da IRQ. O bloqueio de partida por falha de alimentação persistiu. A última parada deixou a sequência em 6, sem vínculo ativo.

O [registro GMAC v8](GMAC-PARADA-21d1b9a1.txt) distingue as duas solicitações de IRQ até a primeira queda da interface da terceira solicitação na retomada. Foram recusadas três devoluções com serviço ativo e oito tentativas com falhas injetadas antes da parada final. As recusas mantiveram o vínculo, sem escritas no anel nem reconhecimento da interrupção pendente. As nove saídas coincidiram byte a byte com uma reprodução em arquivos novos. A conferência do perfil de OLT simulado aceitou os 11 pares originais de cabeçalho e console e recusou as 110 combinações trocadas. A qualificação do dispositivo real, dos sinais de fim do DMA e das condições de reabertura da LAN continua pendente.

| GMAC com liberação do RX2 antes da remoção da IRQ | Total |
| --- | ---: |
| Habilitações de IRQ | 163 |
| Bloqueios de IRQ | 163 |
| Leituras de ISR1 | 2563 |
| Confirmações seletivas | 137 |
| Confirmações com LAN pendente | 12 |
| Eventos atendidos pela LAN | 41 |
| Paradas confirmadas | 600 |
| Escritas no segundo anel | 223 |
| Escritas da base | 178 |
| Leituras completas da configuração | 4416 |
| Aberturas pelo adaptador | 34 |
| Fluxos já abertos no teste | 9 |
| Fechamentos pelo adaptador | 43 |
| Vínculos recusados | 20 |
| Retenções por divergência do vínculo | 14 |
| Aberturas recusadas antes do comando | 5 |
| Conflitos entre controladores | 2 |
| Novos vínculos após liberação | 1 |
| Configurações de recepção recusadas | 20 |
| Chamadas de outro controlador | 16 |
| Chamadas após liberação | 8 |
| Associações conjuntas recusadas | 36 |
| Associações diretas concluídas | 4 |
| Interrupções tardias confirmadas | 3 |
| Eventos da LAN preservados | 4 |
| Confirmações indevidas recusadas | 28 |
| Reservas I²C recusadas | 11 |
| Conflitos de endereço I²C | 2 |
| Reservas I²C liberadas | 3 |
| Vínculos I²C concluídos | 2 |
| Falhas na verificação prévia do cliente | 5 |
| Remoções do cliente bloqueadas | 2 |
| Trocas de memória ao associar | 4 |
| Trocas de memória ao liberar | 10 |
| Registros do GMAC até a primeira parada da interface | 2 |
| Registros de outro atendente recusados | 1 |
| Operações com o registro anterior recusadas | 11 |
| Primeira sequência | 1 |
| Sequência após a reabertura | 3 |
| Vínculos recusados por falha de leitura | 8 |
| Liberações retidas por falha de leitura | 20 |
| Leituras de estado do motor | 11272 |
| Leituras de formato dos buffers | 5304 |
| Amostras com admissão aberta | 6177 |
| Amostras com motor ocupado | 46 |
| Vínculos recusados na leitura inicial de TX | 6 |
| Controles de TX divergentes recusados | 10 |
| Sobreposições com o retorno de RX2 recusadas | 2 |
| Liberações retidas por falha no TX | 12 |
| Falhas de leitura de TX em serviço | 4 |
| Leituras de TX por SID | 5501 |
| Amostras com TX aberto | 3871 |
| Amostras com TX ocupado | 3 |
| Aberturas confirmadas no TX do OMCC | 29 |
| Fechamentos confirmados no TX do OMCC | 29 |
| Liberações recusadas com serviço ativo | 3 |
| Retenções antes da última parada | 8 |
| Reservas liberadas com a IRQ registrada | 3 |
| Paradas da interface pelo kernel | 2 |
| Reaberturas com nova reserva | 1 |
| Sequência após a última parada | 6 |

### GPON-29 · Conferência do console e das nove exportações

Na segunda execução com retorno de TX por SID, o [programa de captura](gpon/test_vm.py) registrou no cabeçalho o tamanho de 61.382 bytes e o SHA-256 do console ao encerrar a máquina virtual. A rodada completou as quatro recuperações. A comparação das nove saídas originais com as reconstruídas em memória passou. Uma nova exportação também gerou nove arquivos idênticos aos da execução.

O teste alterou na memória uma contagem de admissão aberta, preservando a largura do número e os limites aceitos pelo verificador do GMAC. A cópia passou pelos testes de coerência do convidado. A nova conferência com o cabeçalho original detectou a diferença. O procedimento depende da preservação desse cabeçalho e não autentica a origem dos arquivos.

Na primeira execução, o [modo de conferência](../PREPARO.md) aceitou as nove saídas originais e recusou nove cópias com a troca de um byte, uma por arquivo. Os arquivos examinados permaneceram intactos. A linha de comando também recusou sete usos inválidos, incluindo destino ausente, ligação simbólica e caminho repetido. O [leitor de capturas da OLT virtual](gpon/olt_profile.py) aceitou sete pares originais de cabeçalho e console e recusou as 42 combinações trocadas. Os formatos anteriores mantêm suas verificações originais.

### GPON-17 · Memória antes da primeira reserva do RX2

Antes, o controlador guardava a identidade da memória na primeira reserva. Uma troca anterior podia passar pela conferência se mantivesse as mesmas dimensões. Agora o [GMAC](gpon/rtl9607c_gmac_rx.h) registra o dispositivo DMA, as áreas de descritores e de dados, os endereços e as dimensões no momento da alocação. A liberação da fila mantém esse registro no GMAC.

A operação [`uf_rx2_acquire`](gpon/rtl9607c_rx2.c) verifica o dispositivo, a interrupção e os anéis compartilhados. Após uma nova alocação, ela confere se os endereços se sobrepõem aos anéis da LAN. Se a releitura falhar, a memória permanece com o GMAC, a fila fica sem controlador e nenhum endereço é publicado no motor. O [teste com alocador simulado](gpon/test_shared.c) confirmou uma falha de alocação, uma alocação bem-sucedida e 4.096 ciclos de recusa e reutilização no PC e no MIPS emulado. Também recusou dez substituições, incluindo a troca do dispositivo DMA.

Na rodada seguinte do QEMU, o [convidado](gpon/vm/guest_rx2.h) injetou uma falha na primeira leitura dos anéis após a alocação. A tentativa seguinte aproveitou a mesma área. Antes de cada uma das duas reservas, foram rejeitadas nove trocas do anel, dos ponteiros, dos endereços e das dimensões. Em três retomadas com serviço ativo, o [agendador](gpon/vm/fixture.c) recusou cinco operações por retomada quando o teste apresentou o registro da IRQ anterior. As leituras das filas, os contadores de escrita, a oferta de serviço e as saídas de teste permaneceram inalterados.

O console da nova execução registrou `rxclean=v2 bind=10 attach=10 release=10 cold=8 replaced=18 reused=2 stale=15`. Esse resumo fica no console privado. A tabela acima conserva os contadores da execução com `rxclean=v1`. O reprocessamento das duas versões reproduziu as nove saídas originais de cada captura. A conferência recusou 29 alterações na versão 2 sem gravar saídas parciais. A placa ainda precisa confirmar a coerência da memória e os prazos de parada do DMA.

## GPON-04 · Árvore de dispositivos no PC

O [comparador local](offline.py) e o [monitor](gpon/board_check.py) usam a mesma [verificação](verify.py). O DTB do kit contém 64 nós e 323 propriedades. Os [testes](test_offline.py) detectaram 64 remoções de nós, 323 alterações e 323 remoções de propriedades, uma de cada vez. O teste do kit extraído também identificou uma mudança de `status` sem reproduzir o valor alterado.

Uma cópia com os dois limites de initrd em `/chosen` passou com 325 propriedades. A ausência de um limite, a ordem invertida dos endereços, o tamanho errado e uma propriedade adicional desconhecida produziram divergências. Dados incompletos e propriedades repetidas interromperam a comparação. Faltam uma captura da árvore ativa da placa e as observações de GPIO, MTD, rádio e rede da mesma inicialização.

## GPON-08 · Reservas de pinos e funções sobrepostas

O [comparador](gpon/wiring.py) conferiu as reservas do DTB e os grupos no fonte de pinctrl do OpenWrt usado na compilação. O arquivo original e a cópia da árvore do kernel têm o mesmo SHA-256 `e62243d614075904b8b012b2542a00c3b0700173a6c0fd88152e5e7ab5f7c8f1`. A última coluna reproduz as atribuições de software verificadas pelo [leitor do roteiro de fábrica](gpon/check_init.py). O traço indica ausência de uma atribuição entre as referências consultadas.

| Pino reservado | Grupos consultados | Parâmetro do script |
| ---: | --- | --- |
| 0 | i2c0 | — |
| 1 | i2c0 | — |
| 2 | dis_tx | txdis |
| 3 | tx_sd | — |
| 4 | — | txpwr |
| 8 | i2c1, pled2 | interrupcao |
| 9 | i2c1, pled3 | — |

O grupo I²C1 inclui o pino 8, também citado pelo roteiro como interrupção. Os dois mestres I²C continuam desativados. O driver lista `dis_tx` e `tx_sd` sem um campo de habilitação confirmado. Esses nomes não provam a função elétrica do pino 3, o nível ativo do pino 2 ou a presença de retornos independentes.

O [modelo de mapa](gpon/mapa-transceptor.json) separa documento e medição. Cada fonte mantém 51 campos sem evidência. Os dez [testes de comparação](gpon/test_wiring.py) cobrem as reservas, o conflito com o rádio, a separação dos retornos, a rota e o divisor do relógio, além de campos ausentes ou inválidos. A montagem real continua sem identificação.

## GPON-09 · Como interpretar os tempos

O [exemplo v3](gpon/exemplo-protecao.json) contém sete tentativas e 73 eventos **fictícios**. O [comparador](measurements.py) inclui a incerteza dos dois extremos de cada intervalo. Em caso de falha, o tempo total começa na falha observada. O tempo do controlador começa na entrada da rotina de parada. Ambos terminam na segunda confirmação do corte. Os máximos de partida cobrem os marcos de cada tentativa até o evento anterior à parada.

| Ensaio fictício | Eventos | Estabilização mínima em µs | Partida máxima em µs | Desligamento total máximo em µs | Parada do controlador máxima em µs | Tempo máximo até presença (µs) | Tempo máximo até ausência (µs) |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| `partida` | 9 | 71 | 129 | 35 | 35 | 29 | 19 |
| `reset` | 11 | 71 | 179 | 35 | 35 | 29 | 19 |
| `erro_i2c` | 9 | 71 | 129 | 54 | 35 | 29 | 19 |
| `perda_alimentacao` | 9 | 71 | 129 | 54 | 35 | 29 | 19 |
| `dma_antes_reset` | 10 | 71 | 154 | 36 | 30 | 29 | 14 |
| `dma_apos_reset` | 12 | 71 | 189 | 36 | 30 | 29 | 14 |
| `dma_antes_o2` | 13 | 71 | 202 | 36 | 30 | 29 | 14 |

As duas últimas colunas medem do pedido até a primeira confirmação independente, incluindo a incerteza de ambos os instantes. Em `perda_alimentacao` a alimentação já estava ausente ao pedir o corte. Os 19 µs representam o prazo observado para confirmar essa ausência. O registro não permite atribuir a queda ao comando.

Os exemplos de proteção não contêm limites de GPIO da placa. Nos [testes locais](test_offline.py), 14 de 100 combinações fictícias de três prazos atenderam às medições. O comparador recusa uma confirmação no instante exato do vencimento. Os tempos observados não medem o intervalo entre consultas do processador.

A [matriz de tempos](test_offline.py) conferiu 396 combinações de limites com estes mesmos registros. Vinte atenderam simultaneamente às restrições do controlador, aos limites documentados fictícios e às medições ajustadas. As outras 376 apresentaram divergências.

No erro de I²C, 19 µs transcorreram entre a falha e a entrada na parada simulada. Medir somente o tempo do controlador omitiria esse trecho. Os formatos anteriores continuam legíveis e contêm uma só confirmação do corte. O [guia](gpon/BANCADA.md) descreve as unidades e os registros independentes.

## GPON-10 · Reserva do cliente de estado no I²C0

O [adaptador opcional](gpon/rtl8290_status.c) resolve o canal pelo nó da árvore e reserva apenas o endereço `0x55` exigido pelo leitor. O endereço segue como hipótese para esta placa. O objeto compilado para MIPS ficou fora do monitor de RAM. A conferência das importações mostrou que o adaptador só usa as operações I²C de obtenção e devolução do barramento e de criação e retirada do cliente. As leituras continuam no controlador. A primeira conferência tentou localizar um símbolo externo para `fwnode_handle_put`. O kernel incorpora essa função diretamente. Corrigimos a verificação e testamos a devolução das referências.

O [teste do divisor](gpon/test_optical_route.c) conferiu o intervalo de 1 a 1.024, as duas extremidades inválidas, 1.026 razões fracionárias e os 128 endereços de sete bits. O [teste da rota](gpon/test_status_route.c) recusou 46 configurações inválidas no PC e outras 46 no MIPS emulado, incluindo o segundo mestre ativo e a mudança da referência. Ambos os testes passaram no PC com AddressSanitizer e UndefinedBehaviorSanitizer.

Na primeira execução do [barramento virtual](gpon/vm/guest_status_bus.h), o encerramento falhou depois do resumo. A referência do adaptador ainda pertencia ao próprio módulo que o convidado tentava remover. O código passou a liberar o cliente fora do RTNL após a retirada do controlador e antes da remoção do módulo. A segunda execução devolveu as referências ao valor inicial e terminou com `UF_ONU_VM_OK`.

O registro do segundo ensaio foi `statusbus=v1 refused=11 conflicts=2 released=3 bound=2 preflight=5 retained=2`.

* As 11 recusas incluem a ausência do adaptador, o nó do mestre em lugar do canal e parâmetros inválidos. As duas recusas adicionais de endereço ocupado preservaram o cliente existente.
* Houve duas associações do cliente ao controlador e cinco recusas antes da alimentação. A retirada foi bloqueada com o perfil preparado e com o serviço iniciado.
* As três liberações abrangem a retirada normal, a limpeza depois de um cliente removido externamente e o desligamento final. A retirada externa foi simulada antes da associação. O responsável pelo barramento ainda deve impedir remoções concorrentes durante o uso.

O reprocessamento reproduziu os cinco arquivos da segunda execução e recusou 12 alterações no resumo do barramento e dois consoles com falha. O teste ainda depende de medições para validar a rota, as frequências, os efeitos de habilitar o mestre e a semântica de cada leitura na placa.

## GPON-11 · Alimentação com GPIO e confirmação independente

O [controle opcional de alimentação](gpon/rtl9607c_supply_gpio.h) usa dois comandos e dois retornos de estado. O [processo de compilação](build.sh) gerou um objeto MIPS de 32 bits com as cinco operações de GPIO exigidas e confirmou que a imagem de monitoramento permaneceu idêntica. O código de acionamento continua fora dessa imagem. Os GPIO ópticos da placa permanecem reservados.

Os [testes de memória](gpon/test_supply_gpio.c) recusaram 40 configurações ou estados iniciais e completaram 64 ciclos em cada arquitetura, cruzando 16 combinações de polaridade e quatro atrasos. O teste também provocou 18 erros de leitura e seis retornos tardios. Um erro ao confirmar o bloqueio impede outra partida mesmo quando o pedido de corte funciona e uma leitura seguinte volta ao normal.

A primeira compilação do módulo do convidado falhou por colisão de nome com uma função de DMA. Após separar os nomes, duas execuções completas usaram o [chip GPIO virtual](gpon/vm/guest_gpio.h) pelo subsistema GPIO do Linux. A segunda acrescentou uma falha transitória de leitura antes de iniciar o controlador. Mesmo depois de nova confirmação da inibição, a tentativa de alimentar o modelo com o vínculo que falhou foi recusada.

| Execução com GPIO | Recusas iniciais | Pedidos de energia | Pedidos de corte | Pedidos de inibição | Leituras de alimentação | Leituras de inibição |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| 1 | 12 | 435 | 435 | 682 | 58592 | 56422 |
| 2 | 12 | 435 | 435 | 682 | 58531 | 56418 |

Os contadores de operações excluem o ensaio isolado da falha transitória. O controlador terminou as duas execuções com nova partida bloqueada após a falha proposital de confirmação do desligamento. Cada execução confirmou 352 ecos UDP, 14 consultas DNS, 11 rodadas de tráfego e quatro retomadas. As tabelas de tráfego e filas abaixo permanecem vinculadas à série original publicada para esta imagem. Os dois ensaios adicionais de GPIO foram comparados separadamente com os respectivos registros de recuperação.

Esses ensaios não determinam pinos, níveis elétricos, tempos reais ou independência dos sinais na UF-WIFI. Ainda faltam a confirmação da revisão, o intertravamento elétrico, a ligação ao transceptor, a aplicação do perfil na peça e a verificação da potência. O controle de alimentação não implementa liberação de TX.

## GPON-11 e GPON-12 · Tradução e releitura da calibração

Em 23 de dezembro de 2026, o [adaptador opcional](gpon/rtl8290_calibration.h) foi compilado para MIPS em objeto separado. As únicas referências externas desse objeto foram `memcmp`, `memcpy` e `memset`. O kernel passivo manteve o CRC `21d1b9a1`. O adaptador liga a interface de calibração ao controlador antes de reservar o cliente de estado. A alimentação, a inibição, a revisão e os limites de operação precisam de confirmação pelo responsável pela placa.

O [mapa do convidado](gpon/vm/calibration_map.h) distribuiu A0, A2, A4 e APC em oito trechos de quatro áreas voláteis. As duas primeiras áreas intercalam trechos de A0 e A2. Cada operação respeitou a página e o limite do destino. O [convidado](gpon/vm/guest_calibration.h) conferiu diretamente os 640 bytes, os 384 bytes não utilizados e a limpeza da cópia temporária. As escritas alcançaram somente a memória do modelo. O cliente I²C virtual permaneceu restrito às leituras de estado.

Na última partida simulada, o resumo `calmap=v1` registrou 52 escritas e 312 leituras. O controlador aplicou 640 bytes uma vez. Leu os quatro blocos na ordem direta e inversa em três momentos, totalizando 3.840 bytes lidos. Houve 730 verificações de revisão e proteção, duas ao validar os dados e duas por transferência bem-sucedida. Após a retirada, o convidado verificou o descarte do conteúdo das áreas voláteis.

As 14 falhas do QEMU incluíram seis mudanças de revisão, perda de confirmação de alimentação e inibição, prazo vencido, recusa do perfil e quatro falhas de transferência. Cada caso preservou a sessão anterior, impediu a partida e limpou a área temporária. O primeiro ensaio parou porque o roteiro ainda exigia 333 acionamentos da proteção. Após contabilizar as 14 falhas, as duas execuções completas confirmaram 347 naquele ponto. A rodada com associação direta teve 523 ciclos de alimentação e 821 pedidos de inibição.

O [teste em C](gpon/test_calibration.c) recusou 97 mapas e 16 tentativas de associação por arquitetura. Nas 730 posições de verificação, sete condições incorretas por posição produziram 5.110 recusas. Em 364 transferências, retornos curtos, excessivos ou com erro produziram 1.092 recusas. Cada um dos 640 bytes também foi alterado na origem após a aprovação, alterado na leitura ou omitido por um leitor que declarava sucesso.

A primeira compilação do teste com a nova associação detectou dois inicializadores incompletos. O teste passou após a correção. A instrumentação inicial não encontrou as bibliotecas do GCC e depois o vinculador padrão no ambiente isolado. O Clang com `ld.bfd` executou o teste com os três verificadores de memória, sem rede e com os fontes somente para leitura. A reprodução do console confirmou as oito saídas e recusou 11 alterações do resumo antes da gravação.

Esse modelo só serve para áreas voláteis que preservam os bytes recebidos. A identificação da peça, a equivalência dos campos, a calibração óptica, os níveis elétricos e a resposta do detector de perda de sinal continuam pendentes.

## GPON-13 e GPON-14 · Supervisão durante o reset

O [adaptador opcional](gpon/rtl9607c_lane.c) combina a observação da via com a confirmação de alimentação e bloqueio do controlador. Os limites das cinco fases usam o mesmo relógio de inicialização. Uma espera não pode estender o prazo original da partida. O objeto MIPS foi compilado em separado e a imagem passiva permaneceu idêntica.

O [teste em memória](gpon/test_lane.c) recusou dez falhas em cada uma de 28 observações e quatro falhas em cada uma de seis chamadas. Foram 304 recusas no PC e outras 304 no MIPS emulado. Em cada caso, repetir a chamada manteve o erro e a contagem de escritas. Somente o estado de espera O2 passou entre os 16 valores possíveis do MAC. No PC, o mesmo ensaio passou com AddressSanitizer e UndefinedBehaviorSanitizer, sem verificação de vazamentos nesse ensaio.

O [convidado Linux](gpon/vm/fixture.c) simulou sete problemas depois da mudança do relógio, do comando de reset, da liberação e da leitura final. Os casos cobrem perda de referência, de sincronismo, de isolamento, de alimentação ou de inibição, vencimento do prazo global e amostra antiga. Uma tentativa adicional terminou em O1. O controlador bloqueou as 29 partidas, preservou a causa, manteve a saída inibida, cortou a alimentação simulada e recusou nova partida na mesma associação. Quando a falha veio após o comando de reset, o bit continuou ativo.

Na primeira execução, o roteiro ainda esperava 304 ocorrências acumuladas antes de O2. A soma dos casos anteriores com os 29 novos resultou em 333 e interrompeu a conferência sem exportações. Essa contagem é independente das 304 recusas do teste em memória. Com o roteiro atualizado, a segunda execução confirmou `laneguard=v1 clock=7 assert=7 release=7 final=7 state=1` e terminou com `UF_ONU_VM_OK`. O reprocessamento reproduziu os cinco arquivos e rejeitou 11 alterações do resumo e dois consoles com falha.

Ainda faltam a identificação dos sinais reais, os prazos medidos, o controle de rajada, a recuperação após uma escrita de efeito incerto e a comparação dos enlaces de cobre na placa.

## GPON-15 · Supervisão do receptor e eventos simultâneos

O [adaptador opcional](gpon/rtl9607c_receiver.c) exige um perfil obtido por medição e uma fonte independente de referência, sincronismo, sinal, alarme do módulo e inibição de TX. Compara duas observações com as leituras da via, reset, estado óptico, recuperação de relógio (CDR) e controles de rajada. Confere a polaridade da interrupção do switch quando a rota está ativa. A verificação de tempo detecta uma operação atrasada, mas não interrompe uma leitura travada. O objeto MIPS ficou fora do monitor passivo.

O primeiro [teste no PC](gpon/test_receiver.c) detectou uma recusa tardia. A exigência de inibição mudou durante a primeira coleta e o código fez mais 26 leituras antes de devolver erro. Agora ele confere a janela de partida, a inibição, a supervisão e a rota ao retornar de cada coleta. Se a primeira confirmação for inválida, encerra a tentativa antes de ler o switch.

No PC e no MIPS emulado, cada execução cobriu 128 combinações sintéticas dos sete campos ópticos e de CDR. Nas 26 posições do barramento, simulou erro, ausência do valor, retorno positivo, resposta com todos os bits ativos e atraso. Houve 80 recusas nas duas confirmações e 66 alterações transitórias de um bit. O ensaio do receptor também passou no PC com AddressSanitizer e UndefinedBehaviorSanitizer, sem verificação de vazamentos nessa execução.

As duas execuções do [convidado](gpon/vm/guest_activation.h) produziram `receiver=v1 feedback=14 changed=8 polarity=1 threaded=3 polled=3`. A segunda usou a conferência imediata das condições de partida e da rota.

* A supervisão recusou 14 falhas das confirmações independentes, sete mudanças de nível ou configuração óptica e de CDR, uma de rajada e uma de polaridade da interrupção. Nos 23 casos, os dois eventos ficaram pendentes. A rotina não consumiu o histórico de subida nem de descida.
* LOS, LOF e LOM foram injetados apenas no histórico, com o estado atual normal. Em três entregas por IRQ e três consultas periódicas, o despachante reconheceu a GPON, preservou o evento de cobre, leu uma vez cada sentido e interrompeu a sessão em O2.
* Cada execução terminou com `UF_ONU_VM_OK`, 352 ecos UDP sem perda e quatro recuperações. Os cinco arquivos de cada execução puderam ser reproduzidos byte a byte. Onze alterações no resumo do receptor e dois registros de execução com falha foram recusados antes da exportação.

Essas simulações não identificam a pinagem, os níveis elétricos e o relógio da placa. A correlação física com a OLT e a LAN continua pendente.

## GPON-24 · Duas observações do estado do GEM

### GPON-24 e GPON-27 · Leitura do motor entre a retirada e a retomada do tráfego

O [adaptador do RX2](gpon/rtl9607c_rx2.c) capturou o início, os dois instantes de observação e o fim de cada leitura. O ensaio usou o motor virtual nas três recuperações com agendador integrado. As três amostras identificaram ONU-ID 42, Alloc-ID 1451, GEM 1724 e SIDs 53 e 87, com criptografia inativa conforme o serviço fictício. A recuperação inicial por perda de sinal usa outro caminho e fica fora desta tabela.

| Retomada do GEM | Sessão | Revisão | Geração | Primeira leitura em ns | Segunda leitura em ns | Duração total em ns |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| Alimentação | 177 | 4 | 255 | 213849896624 | 213849901399 | 23274 |
| Isolamento | 178 | 4 | 256 | 224266406104 | 224266410797 | 22380 |
| Supervisão | 179 | 4 | 257 | 234458439991 | 234458445268 | 24235 |

A duração total inclui a conferência das filas nas duas extremidades. Os tempos vêm do relógio da máquina virtual, que permaneceu sem suspensão. O [registro do motor](GEM-21d1b9a1.json) referencia o [tráfego](GEM-TRAFEGO-21d1b9a1.json) pelo SHA-256. Por sua vez, o tráfego identifica a [série de recuperações](GEM-RETOMADAS-21d1b9a1.zip). O [verificador](gpon/gem_history.py) compara cada sessão, vínculo e rota, além de conferir se toda a medição ocorreu depois da perda da rota anterior e antes da confirmação do novo caminho IP. A máquina virtual recusou três consultas com a IRQ anterior e três após a parada da fila. As dez exportações foram reproduzidas byte a byte. Doze capturas locais passaram na reprodução e as 132 combinações entre cabeçalhos e consoles de execuções distintas foram recusadas.

No PC e no MIPS emulado, o [teste do leitor](gpon/test_gem.c) inseriu atraso em cada uma das 32 operações. Em todos os pontos, uma unidade antes do prazo passou e o instante exato do prazo foi recusado sem saída parcial. A imagem passiva manteve o CRC32 `21d1b9a1`.

O [exemplo de comparação de três fontes](gpon/exemplo-serie-servico.json) usa outros tempos, inteiramente fictícios, e cobre uma reconfiguração e um novo registro. A OLT do QEMU representa o contrato de serviço simulado. Ainda faltam uma leitura independente da OLT de bancada, a indicação física do motor e a medição do erro de alinhamento dos relógios.

### Verificações do leitor e da reserva

O [leitor opcional](gpon/rtl9607c_gem.h) usa a reserva do [agendador](gpon/rtl9607c_qmap.h). Confere as filas, coleta a primeira indicação independente, lê o decodificador de RX e o GEM de TX em ordem direta e inversa, coleta a segunda indicação e confere novamente as filas. Cada indicação deve trazer a identificação completa da rota e um horário dentro da própria coleta. A geração e a concessão de VLANs precisam continuar válidas até o fim. Os dois valores diretos identificam o tráfego e o GEM. O estado observado vem do motor de dados. O [driver](gpon/rtl9607c_onu.c) compara esse estado com a oferta.

Os [testes do agendador](gpon/test_qmap.c) passaram a cobrir respostas sem valor nas 13 posições da consulta. Antes, um valor inicial igual a zero podia coincidir com o seletor esperado mesmo sem leitura. A verificação agora inicializa o campo com um valor incompatível. Cada arquitetura recusou 13 respostas vazias e 13 erros de leitura, sem alterar a saída.

No [teste do leitor](gpon/test_gem.c), o PC e o MIPS emulado produziram os mesmos resultados por arquitetura.

* Houve 512 leituras válidas para 128 pares de SIDs, com as filas fechadas e em serviço, nos dois estados conhecidos. O teste incluiu identificadores de valor zero e o GEM 4095.
* Em cada fase houve 160 recusas em 32 pontos de acesso, 60 alterações das observações ou do contexto e 18 falhas nos campos de RX e TX. Foram 476 recusas no total, além de seis entradas inválidas. As consultas preservaram o conteúdo anterior da saída em caso de erro e não fizeram escritas nos registradores.
* Os dois testes também passaram no PC com AddressSanitizer e UndefinedBehaviorSanitizer, com a verificação de vazamentos desativada. O objeto MIPS do leitor usou apenas `regmap_read` para acessar os registradores. Ele ficou fora da imagem passiva.

O [controlador virtual](gpon/vm/fixture.c) registrou `gemstatus=v1 pairs=60 queues=24 words=8 timestamps=6`. Houve 15 falhas na segunda observação em cada uma das quatro etapas. Após a programação, após a conferência com admissão fechada, após a publicação e durante a revalidação, a geração recusada permaneceu inválida. Em uma rota ativa, o [dispositivo simulado](gpon/vm/tables.h) também injetou 24 erros de leitura de filas, quatro erros e quatro mudanças nos campos diretos e seis horários ausentes ou fora da coleta. A consulta seguinte passou sem nova programação da CAM ou das filas.

O QEMU concluiu 11 rodadas, 352 ecos UDP sem perda, 14 consultas DNS e quatro recuperações. O reprocessamento reproduziu os cinco arquivos de tráfego, recuperação, filas, GMAC e agendador byte a byte. O [verificador](gpon/test_vm.py) recusou dez alterações no resumo e dois registros de falha antes de exportar os dados do GMAC e do agendador.

Faltam a fonte física independente, a medição do tempo máximo da operação e a comparação com a OLT da bancada. O limite de cinco segundos do convidado vale somente para a emulação. A verificação do prazo detecta um retorno tardio, mas não interrompe uma transação travada.

## GPON-25 · Contadores das duas pontas

O [convidado](gpon/vm/guest_path.h) lê os pacotes, erros e descartes de RX e TX nas interfaces de base `pon0` e `ufwan0` do Linux. Durante um teste sem etiqueta, o par muda de espaço de rede. Nos testes com VLAN, a interface de base continua no espaço original. O [par simulado](gpon/vm/fixture.c) conta a entrega ao anel de entrada e a recepção pelo Linux. O núcleo já registra descartes na fila de recepção.

* Na primeira execução, o DMA registrou 222 recepções na terceira rodada e as duas pontas registraram 221 pacotes nesse sentido. Na quinta, o DMA registrou 221 e o par transmitiu 220 no intervalo observado. Os testes de aplicação passaram, mas o reprocessamento recusou os contadores.
* Na segunda execução, o código deixou de contar em duplicidade um possível descarte na fila do Linux. Na terceira rodada, a transmissão do par ainda avançou 248 pacotes e o DMA registrou 249 recepções. A exportação foi recusada.
* Na terceira execução, a coleta leu cada par antes e depois dos contadores de DMA. O código exige a mesma geração, duas leituras iguais e nenhum descritor pendente. Se as leituras se alterarem, há até dez tentativas para obter uma amostra estável. Uma troca do vínculo encerra a coleta. O [teste local](gpon/test_monitor.py) conferiu oito casos, incluindo mudança persistente e resposta truncada.

A execução corrigida teve **2543 pacotes de subida e 2481 de descida** no conjunto das 11 rodadas. Na subida, TX de `pon0` coincidiu com RX de `ufwan0` e com o número de descritores concluídos. Na descida, TX de `ufwan0` coincidiu com RX de `pon0` e com os quadros admitidos. Nenhum contador de erro ou descarte avançou dentro das janelas. As contagens incluem tráfego de controle. A tabela de vazão deste relatório provém da execução anterior incluída no kit.

O [verificador](gpon/endpoint_history.py) associa as 44 leituras ao CRC da imagem e ao SHA-256 do JSON de tráfego, que identifica o ZIP da mesma execução. Os seis arquivos foram reproduzidos byte a byte. A ausência de cada uma das 44 leituras e 11 indicações de erro impediram a exportação. O primeiro ensaio de posição continha uma linha extra antes da consulta DNS. Corrigimos o teste para inserir a linha entre a consulta e a leitura final, dentro do intervalo verificado. Os 17 testes de reprocessamento passaram. O comando `--pontas-qemu` também recusou três combinações de arquivos de execuções diferentes.

Os arquivos locais da coleta corrigida ficam em `work/onu-vm/protection/`, separados dos exemplos do kit. O arquivo de contadores tem 5.492 bytes e SHA-256 `1828416d5a390c46e8eaabc0f8a2fee14948ca99174ab5bfb4cd14d5c65c8e91`. Para repetir a comparação a partir da raiz do projeto, use os três arquivos da execução `ends3`.

```sh
p=work/onu-vm/protection
python3 -B scripts/check_backlog.py --pontas-qemu "$p/ends3-endpoints.txt" "$p/ends3.json" "$p/ends3-recoveries.zip"
```

Esses números descrevem exclusivamente os dispositivos virtuais. A bancada precisa de metas, uma referência na LAN e contadores das interfaces físicas coletados no mesmo intervalo.

### GPON-25 · Carga TCP e segmentos sem dados

O [coletor de contadores](gpon/uf_tcp_stats.h) lê `TCP_INFO` nos dois sockets da conexão de teste. No QEMU sem agregação de segmentos, as contagens de saída de uma ponta coincidiram com as de entrada da outra. Cada rodada usa a mesma conexão desde a medição inicial, após a abertura, até a leitura final, antes do fechamento. A leitura intermediária separa a transferência sequencial da simultânea. O programa espera a confirmação dos dados antes de fechar cada intervalo. O tempo de carga mede o envio e a entrega pela aplicação e exclui a espera adicional pelas confirmações.

Os totais abaixo vêm de uma execução específica de 11 rodadas em `pon0`, `pon0.600` e `pon0.303`. A soma das durações de carga serve de denominador para a taxa útil em cada linha. No envio simultâneo, os dois sentidos compartilham o mesmo intervalo.

| Modalidade TCP | Sentido | Bytes úteis | Bytes repetidos | Segmentos com dados | Segmentos sem dados | Tempo de carga em ns | Taxa útil em kbit/s |
| --- | --- | ---: | ---: | ---: | ---: | ---: | ---: |
| Sequencial | subida | 360448 | 0 | 253 | 253 | 82798574 | 34826 |
| Sequencial | descida | 360448 | 0 | 253 | 253 | 15217070 | 189496 |
| Simultânea | subida | 1441792 | 0 | 1056 | 257 | 100180154 | 115135 |
| Simultânea | descida | 1441792 | 0 | 1056 | 193 | 100180154 | 115135 |

Cada sentido entregou 1.802.240 bytes úteis. O campo de segmentos com dados inclui eventuais repetições. Os segmentos sem dados foram contados pela diferença entre o total de segmentos e os segmentos com carga. A diferença entre os contadores do DMA e os desse intervalo inclui outros pacotes, como ARP, UDP e a abertura da conexão. O ensaio não mede a capacidade física do enlace.

A [tabela por rodada](TCP-MEDICOES-21d1b9a1.csv) reproduz as 44 medições do [registro das pontas](TCP-PONTAS-21d1b9a1.txt) no formato v5, cruzadas com o [tráfego](TCP-TRAFEGO-21d1b9a1.json) e as [quatro recuperações](TCP-RETOMADAS-21d1b9a1.zip) da mesma execução. As medições TCP dessa rodada foram reconstruídas a partir do console original. As versões anteriores das pontas continuam legíveis e não fornecem essas contagens.

Uma segunda execução gerou o formato v5 diretamente. A carga útil permaneceu em 1.802.240 bytes por sentido, sem retransmissões. Os totais de segmentos sem dados passaram para 559 na subida e 395 na descida. Os dez arquivos exportados coincidiram byte a byte com a reprodução dessa segunda execução. Cada ensaio tem sua própria linha no [histórico](TENTATIVAS-21d1b9a1.csv).

O [teste em memória](gpon/test_tcp_stats.c) recusou 48 combinações inconsistentes e quatro entradas inválidas no PC e no MIPS emulado. O [teste de reprodução](gpon/test_replay.py) alterou individualmente os nove contadores de cada uma das 44 medições e confirmou a recusa das 396 mudanças. Também injetou uma retransmissão coerente em cada medição e confirmou o cálculo da taxa com os bytes úteis.

## GPON-26 · Acesso HTTPS pela LAN durante interrupções

O módulo de teste aplicou o [filtro opcional](gpon/onu-management.patch) a 120 quadros sintéticos de IPv4 e ARP, nos dois sentidos. A conferência incluiu tráfego sem tag, VLAN 600 no quadro e tag em metadados, com dados lineares e fragmentados na memória. O filtro aceitou os 24 controles e recusou os 96 casos de origem ou destino na rede de administração, cabeçalho curto ou formato inválido. O vínculo MIPS separado contém o filtro. A imagem passiva manteve o CRC32 21d1b9a1.

Na primeira execução, o cliente recusou a identidade IPv4 do certificado. A reprodução local com o gerador MIPS mostrou um campo de endereço de 16 bytes para 192.168.58.1. A verificação do IP permanece pendente. Na segunda, o cliente validou o nome de teste, mas a leitura terminou antes de receber a página completa. A cópia do HTML tinha permissão 0700. Depois de restaurar o modo 0644 do arquivo original, o [cliente](gpon/vm/guest_https.h) validou o nome de teste, a resposta HTTP 200 e os 664 bytes em cada consulta. O servidor MIPS usou um certificado temporário para `uf-wifi-ram`, com conexão direta a 192.168.58.1 através da LAN virtual.

| Falha do serviço | Antes em ns | Durante em ns | Depois em ns |
| --- | ---: | ---: | ---: |
| Sinal | 1971124526 | 759702447 | 268881895 |
| Alimentação | 512469707 | 643377780 | 465097675 |
| Isolamento | 433862927 | 648377515 | 423130923 |
| Supervisão | 406592879 | 546431057 | 472870942 |

Cada intervalo começa antes da criação do espaço de rede do cliente e termina após a leitura da página. Inclui a configuração da LAN, oito datagramas UDP por sentido e a consulta HTTPS. Os tempos dependem do escalonamento do QEMU. O [registro v6](HTTPS-PONTAS-21d1b9a1.txt) está associado ao [tráfego](HTTPS-TRAFEGO-21d1b9a1.json) e às [quatro recuperações](HTTPS-RETOMADAS-21d1b9a1.zip) da mesma execução. As 12 amostras verificam a página estática. Acesso autenticado, disponibilidade contínua, isolamento no switch físico, IPv6 e outros encapsulamentos estão fora desta medição.

## GPON-26 · Rotas antes e depois da concessão

O [leitor IPv4](gpon/uf_ipv4_route.h) consulta o kernel por destino, sem indicar a interface nem a origem. Primeiro consulta o par de dados e depois o DNS. Repete em ordem inversa. Com o serviço ativo, as quatro respostas devem indicar a interface PON e o endereço esperado na tabela principal. O par é diretamente conectado. O DNS pode ser direto ou usar o próximo salto informado. Para confirmar a retirada, todas as respostas precisam devolver `ENETUNREACH` com a consulta original completa. Um erro de leitura deixa o resultado inconclusivo.

A primeira compilação encontrou dois cabeçalhos chamados `route_check.h`. O leitor IPv4 passou a se chamar `uf_ipv4_route.h`. O teste de seleção da via óptica voltou a compilar e rejeitou 30 divergências. O [teste de rotas](gpon/test_route.c) recusou 104 respostas malformadas e 64 falhas de consulta tanto no PC quanto no MIPS emulado. No PC também passou com os sanitizadores de memória e comportamento indefinido. O [executável MIPS](gpon/uf-route.c) é produzido à parte, fora da imagem de RAM.

Em três execuções, o convidado conferiu o caminho antes e depois das 14 consultas DNS de cada execução, incluindo a renovação. Durante as quatro falhas, confirmou a ausência de rotas para os dois destinos. O [ensaio](gpon/vm/verify.sh) instalou e removeu uma rota temporária de cada vez pela administração, primeiro para o par e depois para o DNS. Repetiu a sequência antes da primeira concessão e em cada interrupção. Nas duas últimas execuções a versão nativa da ferramenta distinguiu explicitamente essas dez divergências de uma falha de leitura. Também aceitou os dois caminhos válidos do DNS e recusou cinco configurações divergentes.

O ensaio cobre o IPv4 na tabela principal do Linux virtual. Ainda falta verificar o perfil contratado, a seleção de rota na placa e a exposição da administração e do LuCI a partir da rede de serviço. O [guia de preparação](../PREPARO.md) descreve as entradas e os códigos de saída.

## GPON-27 · Recepção compartilhada nas quatro interrupções

No terceiro ensaio de rotas o [receptor simulado](gpon/vm/guest_ingress.h) preparou um quadro da sessão em uso antes de cada falha. Após a retirada, concluiu o descritor e aguardou a nova sessão antes de processar a fila. O marcador da geração anterior é usado apenas pelo teste. O controlador decide com base nos descritores que já estavam prontos na troca de vínculo.

* Em cada falha o receptor recusou uma sondagem PON com o serviço inativo e passou um quadro Ethernet ao Linux. Deixou pendentes o quadro PON atrasado e outro quadro Ethernet.
* Após cada nova concessão, o processamento normal da fila descartou o quadro PON atrasado e entregou o segundo quadro Ethernet à pilha do Linux. Os dois descritores voltaram ao anel sem nova admissão PON nessa janela.
* O saldo foi de quatro descartes tardios, além dos 60 do ensaio anterior de troca de vínculo na mesma inicialização, e oito quadros Ethernet encaminhados ao Linux. A entrega na outra ponta da LAN, a interrupção total de energia e o comportamento do DMA físico continuam pendentes.

As 11 rodadas de tráfego registraram 2515 pacotes de subida e 2517 de descida nas duas interfaces e no DMA, com 352 ecos UDP de 352. O reprocessamento reproduziu os cinco arquivos de tráfego, recuperações, filas, agendador e GMAC. Na [exportação das interfaces](gpon/endpoint_history.py), a versão v3 preservou os dados da v2 e acrescentou quatro linhas conferidas com os contadores de recepção do ZIP. A v1 contém apenas as leituras das duas pontas. A v2 também registra rotas e caminhos alternativos.

O teste removeu, duplicou e alterou a versão de cada um dos 28 registros de rotas, execução da ferramenta e recepção. As 84 alterações impediram a exportação sem deixar arquivos parciais. A verificação também recusou três combinações de arquivos de execuções diferentes. Para conferir o conjunto local desta execução, a partir da raiz do repositório, use o comando abaixo. Os arquivos de trabalho desta execução ficam fora do kit distribuído.

```sh
p=work/onu-vm/protection
python3 -B scripts/check_backlog.py --pontas-qemu "$p/fib3-checked-endpoints.txt" "$p/fib3.json" "$p/fib3-recoveries.zip"
```

### Tráfego UDP na LAN durante a retirada da PON

O [par Ethernet virtual](gpon/vm/fixture.c) usa a interface `uflan0` em um espaço de rede separado. O [programa de teste](gpon/vm/ip.c) envia dados por UDP até a aplicação em `ufpeer0`. A entrada passa pelo anel de recepção compartilhado. O retorno usa um enlace de software no módulo convidado. A retirada da PON mantém o processamento da LAN ativo. A pausa para concluir o descritor antigo ocorre imediatamente antes da reativação.

Em cada falha houve uma medição antes da retirada, outra sem serviço e a última após a nova concessão. Cada medição alternou quatro datagramas de 64 bytes e quatro de 1.472 bytes por sentido, com um marcador próprio. As duas aplicações compararam os tamanhos e o conteúdo. Os doze intervalos de 10 ms após as trocas terminaram sem datagrama extra nos dois sockets. O vínculo e os contadores de recepção da PON permaneceram iguais nas leituras que cercaram cada troca.

**Resultado virtual** — Foram entregues 96 datagramas e 73.728 bytes de carga útil por sentido. As 11 rodadas da PON na mesma execução confirmaram 352 ecos UDP, 14 consultas DNS e as quatro retiradas. As amostras da LAN demonstram entrega nos instantes observados. A continuidade entre amostras, a transmissão DMA do GMAC e os conectores da placa exigem medição própria.

O pacote adicional `REDE-QEMU-21d1b9a1.zip` reúne as seis exportações desta execução, um guia e o manifesto `SHA256SUMS`. Ele tem 8.412 bytes e SHA-256 `05d0b404f1b422b1d7c70905f2646aff557c7cd706feb84cdd1236aa2414f201`. A conferência em uma pasta temporária confirmou os sete hashes do manifesto e a correspondência dos três arquivos de rede. O kit de RAM permanece separado.

O arquivo de interfaces v4 contém 84 linhas. O verificador confere a posição de cada troca no log, a sequência dos horários e os intervalos das rodadas IP. As versões anteriores continuam legíveis com sua cobertura original. O reprocessamento preservou os registros de interfaces da v3 e reproduziu os cinco demais arquivos. O teste negativo recusou 72 alterações sem saída parcial e três combinações entre execuções.

```sh
p=work/onu-vm/protection
python3 -B scripts/check_backlog.py --pontas-qemu "$p/lan1-checked-endpoints.txt" "$p/lan1.json" "$p/lan1-recoveries.zip"
```

## GPON-19 · Do perfil solicitado à medição virtual

A [ficha de exemplo](gpon/exemplo-perfil-olt.json) descreve uma OLT fictícia. O [verificador](gpon/olt_profile.py) comparou o plano com a sequência OMCI, a tabela de filas do convidado e as leituras arquivadas. A sequência de 13 pedidos testa a estrutura do serviço e deixa a leitura da MIB parcial. Ela é independente das mensagens da sessão que produziu as medições. O método de registro é uma hipótese do exemplo. O perfil contratado, a autenticação e o cadastro da ONU na OLT física continuam sem confirmação.

Em PC e MIPS emulado, o seletor em C e o planejador em Python concordaram nas 22.528 ofertas de cada arquitetura. Foram 16.384 pares de SIDs, 4.096 valores de VLAN e 2.048 combinações de posição, fila local e regra de Alloc-ID. As 1.005 ofertas aceitas em cada execução concordaram na rota, posição, tipo de tráfego e seletores. Os testes usaram a tabela virtual, sem acessos aos registradores da placa.

A tabela usa as exportações de referência. A rodada 2 foi a primeira concessão DHCPv4 na VLAN 600. Os horários das três rodadas da primeira reserva e das consultas DNS ficaram entre a publicação e a parada das filas. A geração seguinte começou após a parada. As metas fictícias usam MTU de 1.500 bytes, pelo menos 1.000 kbit/s em cada sentido, nenhuma perda de eco e RTT p95 de até 300.000 µs. O teste compara os inteiros originais antes de arredondar as taxas.

| Perfil simulado da OLT | Resultado |
| --- | ---: |
| Campos em branco no modelo | 37 |
| Pedidos OMCI no plano | 13 |
| Linhas lidas e disponíveis na MIB | 1 de 10 |
| Rota prevista e observada | 2 e 2 |
| Posição do T-CONT | 17 |
| Fila física de subida simulada | 75 |
| Seletor de descida | 2 |
| Geração | 9 |
| Rodada DHCPv4 | 2 |
| Consultas DNS | 4 |
| MTU IPv4 em bytes | 1500 |
| Ecos UDP perdidos e enviados | 0 de 32 |
| RTT p95 em ns | 98144 |
| Bytes TCP por sentido | 32768 |
| Subida em ns | 8717362 |
| Descida em ns | 1194862 |

Em uma verificação separada, o PC releu três pares de cabeçalho e console de execuções anteriores. Um caminho relativo com `..` impediu a comparação inicial com o caminho absoluto do cabeçalho. Depois de resolver o caminho, cada par reproduziu seus próprios arquivos de tráfego, filas e recuperações. O verificador recusou as seis combinações cruzadas. Os tempos variam entre execuções, mesmo quando o número de geração se repete.

## GPON-17 e GPON-18 · Controle do SID de gerenciamento

O [novo registro do agendador](AGENDADOR-OMCC-21d1b9a1.txt) preserva as quatro gerações e os totais de dados da versão anterior. Ele acrescenta as transições observadas no switch virtual e o retorno independente do motor de TX. O [adaptador RX2](gpon/rtl9607c_rx2.c) exige uma fonte de comando e uma leitura independente de admissão e ociosidade. Na simulação, o SID 64 de gerenciamento divide a palavra de controle com os SIDs 87 e 88 de dados.

| Controle do SID de gerenciamento | Total |
| --- | ---: |
| Configurações recusadas antes da reserva | 11 |
| Conflitos de fila recusados | 1 |
| Aberturas no seletor do SID | 30 |
| Fechamentos no seletor do SID | 30 |
| Comandos de dados com o SID de gerenciamento ativo | 188 |
| Comandos de dados com o SID de gerenciamento inativo | 15 |
| Comandos de dados sem efeito | 1 |
| Recusas do controle TX | 12 |
| Interrupções do controle TX | 6 |
| Falhas com TX ativo | 4 |
| Reservas mantidas até a confirmação | 2 |
| Aberturas confirmadas pelo motor | 29 |
| Fechamentos confirmados pelo motor | 29 |

O simulador aceitou uma abertura no registrador sem admitir o canal no motor. Isso explica os 30 ciclos do bit e os 29 do motor. Em dois casos de parada incerta, o controlador manteve a reserva até a confirmação independente. No canal de dados houve 203 comandos, dos quais 202 mudaram a admissão. Uma escrita de dados sem efeito foi injetada separadamente. As 101 aberturas e os 101 fechamentos preservaram o bit de gerenciamento.

O [teste em memória](gpon/test_qmap.c) percorreu 128 SIDs e 32 posições do T-CONT por arquitetura. No PC e no MIPS emulado, 4.064 combinações admitiram a rota e 32 foram recusadas por alcançar a fila especial 127. O teste também identificou 12 conflitos, 46 falhas de acesso ou retorno e duas escritas sem efeito. No PC, a execução com Clang passou com AddressSanitizer, UndefinedBehaviorSanitizer e LeakSanitizer.

### Ocorrências durante a validação

1. Na primeira execução, o cliente DHCP perdeu a concessão antes da renovação esperada. O convidado falhou. As duas repetições renovaram o endereço sem mudança nos prazos. A causa inicial permanece em aberto. O diagnóstico identificou um pedido direto e três em difusão antes da perda inicial. Com cinco registros completos, a sequência do cliente coincidiu com as observações do servidor. A remoção, a duplicação e a alteração individual das sete mensagens do cliente na terceira execução produziram 21 recusas.
2. A segunda execução encerrou o convidado com sucesso. O verificador esperava 192 escritas com o SID ativo e observou 188. A estimativa usava apenas o primeiro marco do agendador. A terceira execução mediu as escritas nos dois estados e confrontou a soma com as transições de dados e a escrita descartada.
3. Um teste de versão incompatível deixou o marcador intacto ao procurar a versão anterior. O teste passou a ler a versão presente antes de alterá-la. Os 48 testes de reprodução passaram. As nove exportações da terceira execução coincidiram byte a byte na reprodução. A comparação com o perfil fictício da OLT aceitou quatro pares originais de cabeçalho e console e rejeitou os 12 pares trocados.

O ensaio incluiu 14 respostas agendadas no OMCC e 84 descritores em cada sentido no inventário. O mapa, os identificadores, a função elétrica do bit e a reserva física da fila ainda exigem confirmação na revisão da placa. A imagem passiva permaneceu com CRC32 `21d1b9a1`.

## GPON-28 · Conferência do registro de Wi-Fi

O [verificador de Wi-Fi](wifi_record.py) lê só o arquivo local e a referência da imagem de RAM. O [exemplo fictício](gpon/exemplo-wifi.json) separa o AP com uma LAN do repetidor WDS sem cabo. Nos dois modos há três fases com confirmação de associação, DHCP externo, DNS e tráfego do mesmo cliente. A interrupção vai da queda ao retorno do enlace ou do AP. A retomada vai desse retorno até a confirmação dos dois sentidos. A unidade dos quatro contadores é o pacote de teste.

| Wi-Fi fictício | Fase | Limite (ms) | Interrupção (ms) | Retomada (ms) | Recebidos na subida | Perdidos na subida | Recebidos na descida | Perdidos na descida |
| --- | --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| AP | Inicial | 5000 | — | — | 64 | 0 | 64 | 0 |
| AP | Após o enlace | 5000 | 2000 | 1500 | 64 | 0 | 63 | 1 |
| AP | Após o AP | 5000 | 3000 | 2200 | 64 | 0 | 64 | 0 |
| WDS | Inicial | 5000 | — | — | 64 | 0 | 64 | 0 |
| WDS | Após o enlace | 5000 | 2000 | 2150 | 63 | 1 | 63 | 1 |
| WDS | Após o AP | 5000 | 3000 | 2850 | 62 | 2 | 64 | 0 |

Os [11 testes](test_wifi_record.py) conferiram a decisão de escopo, o vínculo com a imagem, a ordem das fases, as perdas, as duas formas de retomada e a restauração do rádio desligado. Uma dispensa justificada produz uma lista vazia de ensaios. Um escopo indefinido continua pendente. O limite de 5.000 ms é fictício. O arquivo não comprova associação por rádio, suporte a WDS ou a decisão de incluir Wi-Fi na entrega.

## GPON-29 · Tentativas registradas

O [histórico desta rodada](TENTATIVAS-21d1b9a1.csv) contém 283 registros para os 29 itens. A [matriz por item, versão e ambiente](MATRIZ-21d1b9a1.csv) conserva as falhas ao lado das repetições bem-sucedidas. As 238 aprovações se limitam às condições simuladas. As cinco verificações inconclusivas no PC precisam de identificação do transceptor, confirmação do perfil da OLT, montagem da bancada e definição do escopo da autenticação adicional e do rádio.

| Ambiente de teste | Aprovado | Falhou | Inconclusivo | Não aplicável |
| --- | ---: | ---: | ---: | ---: |
| PC | 110 | 24 | 5 | 0 |
| MIPS emulado | 39 | 0 | 0 | 0 |
| QEMU | 89 | 16 | 0 | 0 |

Na primeira execução do QEMU, a leitura de `onu_binding` devolveu `EBUSY` durante a troca de endereços. O [driver](gpon/rtl9607c_onu.c) usa uma tentativa de obter o bloqueio RTNL para evitar esperar pela remoção da interface durante a leitura de sysfs. A sequência parou. Nenhum dado dessa execução parcial entrou nos arquivos de tráfego, filas ou recuperação.

O [leitor do convidado](gpon/vm/guest_status.h) agora repete apenas a primeira leitura de atributos de estado predeterminados quando recebe `EBUSY` sem dados. Permite até dez tentativas com intervalos de 10 ms. O [teste em memória](gpon/test_guest_status.c) confirmou o limite e a recusa de linhas incompletas, vazias, múltiplas ou com bytes nulos. Um erro ao abrir ou fechar o arquivo também encerra a consulta. As comparações de conteúdo e geração continuam obrigatórias. Nenhuma escrita ou operação de diagnóstico é repetida.

O [modelo dos 29 itens](../TENTATIVAS.csv) contém os critérios de aceite e os dados esperados. Os campos de resultado estão vazios. O [verificador](../scripts/check_backlog.py) mantém separados os totais por ambiente e resultado. Uma tentativa aprovada em simulação não encerra um requisito físico.

### Conservação dos registros do QEMU

O redirecionamento externo de uma nova execução substituiu o log temporário de um ensaio anterior antes de o [programa](gpon/test_vm.py) recusar os caminhos de saída repetidos. O console anterior não foi recuperado. A comparação do JSON e do ZIP preservados, da versão `bd2e7550`, confirmou o vínculo e as 11 rodadas com 352 ecos UDP. Esses dados não entram nas medições da versão atual.

A opção `--capture` cria uma pasta exclusiva para `host.log` e `console.log`. O último arquivo permanece disponível mesmo se o ensaio parar antes da exportação. O [reprocessamento](gpon/test_replay.py) exige a conclusão do convidado, o caminho original e o CRC da imagem verificada. Os dois arquivos ficam no PC, fora do kit. Use caminhos novos para cada execução e evite redirecionar a saída sobre um arquivo existente.

Na repetição anterior à matriz de OMCI, os seis arquivos gerados por `--replay` coincidiram byte a byte com as saídas originais. Quatro tentativas com destinos repetidos ou opções incompatíveis preservaram os registros. A conferência também recusou 11 alterações do resumo de gestão de TX e um console anterior, sem gerar saídas parciais.

## GPON-18 e GPON-24 · Estado dos motores de dados por SID

O [leitor opcional](gpon/rtl9607c_data_feedback.h) verifica a rota da reserva, lê uma palavra do GMAC com os dois SIDs e os quatro sinais dos motores, e consulta a reserva de novo. A amostra só é entregue quando as duas leituras de sessão, revisão, geração e rota coincidem dentro do prazo. O agendador ainda confere a associação ao T-CONT e os seletores do switch. O estado de criptografia continua a exigir uma leitura independente do GEM.

No PC e no MIPS emulado, o [teste](gpon/test_rx_ring.c) conferiu por arquitetura 128 × 128 pares de SIDs, com 16 combinações de sinais e 16 de polaridades. Houve 4.194.304 leituras válidas e 229.376 recusas ao mudar um dos 14 bits de identificação. O teste também recusou 23 entradas inválidas, cinco leituras com falha e 38 falhas nas duas consultas da reserva. As saídas permaneceram intactas nos erros. O ensaio passou no PC com AddressSanitizer, UndefinedBehaviorSanitizer e LeakSanitizer.

O [convidado](gpon/vm/guest_data_feedback.h) usou o leitor integrado nas retomadas após perda de alimentação, isolamento e supervisão. A primeira execução recusou oito perfis e 16 falhas por retomada em cada uma das duas consultas, filas e GEM. Na segunda, o convidado também variou os quatro sinais com o serviço ativo e após a parada, antes da remoção das tabelas. Em cada retomada aceitou os quatro estados de ocupação com RX e TX abertos e recusou os 12 estados sem admissão completa. Após a parada, só aceitou os dois motores fechados e ociosos. Os outros 15 estados mantiveram a saída anterior.

O [registro do agendador v3](AGENDADOR-DADOS-21d1b9a1.txt) pertence à segunda execução. Ele conserva as quatro gerações e os totais das tabelas anteriores. A reserva interrompida antes da primeira escrita também foi devolvida. Por isso houve quatro devoluções para três ciclos completos. A conferência das nove saídas e a reprodução em arquivos novos coincidiram byte a byte com a captura.

| Retorno do motor de dados | Total |
| --- | ---: |
| Perfis do agendador recusados | 24 |
| Pedidos com vínculo antigo recusados | 7 |
| Recusas por contenção | 1 |
| Reservas interrompidas antes da escrita | 1 |
| Reservas obtidas | 4 |
| Reservas devolvidas | 4 |
| Serviços com leitura de GEM | 3 |
| Perfis de leitura do motor recusados | 8 |
| Falhas na consulta das filas | 48 |
| Falhas na consulta do GEM | 48 |
| Ciclos com RX e TX observados | 3 |
| Estados recusados após parada | 45 |
| Estados de repouso confirmados | 3 |
| Estados aceitos com o serviço ativo | 12 |
| Estados recusados por perda de admissão | 36 |

O perfil usa um endereço fictício e um limite de cinco segundos exclusivo do QEMU. A revisão da placa ainda exige evidência de leitura atômica, mapeamento dos sinais, duração da coleta e permanência das identificações até a devolução. A RAM passiva manteve o CRC32 `21d1b9a1`.

## GPON-17, GPON-18 e GPON-27 · Espera pela parada das filas de dados

O [agendador](gpon/rtl9607c_qmap.h) permite aguardar o fim dos acessos com um prazo contado desde antes de fechar TX e RX. Os dois comandos são tentados uma vez cada. Se ambos os motores já estiverem ociosos, a rotina termina sem esperar. Se houver atividade, exige duas leituras consecutivas de repouso separadas pelo intervalo configurado. A cada leitura confere a geração, a rota, a admissão, a associação ao T-CONT e os seletores do switch. O provedor confere a parada de novo antes de retirar as tabelas.

No [teste](gpon/test_qmap.c) de cada arquitetura, PC e MIPS emulado, passaram 2.048 sequências de RX e TX e 84 verificações no limite do prazo. Houve 42 falhas de consulta, 39 leituras incompletas, cinco perfis inválidos, 26 mudanças durante a observação, seis interrupções da espera, dez vetos da proteção e dois casos de atividade persistente ou tardia. Um erro de consulta, inclusive `-EBUSY`, impede a devolução. O ensaio no PC passou também com AddressSanitizer, UndefinedBehaviorSanitizer e LeakSanitizer.

O [convidado](gpon/vm/guest_data_feedback.h) simulou atraso de RX, atraso de TX e atividade nos dois sentidos em três paradas. Na terceira, uma leitura indicou repouso antes de a atividade retornar. A reserva e as entradas de alocação e de porta permaneceram presentes durante as 13 observações. O [histórico v4](AGENDADOR-PARADA-21d1b9a1.txt) preserva os totais anteriores e acrescenta a tabela abaixo. Cada ciclo começa com uma leitura e acrescenta uma por intervalo. Das sete leituras de repouso, seis formaram os três pares finais.

| Parada das filas de dados | Total |
| --- | ---: |
| Perfis com prazos inválidos recusados | 5 |
| Paradas com espera | 3 |
| Leituras com RX ou TX ocupado | 6 |
| Leituras com ambos em repouso | 7 |
| Intervalos de espera | 10 |
| Retornos à atividade após repouso | 1 |

O intervalo de 1 ms e o prazo de 5 s são exclusivos do convidado. Com os dois parâmetros em zero, a verificação continua imediata. A espera precisa caber na janela de supervisão vigente ou ocorrer com a via desligada. O prazo impede aceitar amostras atrasadas e não interrompe uma chamada travada. Faltam medir os tempos e correlacionar os bits com o último acesso DMA da placa. O CRC32 da imagem passiva permaneceu `21d1b9a1`.

## GPON-18 · Agendador de filas no QEMU

### GPON-18, GPON-19 e GPON-24 · Vínculo do agendador ao controlador

O [adaptador opcional](gpon/rtl9607c_rx2.c) liga a reserva de RX2 ao dispositivo inferior e ao mapa do switch. Antes de preparar a alimentação, valida a tabela inteira e copia as rotas e os pares de seletores. O controlador recebe as operações de reserva, publicação, parada e devolução e os dois leitores de filas e GEM. O dispositivo fornece a arbitragem, a observação dos motores, a admissão de descida e a indicação independente do GEM.

No PC e no MIPS emulado, o [teste de reserva](gpon/test_qmap.c) exercitou a disputa sem efeito e a perda de validade da oferta antes e depois da reserva. Em cada arquitetura, duas falhas ao reservar, três ao devolver antes da escrita, três ao devolver após a restauração, uma escrita sem efeito e uma retirada em quarentena impediram nova utilização. No PC, os testes das filas e do GEM passaram com AddressSanitizer, UndefinedBehaviorSanitizer e LeakSanitizer. A compilação MIPS resolveu a referência de `uf_rx2_attach_queues` no objeto opcional. A imagem de RAM manteve 4.138.919 bytes e CRC `21d1b9a1`.

A primeira compilação do [comparador em C](gpon/test_queue_profile.c) parou porque o dispositivo alternativo do teste estava sem uso. A versão corrigida exige que cada rota recuse esse dispositivo. Nas duas arquiteturas, as três rotas e os doze campos dos seletores coincidiram com o [perfil fictício](gpon/vm/queue-profile.json). O [comparador de arquivos](gpon/queue_profile.py) também verifica as rotas inativas, a geração e a drenagem do ciclo. Para os dados da geração 9, identificou a rota 2, a fila de subida 75 e o seletor de descida 2.

Duas execuções isoladas do QEMU concluíram o ensaio. Em cada uma, o [dispositivo virtual](gpon/vm/fixture.c) confirmou o seguinte resumo antes de liberar o controlador.

```text
queueowner=v1 invalid=24 stale=7 busy=1 aborted=1 claims=4 drops=4 gem=3
```

- As 24 configurações inválidas foram recusadas sem pedir energia ou escrever nas filas. Uma oferta alterada e seis pedidos de publicação ou parada com geração antiga foram recusados.
- Uma disputa não obteve reserva. A falha de leitura anterior à primeira escrita devolveu a primeira reserva sem alterar os seletores.
- As outras três reservas corresponderam às retomadas após perda de alimentação, falha de isolamento e expiração da supervisão. Cada uma teve confirmação do GEM e devolução dos seletores. Uma divergência induzida no GEM de TX encerrou o último serviço.
- O total do barramento permaneceu em 1.218 escritas, 101 aberturas e 101 fechamentos de TX e 254 restaurações. Cada execução completou 11 rodadas IP, 352 ecos UDP sem perda, 14 consultas DNS e quatro recuperações de O5.

O [reprocessamento](gpon/test_vm.py) reproduziu as seis exportações de cada captura byte a byte. Doze alterações do resumo e um console anterior sem a evidência foram recusados antes da exportação. Os totais registram o comportamento do convidado. A placa continua sem o perfil de filas, os sinais de atividade e o leitor de GEM qualificados. A OLT de laboratório ainda precisa de identificação e autorização.

### Operações no barramento simulado

O [adaptador](gpon/rtl9607c_qmap.h) confere se a fila de subida pertence apenas ao T-CONT autorizado no grupo de oito. Antes de abrir TX, ele confirma a abertura de RX. Na retirada do serviço, verifica a parada e devolve os dois seletores na ordem inversa. O [switch virtual](gpon/vm/guest_qmap.h) confere os valores completos de cada registrador, inclusive os campos vizinhos.

No PC e no MIPS emulado, o [teste do agendador](gpon/test_qmap.c) completou 16.256 ciclos por arquitetura. Em cada uma, recusou 128 usos da fila especial 127, simulou 471 falhas de acesso e seis escritas sem efeito. Houve 25 recusas antes da primeira escrita, nove bloqueios de reutilização e 13 leituras incompletas que preservaram o conteúdo do destino.

O QEMU detectou 12 falhas de leitura e seis divergências durante a supervisão. Elas afetaram os dois seletores, a admissão de TX, a habilitação do T-CONT e a titularidade ausente ou duplicada da fila. Quatro ensaios interromperam a publicação do serviço. O primeiro aplicou o comando de RX antes de devolver erro. O segundo expirou a concessão após abrir RX. O terceiro aplicou o comando de TX antes de devolver erro. O quarto aceitou o comando de TX sem alterar o registrador.

O [registro do agendador](AGENDADOR-21d1b9a1.txt) acompanha quatro momentos do serviço. A última leitura ainda inclui a reserva em uso pela geração 254. Essa reserva e as três seguintes foram devolvidas até o encerramento.

| Geração ativa | Instalações acumuladas | Reservas devolvidas |
| ---: | ---: | ---: |
| 7 | 5 | 4 |
| 11 | 8 | 8 |
| 12 | 9 | 9 |
| 254 | 97 | 250 |

| Escritas nos seletores e na admissão | Aberturas TX | Fechamentos TX | Devoluções |
| ---: | ---: | ---: | ---: |
| 1218 | 101 | 101 | 254 |

O ensaio instalou o serviço 100 vezes. A abertura adicional veio do comando de TX aplicado antes do erro. Cada abertura teve um fechamento. As 254 reservas exigiram quatro escritas por reserva para programar e devolver os dois seletores. As 202 mudanças da admissão completaram as 1.218 escritas efetivas.

As duas primeiras execuções falharam na conferência dos totais pelo PC. A terceira mediu as quatro gerações e detectou um aviso do kernel depois da remoção do módulo. A conferência de encerramento ainda considerava quatro ativações na fase final. Com a recuperação após o prazo de supervisão, são cinco. O [módulo de teste](gpon/vm/fixture.c) exige 22 confirmações, seis lotes de registro e 31 respostas OMCI básicas fora dos ensaios de repetição. A quarta execução passou pela remoção sem acionar `TAINT_WARN`. O kernel Linux 7.3 do convidado também sinalizou o uso obsoleto de `system_wq` no temporizador de supervisão. Esse aviso é independente dos contadores de encerramento.

A opção `--scheduler` do [ensaio](gpon/test_vm.py) exporta as cinco linhas de medição e a identificação da imagem. A conferência exige cada leitura na fase correspondente, inclusive quando não se pede o arquivo. Consoles antigos sem esses dados permanecem como histórico. A nova leitura do console reproduziu os arquivos do agendador, GMAC, filas, tráfego e recuperações.

O adaptador foi compilado separadamente para MIPS e exercitado no convidado com registradores simulados. A imagem de RAM permanece sem agendador físico associado. A revisão da placa ainda precisa de confirmação dos seletores, da admissão, da propriedade das filas e dos sinais de parada dos motores.

## GPON-18 e GPON-24 · Registro da reserva

A [captura das filas](gpon/exemplo-filas.json) veio do dispositivo virtual durante a sessão 2, revisão 4, geração 9. O [comparador](queue_routes.py) selecionou a segunda das três rotas pela oferta e pelo vínculo. O formato `v3` acompanha a atividade por sentido nas seis observações. O formato anterior `v2` continua aceito para a sequência e a admissão, com `drenagem_conferida` igual a `false`.

| Etapa | Admissão RX e TX | Motor RX | Motor TX | Instante no relógio monotônico do convidado em ns |
| --- | --- | --- | --- | ---: |
| Reserva | Fechada | Ocioso | Ocioso | 80985195846 |
| Programação | Fechada | Ocioso | Ocioso | 80985324276 |
| Conferência | Fechada | Ocioso | Ocioso | 80985360838 |
| Publicação | Aberta | Ocioso | Ocioso | 80985374757 |
| Supervisão | Aberta | Ocioso | Ocioso | 147684791399 |
| Parada | Fechada | Ocioso | Ocioso | 147685712959 |

Cada leitura descreve o instante da observação. Um motor ocioso na amostra não significa ausência de tráfego ao longo do intervalo. Os registros das três primeiras rodadas e das consultas DNS nas interfaces `pon0`, `pon0.600` e `pon0.303` ficaram entre a abertura e a parada. A geração 10 iniciou seus testes de tráfego depois da parada da geração 9.

## GPON-03 e GPON-27 · Compatibilidade da supervisão

No Linux 7.3 do QEMU, o temporizador do supervisor passou a usar `system_percpu_wq`. A primeira repetição usou uma condição de versão no próprio controlador. A segunda usou o [cabeçalho de compatibilidade](gpon/vm/guest_workqueue.h) apenas na compilação do transporte do convidado. Ambas completaram as quatro recuperações sem o aviso de fila obsoleta e reproduziram o mesmo registro de agendamento. Em cada execução, as 11 rodadas virtuais entregaram 352 ecos UDP sem perda e 14 consultas DNS.

Três tentativas de manter a adaptação nos fontes compartilhados produziram candidatas com CRC32 `07e9053e`, `1675ad84` e `78637b8f`. A comparação byte a byte recusou todas. Os valores identificam somente os arquivos temporários, e a referência do histórico permanece `21d1b9a1`. A versão final restringe a adaptação ao QEMU. A recompilação com Linux 6.18.68 para MIPS reproduziu a imagem publicada, o DTB e o manifesto.

No PC, o reprocessamento de uma captura do QEMU recusou cinco omissões, cinco duplicações, cinco deslocamentos para outra fase e cinco mudanças de valor. Também rejeitou dois consoles com falha de encerramento. Nos 22 casos, o teste confirmou que nenhum arquivo de contadores do GMAC ou do agendador foi criado.

## GPON-23 · Inventário OMCI pelo DMA do convidado

Em 23 de dezembro de 2026, o [convidado](gpon/vm/guest_mib.h) abriu a sessão 180 após encerrar o serviço por divergência de GEM. Foi a 88ª entrada automática em O5 na rodada. O cenário manteve os 81 ensaios de falha do OMCC e as quatro recuperações anteriores. Os contadores iniciais eram 56 em RX e 39 em TX.

O convidado enviou os [42 pedidos de exemplo](gpon/exemplo-sequencia-omci.json) pelo anel RX2 virtual, com interrupção, NAPI e conclusão em TX. Repetiu cada pedido com o mesmo identificador e comparou as respostas byte a byte. As repetições preservaram a MIB, a revisão, a sessão e o número de alterações. As dez linhas básicas, onze estendidas e onze leituras diretas somaram 368 bytes de atributos conferidos com [valores fictícios](gpon/vm/guest_mib_values.h). A sequência aplicou oito mudanças, incluindo a reinicialização da MIB.

A [matriz de 42 pedidos](OMCI-21d1b9a1.csv) contém somente metadados. Cada linha da tabela abaixo mostra os contadores após a última repetição do intervalo e os maiores tempos observados em cada passagem. O tempo da repetição inclui a conferência da primeira resposta. A duração no convidado depende do agendamento da máquina virtual e não determina o prazo de uma OLT.

| Pedidos OMCI | Revisão | Sincronismo MIB | RX | TX | Máx. inicial em µs | Máx. repetição em µs |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| 1–11 | 2 | 0 | 78 | 61 | 903 | 536 |
| 12–17 | 2 | 0 | 90 | 73 | 736 | 509 |
| 18–21 | 6 | 4 | 98 | 81 | 522 | 416 |
| 22–25 | 6 | 4 | 106 | 89 | 507 | 438 |
| 26–37 | 6 | 4 | 130 | 113 | 434 | 440 |
| 38–40 | 9 | 7 | 136 | 119 | 482 | 374 |
| 41–42 | 10 | 0 | 140 | 123 | 476 | 435 |

No PC e no MIPS emulado, o [teste do canal](gpon/test_omci_sequence.h) comparou 237 bytes por passagem entre 21 linhas de inventário e 21 leituras diretas. Em cada arquitetura, 15 cenários de relógio cobriram as duas prioridades do formato básico e o formato estendido. Uma leitura 1 ns antes de 60 s preservou o inventário. No limite, 1 ns depois ou com retrocesso do relógio, a leitura exigiu novo inventário. A repetição idêntica, o conflito no identificador e a troca de formato não renovaram o prazo.

O [verificador da matriz](gpon/omci_history.py) confere a sequência, as máscaras, os comprimentos, os contadores e as oito alterações previstas. Com `--console`, também compara a sessão e os tempos de cada pedido com a captura. O reprocessamento reproduziu as sete exportações byte a byte. A validação recusou 588 alterações de campos, 42 exclusões e 42 duplicações. Quatro capturas incompletas ou divergentes e uma captura anterior sem a contagem de atributos foram recusadas antes de criar qualquer arquivo de saída.

```sh
python3 -B openwrt/gpon/omci_history.py openwrt/OMCI-21d1b9a1.csv
```

A bancada ainda precisa confirmar as filas físicas, os tempos, as classes e os atributos exigidos pela OLT autorizada. O roteiro está em [PREPARO.md](../PREPARO.md).

## GPON-16 · Descritores do inventário no GMAC virtual

O [registro de 168 descritores](DESCRITORES-21d1b9a1.json) vem da primeira rodada concluída com o [observador do convidado](gpon/vm/guest_descriptors.h). O ensaio repetiu o plano da sessão 180. O CSV da seção anterior conserva os tempos de uma rodada anterior. A conferência dos comprimentos usou o CSV gerado na própria execução do observador.

Antes da primeira mensagem, o convidado leu duas vezes a configuração do RX e comparou a base, as oito posições, o passo de 2.048 bytes e o deslocamento de dois bytes com a memória reservada. No TX, a fila 4 e o valor 1 de consulta vieram do plano do driver. O anel tinha 16 posições. O cenário usou o GEM de gerenciamento 427 e o SID 64.

Cada pedido tem quatro registros consecutivos. O primeiro par mostra o pedido e a resposta. O segundo mostra a repetição e sua resposta. O observador leu as palavras de controle antes e depois da mudança de propriedade. As dez palavras constantes foram comparadas a cada troca e registradas uma vez no console. O [decodificador](gpon/descriptor_history.py) reconstituiu os registros e conferiu os comprimentos, a sequência dos índices, os limites dos anéis e o SID. O JSON omite endereços DMA e conteúdo dos quadros.

| Anel OMCI | Formato | Amostras | Bytes OMCI | Primeiro índice | Último índice | Fins de anel |
| --- | --- | ---: | ---: | ---: | ---: | ---: |
| RX | Básico | 40 | 1920 | 0 | 1 | 4 |
| RX | Estendido | 44 | 688 | 4 | 3 | 6 |
| TX | Básico | 40 | 1920 | 2 | 3 | 1 |
| TX | Estendido | 44 | 1334 | 14 | 5 | 4 |

Os formatos se intercalam. Os índices inicial e final se referem à primeira e à última ocorrência de cada formato. No PC, a conferência das regras do convidado recusou 1.792 alterações de um bit em oito conjuntos de palavras de controle, combinando sentido, formato e posição final ou intermediária. O [comparador genérico](omci_descriptors.py) aceitou as 168 amostras. O teste ainda não comprova os campos de controle, o FCS ou o roteamento da placa.

```sh
python3 -B openwrt/offline.py --descritores-omci openwrt/DESCRITORES-21d1b9a1.json --json
```

Na primeira compilação, faltou copiar o cabeçalho do observador para o diretório temporário do módulo. A lista de arquivos foi corrigida. Um teste de reprocessamento ainda esperava a chamada anterior do exportador. Após a atualização, os testes confirmaram a leitura de capturas com e sem descritores. A execução com o novo bloco reproduziu as oito saídas byte a byte e recusou oito conflitos de destinos e opções. O verificador recusou 684 exclusões, duplicações ou alterações de campos no bloco de controle. Três blocos corrompidos e um pedido de descritores para uma captura anterior foram recusados sem arquivos parciais.

## GPON-12, 15, 20, 21 e 27 · Da perda de sinal à retomada

Duas execuções do QEMU concluíram a sequência de perda e retorno. O [registro de sinal](SINAL-21d1b9a1.json), o [tráfego](SINAL-TRAFEGO-21d1b9a1.json) e as [quatro recuperações](SINAL-RETOMADAS-21d1b9a1.zip) desta seção vêm da segunda execução. O [observador](gpon/vm/guest_signal.h) registrou 13 eventos e cinco leituras de superquadro. O reconhecimento retirou a pendência da PON e preservou a da LAN. O histórico registrou uma leitura de delta por sentido.

| Intervalo do QEMU | Duração em ns |
| --- | ---: |
| LOS até reconhecimento seletivo | 79400 |
| LOS até inibição | 169464 |
| LOS até corte | 199332 |
| LOS até parada | 1514814 |
| O2 até O5 | 777453 |
| O5 até serviço | 2743945 |
| Início da interrupção até rede pronta | 10123425893 |

A [conferência do relógio virtual](gpon/signal_history.py) situou a retirada da rota entre a parada e o pedido de reinício. A geração 12 entrou em serviço antes de a rede ficar pronta. O intervalo da rede inclui a preparação da falha, a espera do roteiro e a reconfiguração de IPv4. Os demais intervalos medem eventos internos do convidado. Nenhum deles define um limite de hardware.

O [exemplo da ONU](gpon/exemplo-serie-onu.json) e o [exemplo do medidor](gpon/exemplo-serie-medidor.json) usam potências, relógios de medição, instante de retorno óptico e tolerâncias fictícios. O [comparador](gpon/optical_series.py) considera a incerteza em cada extremo da janela e soma a incerteza de potência ao desvio absoluto de cada par. Os comandos estão no [guia de preparação](../PREPARO.md).

| Par simulado | Fase | Erro máximo RX em dB | Erro máximo TX em dB |
| ---: | --- | ---: | ---: |
| 1 | antes | 0.3 | 0.2 |
| 2 | antes | 0.2 | 0.2 |
| 3 | depois | 0.3 | 0.1 |
| 4 | depois | 0.4 | 0.3 |

O reprocessamento das nove saídas preservou todos os bytes. O verificador recusou 101 alterações nos eventos, incluindo omissões, duplicações e inversões, sem deixar saídas parciais. Recusou ainda três combinações de rodadas, dez conflitos de opções e destinos e a exportação de sinal a partir de uma captura sem esses eventos. Essa captura antiga reproduziu os oito arquivos originais.

### GPON-20 · Faixa e duração das leituras do medidor

O [modelo público](gpon/instrumento.json) deixa 29 valores em branco. A [ficha simulada](gpon/exemplo-instrumento.json) usa datas, identificadores, faixas de medição e durações fictícias. A margem da faixa é a menor distância do intervalo de potência, incluindo a incerteza, a um extremo da faixa do instrumento. A margem de tempo desconta o mínimo declarado da menor duração garantida. Cada uma das quatro janelas de 10.000 ns perdeu 10 ns em cada extremidade no cálculo da duração garantida.

| Medidor fictício | Margem da faixa em dB | Menor janela garantida em ns | Mínimo declarado em ns | Margem de tempo em ns |
| --- | ---: | ---: | ---: | ---: |
| RX | 0.4 | 9980 | 9500 | 480 |
| TX | 0.1 | 9980 | 9900 | 80 |

No PC, cada limite de potência variou de −8 a +8 milésimos de dB em torno do intervalo das leituras. A duração exigida variou de −8 a +8 ns em torno da janela garantida. O cálculo independente em inteiros concordou com as 4.913 combinações por sentido. Das 729 combinações dentro dos limites por sentido, todas reproduziram as margens esperadas. As outras 4.184 ficaram pendentes, sem resultados agregados. Esses valores descrevem a comparação com um instrumento fictício. Continuam faltando o instrumento real, sua documentação e o procedimento de bancada confirmado.

## Validação local

| Ambiente | Resultado |
| --- | --- |
| Imagem de RAM | Recompilação idêntica com `bash openwrt/build.sh --recheck`. Kernel MIPS de 9.277.952 bytes, 459 entradas no initramfs e DTB de 9.511 bytes. O compilador da árvore ainda emite o aviso herdado `unit_address_vs_reg` em `/soc`. |
| PC | 432 testes na suíte completa e 410 na rápida, com casos em comum. As duas suítes incluem 14 testes de proteção e a leitura dos formatos anteriores. |
| Backlog | 44 testes do verificador passaram. A [lista de pendências](../BACKLOG.md#pendencias) organiza as 29 fichas em 16 níveis de dependência. A verificação recusou 87 alterações individuais de presença, repetição e prioridade. Cada consulta por ID reproduziu o trabalho pendente e o critério de aceite. A tabela de pendências inconclusivas foi comparada aos IDs do histórico e às dependências diretas das fichas. A conferência detecta diferenças na data mais recente de cada item e no total de tentativas do backlog. A matriz por item confere com a contagem de tentativas por ambiente e versão. As 30 tabelas de histórico, perfil da OLT, leituras do motor GEM, Wi-Fi fictício, reservas de pinos, GMAC, desligamento do GMAC, admissão, vínculo de RX2, associação ao cliente de estado, reabertura da IRQ, retorno independente do RX2, retorno de TX por SID, agendador, SID de gerenciamento, retorno dos motores de dados, parada das filas, proteção, filas, tráfego, contadores TCP, consultas HTTPS, interrupções, contadores, inventário, descritores OMCI, eventos de sinal, potência fictícia e margens do medidor foram comparadas aos valores exportados, incluindo unidades e ordem das rodadas. As duas suítes incluem 27 testes do perfil da OLT, dez testes do mapa, 28 testes da comparação de séries ópticas e do instrumento e 64 testes de recuperação de exportações e dos históricos virtuais das interfaces de rede, estado do GEM, recepção, reset, I²C, GPIO, IRQ, agendador, admissão e parada do DMA. A conferência incluiu as 20 colunas do CSV, a vinculação das 29 fichas às sete etapas, as dependências e os links locais do backlog. A identificação do kernel também foi comparada ao relatório e às três leituras simuladas. |
| Memória | Quinze testes em C, incluindo calibração, GPIO, IRQ, anel do GMAC, agendador e leitor de estado, passaram com AddressSanitizer, UndefinedBehaviorSanitizer e LeakSanitizer no PC, com fontes somente para leitura e rede isolada. |
| PC e MIPS emulado | O [teste compartilhado](gpon/test_shared.py) conferiu as filas e os anéis, 30 falhas de rota I²C, 644 contagens inválidas de aplicação do perfil e as sequências OMCI de 13 e 42 solicitações. Cada arquitetura testou 12 ordens de criação e remoção e 20 recusas previstas. |
| MIPS em rede isolada | 38 testes de Wi-Fi, GPON, VLAN e LuCI. A bridge virtual entregou por execução 480 quadros sequenciais, 1.920 no conjunto dos testes por par e 4.800 com os emissores concorrentes, sem cópias para a PON. O par Ethernet do AP representa a bridge. Não houve medição do rádio. |
| QEMU | O [ensaio](gpon/test_vm.py) terminou com `UF_ONU_VM_OK`. O reprocessamento do registro reproduziu exatamente os registros de filas e tráfego e o ZIP de recuperação. O verificador recusou a ausência, a duplicação e uma alteração da linha de confirmação do preparo de RX, além de três versões incompletas do vínculo. |
| Kit | Duas gerações produziram arquivos idênticos. Depois da extração foram conferidos os 66 arquivos, o manifesto, as comparações individuais, a série completa e os exemplos do kit. A comparação com a série anterior recusou a troca de ZIP. O kit detectou ocupação indevida em RX e em TX na parada e aceitou o registro anterior sem atestar drenagem. |

### Recuperação e contadores de gerenciamento

O [comparador](offline.py) informa a variação dos pedidos aceitos e das respostas concluídas até a falha e durante a retomada. A diferença acumulada entre esses contadores não mede quantos descritores estão pendentes. Um registro individual pode ter outra carga. O teste de dois pedidos e duas respostas por retomada vale para a sequência programada do QEMU.

| Falha | Pedidos até a falha | Respostas concluídas até a falha | Pedidos na retomada | Respostas na retomada |
| --- | ---: | ---: | ---: | ---: |
| Sinal | 1 | 0 | 2 | 2 |
| Alimentação | 1 | 0 | 2 | 2 |
| Isolamento | 0 | 0 | 2 | 2 |
| Prazo de supervisão | 1 | 0 | 2 | 2 |

O convidado adia uma resposta em três dos quatro ensaios e invalida a conclusão anterior após a retirada. Em cada retomada, programa o T-CONT e cria o GEM. A série confirma que não surgiram novos bloqueios por fila cheia, descartes de gerenciamento antigos, recuperações de interrupção, expirações, vencimentos de TO1 ou falhas de IRQ durante essas janelas. O teste também verifica que as respostas concluídas nunca superam os pedidos aceitos nos registros do convidado.

| Falha simulada | Rodadas | Sessão | Geração | Fechamento em ms | Retomada em s |
| --- | --- | --- | --- | ---: | ---: |
| Sinal | 6 → 7 | 130 → 131 | 11 → 12 | 2,330 | 9,531 |
| Alimentação | 8 → 9 | 131 → 132 | 250 → 251 | 1,869 | 10,545 |
| Isolamento | 9 → 10 | 132 → 133 | 251 → 252 | 2,289 | 11,177 |
| Prazo de supervisão | 10 → 11 | 133 → 134 | 252 → 253 | 2,324 | 10,196 |

Os intervalos começam no pedido de falha. O fechamento termina quando a interface fica inativa e a retomada termina após a troca UDP de 1.472 bytes. Em cada falha havia um descritor de dados TX pendente, um quadro descartado sem serviço e um endereço IPv4 residual. A nova geração aguardou a retirada do endereço.

### Tráfego no convidado

As 11 rodadas entregaram 352 de 352 ecos UDP de 1.024 bytes. O teste confirmou oito concessões DHCP na VLAN 600, 14 consultas DNS e MTU IPv4 de 1.500 bytes. Em cada sentido, o convidado transferiu 32.768 bytes no teste TCP sequencial e 26.624 bytes UDP e 131.072 bytes TCP nos testes simultâneos.

| Rodada | Interface | Sessão / geração | DNS | Eco p50 em ms | Eco p95 em ms | UDP simultâneo por sentido em Mbit/s | TCP simultâneo por sentido em Mbit/s |
| ---: | --- | ---: | ---: | ---: | ---: | ---: | ---: |
| 1 | `pon0` | 2 / 9 | 1 | 0,040 | 0,100 | 96,153 | 135,643 |
| 2 | `pon0.600` | 2 / 9 | 4 | 0,046 | 0,098 | 27,899 | 151,581 |
| 3 | `pon0.303` | 2 / 9 | 1 | 0,049 | 0,105 | 92,496 | 136,516 |
| 4 | `pon0.600` | 2 / 10 | 1 | 0,046 | 0,157 | 76,017 | 120,226 |
| 5 | `pon0` | 2 / 10 | 1 | 0,046 | 0,118 | 14,240 | 116,352 |
| 6 | `pon0.600` | 130 / 11 | 1 | 0,049 | 0,150 | 92,795 | 128,227 |
| 7 | `pon0.600` | 131 / 12 | 1 | 0,049 | 0,116 | 16,371 | 94,694 |
| 8 | `pon0.600` | 131 / 250 | 1 | 0,046 | 0,122 | 17,458 | 97,443 |
| 9 | `pon0.600` | 132 / 251 | 1 | 0,112 | 0,501 | 24,913 | 130,778 |
| 10 | `pon0.600` | 133 / 252 | 1 | 0,048 | 0,192 | 9,263 | 111,223 |
| 11 | `pon0.600` | 134 / 253 | 1 | 0,049 | 0,108 | 27,069 | 127,607 |

Os tempos incluem o escalonamento da máquina virtual e a resposta do par. Eles não estimam a latência ou a capacidade da fibra.

### Retomada da bridge virtual

O [teste isolado](test_bridge.py) passou três vezes com a mesma imagem. A tabela apresenta a mediana de cada tempo a partir do comando para reativar a interface. A troca simultânea termina quando o teste recebe um quadro de 1.514 bytes em cada sentido.

| Interface | Encaminhamento em ms | DHCP em ms | Troca simultânea em ms |
| --- | ---: | ---: | ---: |
| lan1 | 4,662 | 27,063 | 27,121 |
| lan2 | 4,704 | 24,545 | 24,591 |
| lan3 | 4,627 | 21,758 | 21,800 |
| lan4 | 2,556 | 21,873 | 21,976 |
| ap0 | 4,399 | 20,288 | 20,335 |

### Tráfego concorrente durante as quedas

Cada interface ativa enviou 48 quadros para **cada uma** das demais. Uma barreira sincronizou os emissores em quatro rajadas. O teste verificou os bytes e a ordem por caminho, rejeitou cópias extras e manteve a escuta em `pon0` e na interface desativada. Conferiu também os contadores de pacotes, bytes, erros e descartes nas duas pontas de cada par virtual ativo. Os contadores incluem outros protocolos, por isso servem como piso para pacotes e bytes. A contagem exata usa os quadros de teste.

| Estado | Caminhos | Quadros | Bytes por porta e sentido | 1º ensaio em ms | 2º em ms | 3º em ms | Mediana em Mbit/s por porta e sentido |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| Antes das quedas | 20 | 960 | 131.072 | 5,238 | 5,140 | 5,440 | 200,2 |
| lan1 desligada | 12 | 576 | 98.304 | 3,195 | 3,596 | 4,121 | 218,7 |
| lan2 desligada | 12 | 576 | 98.304 | 4,966 | 3,809 | 4,501 | 174,7 |
| lan3 desligada | 12 | 576 | 98.304 | 3,896 | 4,278 | 3,775 | 201,8 |
| lan4 desligada | 12 | 576 | 98.304 | 3,375 | 5,092 | 4,008 | 196,2 |
| ap0 desligada | 12 | 576 | 98.304 | 4,872 | 3,499 | 2,777 | 224,8 |
| Após as retomadas | 20 | 960 | 131.072 | 5,306 | 6,374 | 5,835 | 179,7 |

Cada execução entregou 4.800 de 4.800 quadros em sete janelas de tráfego concorrente, com 2.880 durante as cinco quedas. Nenhum quadro de teste apareceu na interface errada. Os contadores das pontas ativas não indicaram novos erros ou descartes. O par Ethernet do AP participou de 1.920 desses quadros. Os testes anteriores por par e em sequência continuam separados desta contagem.

A taxa usa os bytes após o cabeçalho Ethernet de 14 bytes e o intervalo comum até a última recepção. Inclui o escalonamento do PC, a sincronização e o processamento em Python. É uma referência para repetir este teste virtual. A negociação das LANs, o DMA da placa e o rádio continuam sem medição nesta versão.

### Como conferir sem acessar a placa

Para reproduzir os testes de retirada do serviço e dos anéis com uma árvore já compilada, execute `python3 -B openwrt/gpon/test_shared.py` com `UF_QEMU_MIPS` apontando para o emulador estático. Para os testes da bridge e do controlador, consulte o [guia de execução](README.md).

Na raiz do repositório, com os dois arquivos ZIP presentes, execute os seguintes comandos.

```sh
python3 -B openwrt/offline.py --arvore openwrt/UF-WIFI.dtb --json
python3 -B openwrt/offline.py --serie-qemu openwrt/QEMU-21d1b9a1.zip --json
python3 -B openwrt/offline.py --trafego openwrt/gpon/exemplo-trafego.json --serie-qemu openwrt/QEMU-21d1b9a1.zip --json
python3 -B openwrt/offline.py --olt openwrt/gpon/exemplo-olt.json --onu openwrt/gpon/exemplo-onu.txt --filas openwrt/gpon/exemplo-filas.json --wan openwrt/gpon/exemplo-wan.txt --descritores-omci openwrt/gpon/exemplo-descritores.json --json
python3 -B openwrt/offline.py --protecao openwrt/gpon/exemplo-protecao.json --json
python3 -B openwrt/offline.py --matriz-lan openwrt/gpon/exemplo-lan.json --json
python3 -B openwrt/gpon/test_replay.py
python3 -B scripts/test_backlog.py
python3 -B scripts/check_backlog.py --item GPON-17
python3 -B scripts/check_backlog.py --tentativas openwrt/TENTATIVAS-21d1b9a1.csv
python3 -B scripts/check_backlog.py --matriz-tentativas openwrt/TENTATIVAS-21d1b9a1.csv | cmp openwrt/MATRIZ-21d1b9a1.csv -
python3 -B scripts/check_backlog.py --artefatos
```

## Artefatos

| Arquivo | Bytes | SHA-256 |
| --- | ---: | --- |
| [gpon/instrumento.json](gpon/instrumento.json) | 714 | `43ddee114e6a4cb966822800c8a9cd6eb24b183888207c5c2c3ad837f4424a01` |
| [gpon/exemplo-wifi.json](gpon/exemplo-wifi.json) | 4332 | `cf30ad7a0ff6b0e0433db348392c2b598667d8ff1e58549b923be5d74bfbbc52` |
| [gpon/exemplo-instrumento.json](gpon/exemplo-instrumento.json) | 873 | `db4080cdc45c0b4c169f7e652615787ea7667bdbedbb76dbbd5373fd4a9162d7` |
| [gpon/perfil-olt.json](gpon/perfil-olt.json) | 958 | `947417fb6b163abe19282040b543a6efc43b89a2e2bf5fa5472aa9372a59a8fa` |
| [gpon/exemplo-perfil-olt.json](gpon/exemplo-perfil-olt.json) | 1078 | `08e82ec0087a8a717416441ea418850570e925bf38d0c513358b34f2528b66d1` |
| [gpon/vm/queue-profile.json](gpon/vm/queue-profile.json) | 1335 | `5402a1205607fd65afe586f632481ab402e202596b649f76499df3d8ca192213` |
| [UF-WIFI-RAM.uImage](UF-WIFI-RAM.uImage) | 4138919 | `28ea87f42199d4668e3a650b7533e9871c4b0e79411824c39ee9be16631b59e8` |
| [UF-WIFI.dtb](UF-WIFI.dtb) | 9511 | `165a7f1f481afd0eafda51b4c2d3cef7c5157bd3b8fd56f674b59fbac6335b9c` |
| [UF-WIFI-RAM-21d1b9a1.zip](UF-WIFI-RAM-21d1b9a1.zip) | 4293633 | `2eff382f94ec82e131292120b5c8e51b429c76494b155d8154ed2392bc368871` |
| [QEMU-21d1b9a1.zip](QEMU-21d1b9a1.zip) | 10966 | `492d1122aab3d518a71c1fc9289fb412b9b6be8aae6bcfc2d8e6e5df59db8337` |
| [gpon/exemplo-trafego.json](gpon/exemplo-trafego.json) | 19600 | `ca0b256a1adb907b9038b8e5f09d6f0a3db182f2743b5cf8638f9996c2897e6a` |
| [gpon/exemplo-protecao.json](gpon/exemplo-protecao.json) | 8649 | `62e4e8fcf2fe06945d2c1beeba1c817f27d36ca624cdd7b38e3993703149a8f9` |
| [gpon/exemplo-filas.json](gpon/exemplo-filas.json) | 3944 | `e388690f93c90b2595eecf687fc4a18bdcaec100c6904c812619076d23ef589e` |
| [AGENDADOR-PARADA-21d1b9a1.txt](AGENDADOR-PARADA-21d1b9a1.txt) | 696 | `2a589956fb19f316f3c53eca8a8f64e2f7529534ecbcc9f20a28c20b9c5002d4` |
| [AGENDADOR-DADOS-21d1b9a1.txt](AGENDADOR-DADOS-21d1b9a1.txt) | 630 | `2fca56783f3af32ee40ce6589718215b98dbc08ea95e7d1e24fbe2c17a3710f5` |
| [AGENDADOR-OMCC-21d1b9a1.txt](AGENDADOR-OMCC-21d1b9a1.txt) | 470 | `6fa8051c2379e973abda36de9a26be5799f764c7869565287e3954a53d7457a4` |
| [AGENDADOR-21d1b9a1.txt](AGENDADOR-21d1b9a1.txt) | 316 | `09883cd07e1de8748eb22c33ab36d2b51df652d6af28a23ae2d6a9a02ec0cb6a` |
| [OMCI-21d1b9a1.csv](OMCI-21d1b9a1.csv) | 6057 | `644033e11dc02b338bc432acf6b63b3123ea9a6ac4a6b471b8ed81b25bee9346` |
| [DESCRITORES-21d1b9a1.json](DESCRITORES-21d1b9a1.json) | 55726 | `fd0ce507dbfeb19a2a46f2e35901bb74dff621a9099d894e739e48d9d890a6e9` |
| [gpon/mapa-transceptor.json](gpon/mapa-transceptor.json) | 3149 | `61eb0db794049def16e5772ac6e1b16a57a8b5983bef1a00af7074db353b873a` |
| [SINAL-21d1b9a1.json](SINAL-21d1b9a1.json) | 2113 | `643985f5819b77f56926e816b8738b7fce605ecaa510e7d13231782ba8e2c238` |
| [SINAL-TRAFEGO-21d1b9a1.json](SINAL-TRAFEGO-21d1b9a1.json) | 19600 | `be0d73e9b139ca1794e8fee366ab3b858271cb8bf26249238c2b56f4ba54759f` |
| [SINAL-RETOMADAS-21d1b9a1.zip](SINAL-RETOMADAS-21d1b9a1.zip) | 10966 | `e3ef1c229b9bc97854a58cf39a0dccb443718110ec9eb0ba2b5da0818b4fa99b` |
| [TCP-MEDICOES-21d1b9a1.csv](TCP-MEDICOES-21d1b9a1.csv) | 5359 | `81e22e391e6cd33f0ca20c6c534ec32a411426aaefb83ae4c0f02a9ed72bf44a` |
| [HTTPS-PONTAS-21d1b9a1.txt](HTTPS-PONTAS-21d1b9a1.txt) | 12606 | `57dcd7a49168f05fefc52ee31d03365eeb95b84e2c84a4d3d5a53aaa8fc07575` |
| [HTTPS-TRAFEGO-21d1b9a1.json](HTTPS-TRAFEGO-21d1b9a1.json) | 19602 | `fb2e938b30d9ec2b84fde3218596d25b2240409acb3f42900975fa1376db2286` |
| [HTTPS-RETOMADAS-21d1b9a1.zip](HTTPS-RETOMADAS-21d1b9a1.zip) | 10966 | `60997d04c976c5d5e456fcd20ae1c25486a0cb387b2be4c287501ab81a9d901b` |
| [TCP-PONTAS-21d1b9a1.txt](TCP-PONTAS-21d1b9a1.txt) | 11561 | `0110be2b9bae32e0829987228146badb4400c5a43b80249f51b25af5e0ff39d7` |
| [TCP-RETOMADAS-21d1b9a1.zip](TCP-RETOMADAS-21d1b9a1.zip) | 10966 | `07f6f52112acf133a290e0a62aecfe9445bb93036e2b9deb57c09e48541e73bf` |
| [TCP-TRAFEGO-21d1b9a1.json](TCP-TRAFEGO-21d1b9a1.json) | 19602 | `296062291e2edd2e342e6ea01f72635ae8f78ad9e4901521ade6720af2f452b8` |
| [GEM-21d1b9a1.json](GEM-21d1b9a1.json) | 1129 | `e1263117f914164863ddf211132f00864c62b53613fb7d5d9ad43b5c4f0c822e` |
| [GEM-TRAFEGO-21d1b9a1.json](GEM-TRAFEGO-21d1b9a1.json) | 19593 | `4a9cfd5b3066a35af6e4eb8f281fdc8f30aab63219a5d181b68c96f229b9629a` |
| [GEM-RETOMADAS-21d1b9a1.zip](GEM-RETOMADAS-21d1b9a1.zip) | 10966 | `596c260674fa33e53595a6b7e7af3c865275a4036203d5bbf3c1ee8404ff25c9` |
| [gpon/exemplo-serie-servico.json](gpon/exemplo-serie-servico.json) | 4107 | `5d576b1404eb4ac26753a9592687fadaab01f538c25242284c2a5fbe1efcd317` |
| [gpon/exemplo-serie-onu.json](gpon/exemplo-serie-onu.json) | 1769 | `5a940ed64f4287cacd1476a8b04dc6ca4e3b5684a0c228522b3d82252e0dc9e3` |
| [gpon/exemplo-serie-medidor.json](gpon/exemplo-serie-medidor.json) | 1852 | `a1e304c3cc601220f4b20eb9bfddc7200d95a550ed2be58e6a4e78a8b6da48e6` |
| [GMAC-ADMISSAO-21d1b9a1.txt](GMAC-ADMISSAO-21d1b9a1.txt) | 284 | `0c9dd43ced9402daadbe30bf6d5cc38240263b49d5a1719a5832ce0af46726cf` |
| [GMAC-RX2-21d1b9a1.txt](GMAC-RX2-21d1b9a1.txt) | 350 | `4ae26a9ad2b6f347685d5b42ed72ff3cfeef11b14d0143fa38f34cca851e6bf4` |
| [GMAC-PARADA-21d1b9a1.txt](GMAC-PARADA-21d1b9a1.txt) | 926 | `9929493c62f1fe23bb1089bfe17ef08f9670a205e55bfb2a302fc57927054e9c` |
| [GMAC-TX-21d1b9a1.txt](GMAC-TX-21d1b9a1.txt) | 856 | `f788c484891323b38683cb5ccb1b4d5fbbfd278ec745f55612b52fdf401252b4` |
| [GMAC-RETORNO-21d1b9a1.txt](GMAC-RETORNO-21d1b9a1.txt) | 694 | `c5a94113a00c1094f1ce7b84236e0f20234871b98ac148fb51f0d637d96db867` |
| [GMAC-IRQ-21d1b9a1.txt](GMAC-IRQ-21d1b9a1.txt) | 615 | `af78dca2dd44996d34a6bb9c3574762ce0edb887a4c11fffa2af4ee5e5729358` |
| [GMAC-OMCC-21d1b9a1.txt](GMAC-OMCC-21d1b9a1.txt) | 555 | `8fc2cb8ac5b189ccd70f410c1e6d01549cf6a2c29a128d5b969366e29871909c` |
| [GMAC-21d1b9a1.txt](GMAC-21d1b9a1.txt) | 224 | `38aed5df2b30df98be13a17dc1238f8c1e88eebc5e95e6d1a473f3bc0e89e575` |
| [gpon/exemplo-descritores.json](gpon/exemplo-descritores.json) | 2144 | `0c661a50f4f82ba44cbf918dcb5ff4a885970810b99fbe15dc40e82b7c943153` |

As notas do kernel têm SHA-256 `c4b05e67fe639274e6a429e94113742a27df34405d5e8b1e416f824cf4db9073`. O kit inclui os registros de tráfego e de filas e os exemplos sintéticos de proteção e descritores OMCI. Os dois ZIPs de recuperações são separados e correspondem a rodadas distintas.

## Cobertura por item

Os [29 itens](../BACKLOG.md) continuam abertos. Cada linha identifica o alcance das evidências disponíveis.

| ID | Resultado |
| --- | --- |
| [GPON-01](../BACKLOG.md#gpon-01) | PC · Com o adaptador simulado, o terminal recusou um seletor divergente, mudança de porta, falta de permissão, porta ocupada e consulta inconclusiva. O diagnóstico e os utilitários interromperam a operação diante de erro. Nenhuma porta real foi consultada. |
| [GPON-02](../BACKLOG.md#gpon-02) | PC · O leitor manteve o aviso de byte inválido e o prompt em dados de teste. |
| [GPON-03](../BACKLOG.md#gpon-03) | PC · Três candidatas divergiram e foram descartadas. A reconstrução final reproduziu a imagem, o DTB e o manifesto byte a byte. O CRC do carregamento em RAM foi conferido em simulação. |
| [GPON-04](../BACKLOG.md#gpon-04) | PC · 23 regiões de registradores, rota do GMAC0 até a CPU 9, GPIO, rádio e configuração sem MTD conferidos na imagem. O comparador detectou 64 nós removidos e 646 mudanças ou remoções de propriedades, um caso por vez. |
| [GPON-05](../BACKLOG.md#gpon-05) | PC e MIPS emulado · Três leituras simuladas, oito combinações dos seletores e textos do LuCI conferidos. Troca de inicialização recusada. |
| [GPON-06](../BACKLOG.md#gpon-06) | LAN virtual · Quatro LANs e o par do AP recuperaram DHCP e tráfego. Em cada um dos três ensaios chegaram 480 quadros sequenciais, 1.920 nos testes por par e 4.800 de 4.800 com emissores concorrentes. PC · Matriz simulada com 16 medições de vazão e perda, quatro tempos de retorno e confronto com quatro relatórios. |
| [GPON-07](../BACKLOG.md#gpon-07) | PC · Registros fictícios antes, em RAM e depois do retorno comparados. Nenhum reinício físico. |
| [GPON-08](../BACKLOG.md#gpon-08) | Código local · Parâmetros do script arquivado identificados em check_init.py. A revisão física segue desconhecida. O verificador conferiu sete reservas do DTB e seis grupos no fonte do controlador de pinos. O pino 8 coincide com i2c1 e pled2. O modelo mantém em branco as duas fontes de evidência física. |
| [GPON-09](../BACKLOG.md#gpon-09) | PC e MIPS emulado · 28 cenários de estabilização e 28 de desligamento em cada arquitetura. PC · 73 eventos fictícios em sete ensaios com duas confirmações do corte. QEMU · Corte antes da remoção do NAPI nas quatro perdas de serviço. O comparador testou 100 combinações de prazos simulados de GPIO. QEMU · As perdas de confirmação interromperam a transferência após 11 e 25 escritas. Foram observados 523 ciclos de alimentação e 821 pedidos de inibição na rodada com calibração. |
| [GPON-10](../BACKLOG.md#gpon-10) | PC e MIPS emulado · 30 combinações inválidas de dispositivos e propriedades recusadas. QEMU · Quatro vínculos I²C inválidos, sete disputas pelo segmento e 24 conclusões SMBus inválidas recusadas. O teste de rota recusou outras 46 divergências por arquitetura. O Linux virtual confirmou 11 recusas de reserva, dois conflitos de endereço e três liberações. Duas tentativas de retirada durante o uso foram bloqueadas. A verificação conjunta com o RX2 recusou 36 configurações antes do preparo óptico e aceitou as quatro associações de recuperação. O destino de calibração foi associado antes do cliente. As escritas da última partida atingiram somente o modelo de RAM do convidado. |
| [GPON-11](../BACKLOG.md#gpon-11) | PC e MIPS emulado · 644 contagens de aplicação inválidas recusadas por arquitetura. QEMU · Três configurações de tempo inválidas e quatro falhas antes da calibração recusadas. Quatro aplicações parciais interrompidas antes da releitura. Nova partida bloqueada após corte incerto. Controle GPIO · 40 recusas e 64 ciclos por arquitetura, 435 acionamentos e 435 cortes no ensaio final do QEMU com confirmação de falha transitória. A verificação no PC e no MIPS emulado recusou 97 mapas, 16 vínculos inválidos, 5.110 falhas de proteção e 1.092 falhas nas transferências por arquitetura. No QEMU, houve 14 recusas durante o preparo. A última partida teve 52 escritas, 312 leituras e 730 verificações. |
| [GPON-12](../BACKLOG.md#gpon-12) | PC · Potências fictícias com erro máximo de 0,3 dB em RX e 0,2 dB em TX. Limites e LOS conferidos. O PC e o MIPS emulado detectaram 1.920 alterações ou omissões por arquitetura ao verificar a integridade dos 640 bytes do perfil. Outra série fictícia comparou quatro pares antes e depois de LOS. O erro máximo com incerteza foi de 0,4 dB em RX e 0,3 dB em TX. O teste em inteiros reproduziu os limites de potência e tempo em 4.913 combinações por sentido. As 4.184 combinações fora dos limites em cada sentido ficaram sem margens consolidadas. |
| [GPON-13](../BACKLOG.md#gpon-13) | PC e MIPS emulado · Prazos independentes verificados em 25 pontos de cinco fases e 40 mudanças de modo recusadas. QEMU · Cinco prazos vencidos, 24 falhas após reset e 192 falhas do GMAC impediram O2. Referência física pendente. O novo teste recusou 304 falhas por arquitetura em 28 observações e seis chamadas de preparação ou espera. |
| [GPON-14](../BACKLOG.md#gpon-14) | PC e MIPS emulado · Três comandos sem mudança confirmada e seis leituras instáveis de reset recusados. O autoteste aceitou a conclusão na primeira leitura após a liberação. Dos 16 estados, apenas O2 passou na conclusão. No QEMU, 28 falhas durante a transação e um retorno em O1 impediram a sessão e a repetição da partida. |
| [GPON-15](../BACKLOG.md#gpon-15) | QEMU · Alarmes LOS, LOF e LOM e cinco falhas de rota de interrupção exercitados. PC e MIPS emulado · Leituras vazias ou com retorno positivo recusadas nas nove posições do GTC e nas 31 da preparação. O adaptador opcional verificou 128 perfis simulados, 26 posições de leitura, 80 falhas nas confirmações e 66 mudanças transitórias por arquitetura. O QEMU preservou a pendência da LAN em 23 recusas de qualificação e nos seis despachos de alarmes transitórios. Na interrupção por LOS, o reconhecimento preservou a LAN e as duas leituras de delta precederam o corte virtual. |
| [GPON-16](../BACKLOG.md#gpon-16) | PC e MIPS emulado · 1.026 formatos de TX com 128 alterações por formato. QEMU · 159 devoluções alteradas recusadas por tipo de tráfego, duas devoluções íntegras aceitas e RX de 1.980 bytes. PC · Comparação com o driver em quatro descritores sintéticos, oito controles intactos e 896 alterações de um bit. QEMU · Em cada sentido houve 40 descritores básicos e 44 estendidos. No PC, o verificador do convidado recusou 1.792 trocas de bit em oito conjuntos de controle com e sem fim de anel. |
| [GPON-17](../BACKLOG.md#gpon-17) | PC e MIPS emulado · 36.720 configurações TX e 1.893.120 divergências por arquitetura. RX · Duas passagens de 128 bits, oito omissões, 18 trocas de memória ou configuração, 384 leituras de estado, 50 falhas de preparo, 33 retenções e 4.088 conclusões tardias. QEMU · 192 falhas dos anéis comuns e 11 da fila dedicada interromperam o preparo do RX. A LAN atendeu a própria interrupção nos três casos com evento pendente de gerenciamento. Quatro falhas de configuração durante um pedido OMCI impediram a resposta. Cada arquitetura verificou 5.120 combinações de IRQ e 26 falhas de parada. Na segunda execução do QEMU, 50 confirmações seletivas preservaram a LAN em 9 eventos simultâneos. As seis falhas de leitura após sincronizar a IRQ impediram a liberação da memória. Na rodada do segundo anel, cada arquitetura percorreu 4.356 configurações. No QEMU, 26 falhas de acesso e dois avanços indevidos do cursor interromperam o preparo sem liberação antecipada dos buffers. O PC e o MIPS emulado recusaram 13 mudanças durante a leitura dos descritores e 16 falhas nas leituras de configuração. Na rodada de admissão, o segundo anel teve 23 aberturas comandadas, nove fluxos iniciais e 32 fechamentos. O vínculo RX2 recusou 20 associações e cinco aberturas, reteve a memória em 14 falhas e impediu dois conflitos entre controladores. A nova associação passou após a liberação confirmada. As 14 trocas de buffer durante a associação e a liberação também foram recusadas. A interface do controlador recusou 20 configurações e 24 chamadas sem vínculo válido. As quatro retomadas por associação direta preservaram quatro eventos da LAN e trataram três interrupções tardias. O teste no PC e no MIPS emulado cobriu 18 falhas de acesso por arquitetura. O controle de TX enfrentou 24 falhas de leitura e oito de escrita em cada arquitetura. No QEMU houve 12 recusas de preparo, seis aberturas interrompidas, quatro falhas em serviço e duas reservas mantidas até a parada confirmada. Na sessão de inventário, os contadores de RX e TX avançaram 84 vezes cada. A rodada terminou com 29 aberturas e 29 fechamentos de TX do OMCC. O inventário registrou dez retornos ao início do anel RX e cinco ao início do TX, sem saltos. Cada arquitetura conferiu 4.099 reaberturas da IRQ e recusou 512 alterações de bytes no anel inativo. O QEMU recusou um atendente sem vínculo, 11 operações com o registro anterior e 30 trocas de posse com resíduos em memória. O teste de alocação recusou dez substituições e 4.096 preparos com a fila ocupada em cada arquitetura. O QEMU confirmou oito falhas no preparo inicial, 18 substituições recusadas e duas reservas da mesma área. A IRQ anterior impediu 15 operações do agendador em três retomadas. O controle opcional do SID percorreu 4.064 rotas no PC e no MIPS emulado. No QEMU, 30 ciclos no registrador corresponderam a 29 ciclos no motor. A abertura descartada foi detectada. No PC e no MIPS emulado, o novo leitor verificou 15.872 combinações de estado e polaridade, 90 formatos e 180 divergências por arquitetura. O QEMU recusou oito vínculos e manteve a memória em 20 falhas na liberação. O retorno de TX passou por 53.248 amostras e recusou 23.296 identificadores divergentes por arquitetura. A máquina virtual recusou seis leituras iniciais, dez mudanças de controle e duas sobreposições com RX2. No QEMU, cinco perfis com prazos inválidos foram recusados. Em três paradas, as entradas permaneceram reservadas nas 13 leituras, com um fechamento por sentido a cada ciclo. A ligação dos 16 objetos MIPS resolveu as referências internas do GMAC e dos adaptadores. Em cada arquitetura, a parada foi testada com cinco erros de liberação, quatro registros inválidos e uma troca de sequência. No QEMU, o GMAC liberou três reservas antes de revogar a IRQ. |
| [GPON-18](../BACKLOG.md#gpon-18) | QEMU · Quatro ofertas sem autorização, 121 falhas de leitura das filas, três reservas incorretas e 39 falhas antes da publicação recusadas. As quatro combinações de atividade em serviço foram aceitas. A troca de prioridade antes e depois da abertura e durante o serviço interrompeu as sessões afetadas. PC e MIPS emulado · 768 combinações de admissão e atividade e 25 casos de retirada por arquitetura. O agendador completou 16.256 ciclos em cada arquitetura. No QEMU, 18 falhas de supervisão foram detectadas e quatro publicações foram interrompidas. O teste confirmou 101 fechamentos de TX e 254 devoluções de reserva. As duas arquiteturas recusaram 13 leituras sem valor e 13 erros explícitos sem alterar a saída. Em cada arquitetura, dez falhas de reserva ou devolução impediram nova utilização. O adaptador integrado recusou 24 perfis e sete solicitações desatualizadas no QEMU. Devolveu quatro reservas, uma antes da primeira escrita. Em PC e MIPS emulado, a seleção em Python e C aceitou as mesmas 1.005 de 22.528 ofertas em cada arquitetura, com posições e seletores idênticos. O QEMU recusou uma colisão de fila e preservou o bit de gerenciamento em 203 comandos de dados. Houve 101 aberturas, 101 fechamentos e uma escrita sem efeito. O controle do SID registrou 30 aberturas e 30 fechamentos no switch. O motor confirmou 29 de cada na execução com uma abertura sem efeito. Cada arquitetura conferiu 4.194.304 combinações e recusou 229.376 pares de SIDs divergentes. O convidado rejeitou oito perfis de leitura e 48 consultas inválidas das filas em três retomadas. Por arquitetura passaram 2.048 sequências de atividade e 84 verificações no limite do prazo. As 42 falhas de acesso, 39 leituras incompletas e dez vetos da proteção impediram a devolução. |
| [GPON-19](../BACKLOG.md#gpon-19) | PC · As três rotas fictícias do arquivo de filas coincidiram com a tabela em C do convidado. Perfil real da OLT pendente. A primeira compilação do novo teste falhou por uma variável sem uso. Corrigido o teste, PC e MIPS emulado confirmaram os seletores de todas as rotas e recusaram outro dispositivo de rede. A ficha vazia e as 37 omissões individuais foram reconhecidas sem preencher valores por inferência. O exemplo fictício passou na comparação com o plano OMCI, as filas e o tráfego. PC · A série de três intervalos aceitou as atribuições dinâmicas. Rejeitou uma troca de ONU-ID fixo e uma mudança de porta entre os perfis. A ficha da OLT real continua em falta. |
| [GPON-20](../BACKLOG.md#gpon-20) | PC · Formato de registro testado com atenuação e capacidade de medir rajadas declaradas em dados fictícios. O comparador de séries indicou a falta de referências, rejeitou a mistura de rodadas e identificou janelas sobrepostas ou incertas. O modelo indicou 29 campos pendentes. As quatro leituras fictícias por sentido deram janela mínima garantida de 9.980 ns. As margens de tempo foram 480 ns em RX e 80 ns em TX. |
| [GPON-21](../BACKLOG.md#gpon-21) | QEMU · 88 entradas automáticas em O5, incluindo 81 ensaios de falha do canal de gerenciamento. Dez casos exercitaram o novo controle de transmissão. Outro simulou uma resposta pendente sem posição no anel do GMAC. PC e MIPS emulado · 70 leituras inválidas recusadas durante a verificação da atribuição simulada. O QEMU iniciou a sessão 180 após encerrar o serviço com divergência de GEM. Na retomada por LOS, as etapas de O2 a O5 ocuparam 777.453 ns do relógio virtual. O registro conserva cinco amostras de superquadro. |
| [GPON-22](../BACKLOG.md#gpon-22) | PC · Solicitação simulada em O5, falha do provedor e tratamento sem repetição testados. Método real indefinido. A ficha distinguiu os métodos, recusou um campo de senha e omitiu os rótulos privados da saída. A exigência da OLT de teste continua desconhecida. |
| [GPON-23](../BACKLOG.md#gpon-23) | PC e MIPS emulado · Os 13 e os 42 pedidos OMCI coincidiram com o código C. As 12 ordens de criação e retirada e as 20 recusas previstas foram conferidas por arquitetura. Cada arquitetura conferiu 237 bytes por passagem, 15 cenários de prazo e 15 repetições conflitantes. QEMU · 42 pedidos e 42 repetições pelo DMA virtual. As 32 leituras conferiram 368 bytes de atributos. As oito alterações levaram a MIB à revisão 10 com sincronismo final zero. O registro dos 168 descritores confirmou 2.608 bytes em RX e 3.254 em TX, contando as repetições. O plano de 13 pedidos leu uma de dez linhas da MIB. O verificador identificou o caminho desfeito após o reset da sequência de 42 pedidos e o formato incerto de um Set. O novo caminho do SID preservou o isolamento do OMCC e as 14 respostas agendadas no QEMU. O encerramento registrou 29 aberturas e 29 fechamentos no motor de TX. Quatro falhas com TX ativo preservaram a saída de RX e a contagem de comandos. Das 5.477 amostras de TX, 3.849 indicaram admissão aberta. Foram conferidos 84 descritores OMCI por sentido. |
| [GPON-24](../BACKLOG.md#gpon-24) | PC e QEMU · Seis leituras das filas com admissão e atividade em cada sentido. Três rodadas de tráfego dentro da primeira concessão. O controlador recusou 60 falhas de leitura do GEM e confirmou oito observações virtuais em modo claro. O leitor em duas passagens aceitou 512 amostras, recusou 476 leituras com falhas e rejeitou seis entradas inválidas em cada arquitetura. O QEMU confirmou a recusa de 38 falhas adicionais durante o serviço. Nas retomadas de alimentação, isolamento e supervisão, o agendador integrado conferiu o GEM na geração da reserva. A conferência detectou uma mudança da rota 2 para a 3 e uma alteração de criptografia que as duas pontas indicavam igualmente, em desacordo com a ficha. O convidado recusou 48 leituras do GEM após falhas da amostra das filas, sem publicar resultado parcial. O estado do GEM continua a depender de uma fonte independente. PC e MIPS emulado · Os 32 pontos da leitura aceitaram o instante anterior ao prazo e recusaram o limite exato sem saída parcial. QEMU · As gerações 255 a 257 tiveram leituras de 23.274, 22.380 e 24.235 ns no motor virtual. Foram recusadas três consultas com a IRQ antiga e três após a parada. |
| [GPON-25](../BACKLOG.md#gpon-25) | QEMU · 352 de 352 ecos UDP e MTU IPv4 de 1.500 bytes. Nas 11 rodadas, cada sentido transferiu 32.768 bytes TCP em sequência e 131.072 no teste simultâneo. Duas execuções divergiram em um pacote em pelo menos uma rodada. Depois da correção, os 44 registros das duas interfaces conferiram com o DMA nos dois sentidos. Após corrigir a função de teste, a rodada 2 atendeu às metas fictícias com MTU 1.500, 32 ecos sem perda, RTT p95 de 98.144 ns e 32.768 bytes TCP por sentido. PC e MIPS emulado · Os contadores TCP recusaram 48 leituras incoerentes e quatro entradas inválidas por arquitetura. QEMU · As 44 medições da rodada arquivada registraram 1.802.240 bytes úteis por sentido, sem retransmissão. Foram contados 510 segmentos sem dados na subida e 446 na descida. |
| [GPON-26](../BACKLOG.md#gpon-26) | QEMU e MIPS emulado · Oito concessões na VLAN 600 e 14 consultas DNS com origem e interface de retorno confirmadas. IPv4 antigo bloqueado em pon0 e cinco VLANs. O leitor rejeitou 104 respostas malformadas e 64 falhas de consulta em PC e MIPS emulado. O QEMU confirmou as rotas IPv4, quatro retiradas e a detecção de dez rotas pela administração. A rodada DHCPv4 teve quatro consultas DNS na reserva da geração 9. Leituras com outra interface, geração antiga, IPv4 residual ou fora do intervalo foram recusadas. Uma execução perdeu a concessão antes da primeira renovação. A repetição concluiu a renovação, a expiração provocada e a remoção da rota. A falha inicial segue sem causa confirmada. O diagnóstico no PC distinguiu a perda inicial em uma captura e conferiu as outras cinco. Recusou 21 omissões, duplicações e alterações das sete mensagens do cliente. A consulta HTTPS por IPv4 falhou na validação do certificado. Com o nome de teste uf-wifi-ram, a VM conferiu 12 respostas da página estática e o filtro aceitou 24 quadros e recusou 96. Faltam o certificado por IP e a validação do isolamento na placa. |
| [GPON-27](../BACKLOG.md#gpon-27) | QEMU · Quatro retiradas e retomadas cronometradas. Cada retomada confirmou dois pedidos e duas respostas OMCI. Os vínculos, a WAN e os contadores coincidiram com as rodadas de tráfego. O teste de isolamento exercitou o adiamento por contenção de RTNL e exigiu a retirada na primeira auditoria efetiva. Duas repetições no Linux 7.3 confirmaram a retomada com a fila de trabalho por CPU. O ensaio do anel compartilhado descartou quatro quadros tardios da PON e encaminhou oito quadros Ethernet ao Linux. O teste do par Ethernet confirmou 96 datagramas por sentido entre duas pilhas IP em 12 medições. A transmissão do GMAC e a entrega na LAN física ainda precisam de medição. Os 13 eventos de LOS da nova rodada coincidiram com a troca da sessão 175 para 176 e da geração 11 para 12. A retirada da rota ficou entre a parada e o pedido de reinício. As quatro recuperações no convidado com retorno de RX2 por registradores mantiveram a retirada da concessão e a retomada do tráfego. As leituras do motor incluíram admissão aberta e motor ocupado. Seis falhas em cada posição de leitura do TX impediram 12 liberações. As quatro recuperações virtuais terminaram com a retomada do serviço. Em três retomadas, o QEMU aceitou 12 observações com as duas admissões abertas e recusou 36 sem admissão completa. Após a parada, aceitou três confirmações de repouso e recusou 45 estados divergentes. O convidado registrou seis leituras com atividade, sete em repouso e dez intervalos. Um retorno à atividade descartou a primeira indicação de repouso. As três tentativas com serviço ativo e as oito com falha injetada conservaram a reserva. A sequência avançou de 3 para 4 no desligamento, para 5 no novo registro e para 6 após a parada final. QEMU · O motor virtual confirmou o estado da rota nas retomadas por alimentação, isolamento e supervisão. Nas três, a medição terminou antes da confirmação do novo caminho IP. |
| [GPON-28](../BACKLOG.md#gpon-28) | Bridge isolada · Por ensaio, o par do AP participou de 192 quadros em sequência, 768 por par e 1.920 com emissores concorrentes. Recuperou DHCP e tráfego. Rádio sem ensaio físico. Passaram 11 testes de consistência dos registros de Wi-Fi. O exemplo fictício cobre seis fases e quatro retomadas. O escopo da entrega segue indefinido. |
| [GPON-29](../BACKLOG.md#gpon-29) | PC · Kit de 66 arquivos reproduzido e conferido. O verificador cruzou 45 artefatos e 30 tabelas, gerou o modelo dos 29 critérios e separou tentativas por ambiente e resultado. As 29 consultas por ID reproduziram todas as dependências verificadas de forma independente. Os 29 critérios físicos continuam abertos. Os cinco arquivos da execução com o leitor GEM foram reproduzidos byte a byte. Dez alterações do resumo e dois registros de falha impediram a exportação. O ensaio com os contadores das duas pontas reproduziu seis arquivos. O verificador recusou 55 alterações sem gerar arquivos parciais. Com a exportação v3, foram recusadas 84 alterações nos registros de rotas e de recepção e três combinações de execuções diferentes. O registro v4 das interfaces preservou as leituras da v3 e incluiu 12 medições de LAN. O verificador recusou 72 alterações do log. O resumo de associação do RX2 foi conferido na reprodução dos seis arquivos. Foram recusadas 13 alterações e uma execução anterior sem os registros completos. O verificador confrontou 34 contadores do GMAC v4 e detectou 35 arquivos inválidos e 34 omissões de linhas na tabela. O reprocessamento da captura exclusiva reproduziu os seis arquivos e recusou 11 alterações do resumo de TX e um console anterior. A conferência do agendador integrado recusou 12 alterações do resumo e um registro anterior sem a nova evidência. A rodada com inventário OMCI reproduziu sete arquivos. A conferência recusou 672 alterações nas linhas de pedidos e cinco capturas incompatíveis ou incompletas sem gravar arquivos parciais. Com os descritores, o reprocessamento reproduziu oito arquivos e recusou oito conflitos de opções e destinos. A captura anterior continuou a reproduzir os sete arquivos originais. A rodada de calibração reproduziu as oito saídas e recusou 11 alterações no resumo sem gravar saídas parciais. O registro de LOS completou nove saídas idênticas no reprocessamento e a conferência recusou 101 alterações de console, dez conflitos de destino e três misturas de rodadas. A captura anterior ainda reproduziu suas oito saídas sem o registro de LOS. O verificador comparou os 39 contadores da versão 5 do GMAC. O reprocessamento das capturas com GMAC v4 e v5 reproduziu as nove saídas de cada execução. Foram recusadas 24 alterações nos registros da IRQ e da memória inativa, sem arquivos parciais. Os registros de memória v1 e v2 reproduziram as nove saídas de cada rodada. A conferência da versão 2 recusou 29 alterações, inclusive a troca do resumo por uma versão anterior. O verificador gerou a lista por ordem de dependência e recusou a omissão, a repetição e a mudança de prioridade de cada um dos 29 itens. A correção do caminho do console permitiu reproduzir três execuções e rejeitar as seis combinações trocadas. O relatório também confere a ficha da OLT com a série arquivada. A verificação da tabela do medidor detectou alterações nos cabeçalhos, unidades e margens, além da troca entre modelo e exemplo. A reprodução identificou a primeira contagem incorreta. A nova tabela confere separadamente 13 medições do controle de gerenciamento e distingue os dois formatos do agendador. O reprocessamento confrontou o novo resumo do RX2 com a configuração do anel, a admissão e a IRQ. A conferência recusou um registro v5 no lugar da nova medição. O reprocessamento reproduziu nove saídas idênticas às originais. O leitor aceitou seis pares válidos de cabeçalho e console e recusou as 30 combinações trocadas. Na segunda execução, a verificação do tamanho e do SHA-256 detectou a troca de um contador por outro válido. A comparação sem escrita confirmou as nove saídas e recusou uma alteração de um byte em cada arquivo. O leitor reproduziu as duas versões da captura dos motores. Aceitou nove pares originais de cabeçalho e console e recusou 72 combinações trocadas. A versão 4 foi reproduzida com as nove saídas idênticas às originais. O validador do perfil de OLT aceitou dez pares de arquivos e recusou as 90 combinações trocadas. O verificador recusou quatro alterações no exemplo de Wi-Fi e oito omissões individuais na tabela. O verificador comparou as nove saídas da captura do GMAC com a reprodução e conferiu as seis contagens de parada. Os arquivos das versões anteriores continuaram legíveis. PC · As dez saídas coincidiram byte a byte. O comparador aceitou doze pares de cabeçalho e console e recusou as 132 combinações entre execuções diferentes. PC · O verificador reproduziu 44 linhas da tabela TCP e recusou 396 alterações isoladas dos contadores. A comparação distinguiu os arquivos v4 das medições disponíveis no v5. O verificador também reproduziu a tabela dos 12 intervalos de administração e recusou o cruzamento de execuções distintas. |
