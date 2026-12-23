# UF-WIFI rev. A · Roteiro até a conexão GPON

**Meta de bancada** — registrar a ONU em uma OLT de teste autorizada, provisionar o serviço e comprovar tráfego nos dois sentidos. O registro, a configuração do serviço e o acesso à internet são três verificações separadas.

**Situação atual** — a versão instalada conhecida é `9c457380`. O último ensaio físico documentado com a imagem de RAM `fc70664e` encontrou a via óptica desligada. A nova versão `21d1b9a1` passou nos testes de software. Na verificação anterior, a conta da bancada não tinha acesso à porta USB. Nesta etapa não houve acesso à serial nem à flash. O agendador físico continua ausente. Mantenha a fibra desconectada.

Marque um item de hardware somente com evidência da placa e da versão em teste. Para cada ensaio, anote data, CRC32, revisão da placa, equipamento, resultado e erro observado. Guarde os registros localmente, sem senhas ou identificadores de assinantes.

## Checklist de software sem a placa

A versão `21d1b9a1` confere a correspondência entre o caminho OMCI, os identificadores de fluxo, as filas e a lista exata de VLANs. A transmissão e a recepção de dados ficam vinculadas à geração do serviço. Ao abrir uma nova concessão, o GMAC identifica os descritores já concluídos em todo o anel. Ele descarta os quadros antigos da porta 5 e preserva os de cobre. A troca de sessão aguarda a devolução dos descritores antigos. O driver verifica o prazo de transmissão, as VLANs da PON na tabela DSA e o prazo de ativação até a confirmação de O5. O QEMU registrou 71 entradas em O5, incluindo 65 ensaios de falha no canal de gerenciamento, nove vencimentos de TO1 e seis falhas no caminho de interrupção. Em uma das ativações, o monitor tratou três eventos GPON pendentes sem depender da entrega da interrupção.

O controlador desativa as VLANs em uso quando o serviço é retirado e impede que uma VLAN da PON seja ligada à bridge da LAN. O LuCI e o gerenciador aceitam apenas IDs de clientes entre 1 e 4083. O ensaio usa um serviço Ethernet bidirecional e um inventário virtual. O suporte da OLT e as características físicas da placa continuam em aberto nas etapas 1 a 7.

- [x] Ampliar o OMCI com criação, alteração, consulta e exclusão de GEM, interligação Ethernet e perfil GAL. Validar referências, repetição e bloqueio administrativo.
- [x] Cobrir as nove classes obrigatórias de GPON da tabela 8-1 da [ITU-T G.988](https://www.itu.int/rec/T-REC-G.988-202211-I/en) no inventário de teste. As classes 2, 5, 7, 256, 257, 262, 263, 266 e 268 têm leitura e participação na MIB. Os dois registros de software são apenas informativos. A classe 272 complementa o serviço Ethernet. O verificador `--perfil-omci` compara classes, instâncias, operações e máscaras com o inventário declarado. O modo `--sequencia-omci` confere a ordem das operações e a leitura da MIB. O exemplo de 42 pedidos foi comparado com o driver em C no PC e no MIPS emulado.
- [x] Processar mensagens OMCI estendidas quando o controlador declarar suporte. Conferir tamanho, CRC e repetição do quadro completo até 1.980 bytes. Testar leituras e alterações nos dois formatos.
- [x] Recuperar o serviço automaticamente quando a reserva estiver ocupada antes de qualquer escrita. Limitar as tentativas e impedir a reativação de uma geração vencida.
- [x] Preparar os buffers e descritores RX de gerenciamento no GMAC. Recusar anel ocupado, dimensões incompatíveis e formato sem suporte. Vincular a memória do anel e conferir duas leituras da configuração antes do pedido OMCI e da resposta. A programação da fila física depende da etapa 5.
- [x] Conferir o tipo de tráfego de recepção e o GEM de transmissão depois da publicação e a cada revalidação. Retirar a geração rejeitada e preservar entradas que mudaram de dono.
- [x] Exportar uma leitura de serviço ativa sem credenciais. Distinguir o formato da última alteração OMCI da capacidade anunciada e tratar criptografia sem confirmação como pendência. Conferir a observação do GEM duas vezes antes de publicar, após abrir as filas e durante a sessão. Recusar 60 falhas simuladas de leitura em quatro momentos.
- [x] Exibir no LuCI a fase da sessão, o canal OMCC, a sincronização da MIB, as filas RX e TX e o estado do serviço. Recusar leituras contraditórias.

Na árvore de desenvolvimento, consulte `openwrt/BENCH.md` para os resultados e `openwrt/gpon/README.md` para os limites do perfil. O kit contém a imagem e as ferramentas de bancada.

## Cobertura das 29 pendências em 21d1b9a1

Os intervalos seguem a ordem das caixas abertas abaixo. A coluna central registra o que foi executado no PC. As caixas continuam abertas até haver evidência da placa.

| Itens | Implementado e verificado sem placa | Falta para fechar |
| --- | --- | --- |
| 1–3 · Console e RAM | Conferência local de imagem, endereços e hashes. Transferência YMODEM entre processos e recepção em pseudoterminal. | Acesso exclusivo à UART, console e boot real em RAM com CRC. |
| 4–7 · Placa e LAN | Verificação do kernel sem MTD, GPIO, I²C, portas DSA, rádio e bridge. O comparador `--arvore` conferiu os 64 nós e as 323 propriedades do DTB e reconheceu o par adicional de limites do initrd. Matriz de conectores, negociação, perdas, vazão e tempo de retorno testada com 16 medições fictícias e quatro relatórios. Conferência das 23 regiões do barramento SoC, da conexão do GMAC0 à porta CPU 9 e das referências de interrupção, clock e reset. Quatro portas virtuais passaram por perda e retorno de enlace. A bridge entregou 480 quadros em 20 caminhos e mais 1.920 em testes por par antes e depois das quedas. Com todos os emissores ativos em concorrência, cada execução entregou outros 4.800 quadros, inclusive 2.880 durante as quedas. As cinco interfaces virtuais recuperaram DHCP e tráfego. O diagnóstico Ethernet salva os contadores do PC e da LAN e compara os anéis do GMAC antes e depois das três sondas. O verificador `--portas` compara quatro relatórios com dados de teste. Conferência local de três amostras com o LuCI e da sequência de retorno com registros fictícios. | Conferir perfil, leituras, DMA, numeração e desempenho das portas. Comprovar o retorno à imagem instalada. |
| 8–12 · Transceptor | Comparação de 73 eventos fictícios de proteção e do histórico de falhas com `--protecao`. O controlador verifica os tempos de estabilização e de desligamento. O teste com relógio simulado cobre 56 cenários por arquitetura. O código GPIO opcional compilou para o kernel MIPS, fora da imagem. Os ensaios com quatro linhas simuladas cobrem 40 recusas e 64 ciclos por arquitetura. Pedido de corte antes da espera pelo NAPI nas quatro perdas de serviço simuladas. Sequência de bloqueio de TX, alimentação com confirmação independente, prazo de partida e conferência dos quatro blocos com transceptor virtual antes e depois do reset. Supervisão da espera mesmo sem IRQ e bloqueio de nova partida após desligamento incerto. Comparação local de potência RX e TX com referência independente, incerteza, tolerância e sequência LOS em arquivos fictícios. | Identificar componente, pinos e polaridades. Implementar as operações elétricas e a tradução do perfil para a revisão medida. Validar calibração e potência. |
| 13–15 · Via e MAC | Preparação, referência, sincronismo e reset no kernel virtual. Testes de prazo nas cinco fases, confirmação de mudança no clock e no reset e recusa de uma liberação após alteração inesperada. Três conferências do GMAC durante a partida com 192 falhas de leitura recusadas antes de O2. Prazo para a supervisão da sessão a partir de O2. Detecção de contador parado ou regressivo, passagem pelo zero e alarmes LOS, LOF e LOM. Verificação das máscaras de interrupção e recuperação de eventos GPON pendentes sem alterar os da LAN. | Confirmar referência, temporização e recuperação da SerDes. Ligar os controles e eventos à placa e verificar a IRQ óptica. |
| 16–18 · DMA e switch | Comparação de quatro descritores OMCI simulados com `--descritores-omci`. Proteção contra troca da memória RX e quatro falhas de configuração no NAPI virtual. Conferência da reserva TX e de todos os descritores RX antes de abrir o canal OMCI. A função `rx_state` informa admissão, máscara e atividade do DMA. O teste no PC e no MIPS confere também 384 combinações de leitura, 33 casos de retenção e 50 falhas de preparo. Antes de armar os descritores, antes de publicar e depois da releitura, o controlador confere o vínculo, o estado dos anéis comuns e a ausência de interrupções de gerenciamento pendentes. A conferência de TX cobre 36.720 disposições de fila, 1.026 combinações de formato e 128 alterações de bits por formato. Duas leituras de oito registradores dos anéis compartilhados no driver. Seis leituras independentes da reserva à parada. Confirmação de admissão e atividade separadas em RX e TX. O controlador recusou 121 falhas de leitura de filas e 39 falhas na conferência da CAM, dos fluxos, do switch e do GMAC antes de publicar. Emulação de 64 falhas de leitura e sete falhas de disposição da memória. Publicação e releitura do anel OMCI, interrupção compartilhada do GMAC, NAPI, retomada sem IRQ e retenção até parada confirmada. Isolamento CPU–PON, nova varredura completa após reset, programação e releitura das VLANs por serviço em tabela virtual, preservação da LAN e conferência dos fluxos de dados. Reutilização de SID e VLAN com descritores antigos nos dois sentidos. Teste de fila cheia, falhas de TX, prazos vencidos e recepção fora de ordem pelo NAPI. | Confirmar formato, filas e registradores do GMAC. Integrar a fonte física da interrupção. Validar o modo da porta 5 e a atribuição de VLANs do perfil da OLT. Medir isolamento e parada sob carga. |
| 19–24 · Registro e serviço | Ativação até O5, perda do sinal ou da confirmação de alimentação com DMA pendente e novo registro com provisionamento OMCI em ambiente virtual. Comparação de oito capturas da ONU virtual e verificação de quatro sequências de falha e recuperação, com estado simulado do GEM confirmado nos dois extremos de cada ensaio. O comando `--serie-qemu` confere também a continuidade entre os registros. | Definir OLT, perfil e instrumentação. Integrar temporização, autenticação provisionada e inventário real. Conferir registro e recuperação nos dois lados. |
| 25–29 · Rede e relatório | UDP, TCP, MTU, rota e DNS locais. Renovação e perda da concessão DHCP no cliente MIPS, mudança de DNS e bloqueio de IPv4 antigo em `pon0` e nas VLANs virtuais 0, 202, 303, 600 e 4083. DHCP em quatro portas e no lado Ethernet de um AP simulado. Perda de sinal, alimentação, isolamento e prazo de supervisão com sockets abertos. O comando `--trafego` confere onze rodadas com MTU, UDP e TCP simultâneos, 14 consultas DNS e a duração das quatro recuperações. Com `--serie-qemu`, compara o ZIP, a WAN e os contadores da mesma execução. Guia e registro de ensaio no kit. | Medir acesso real, falhas de energia e sinal, recuperação e Wi-Fi por rádio. Registrar os resultados e o procedimento de retorno comprovado. |

Após extrair o kit, execute `sh onu-id offline`. O exemplo `sh onu-id offline --comparar openwrt/gpon/exemplo-servico.json --json` usa dados fictícios. Para comparar o exemplo de OLT com uma captura do driver virtual, use `sh onu-id offline --olt openwrt/gpon/exemplo-olt.json --onu openwrt/gpon/exemplo-onu.txt --json`. Para verificar uma sequência fictícia de recuperação, use `sh onu-id offline --recuperacao openwrt/gpon/exemplo-recuperacao.json --json`. O resultado não atualiza as caixas. Veja o formato no `LEIA-ME.md` do kit ou em `openwrt/gpon/BANCADA.md` na árvore de desenvolvimento.

**Retorno previsto para um futuro ensaio em RAM** — mantenha a fibra desconectada e não grave a imagem nem altere o ambiente persistente. Ao reiniciar, confira a versão instalada `9c457380`, o perfil e a LAN antes de repetir o ensaio. Em caso de divergência, interrompa o teste e preserve os registros. A retomada após esta versão de RAM ainda precisa de confirmação.

## 1. Preparar o PC e a imagem

- [x] Compilar o kernel MIPS e o OpenWrt com LuCI, conferir o CRC32 e repetir a compilação com comparação byte a byte.
- [x] Testar o controlador no QEMU sem placa de rede, o LuCI em MIPS e a bridge Linux isolada.
- [x] Identificar o CP2102 no PC e verificar a presença de `fuser`, `sb` e pySerial.
- [x] Disponibilizar `./onu-id diagnostico` para verificar o kit e a porta sem abrir a serial. No ZIP, use `sh onu-id diagnostico` após configurar `UF_SERIAL`.
- [x] Distinguir os kernels de `077b2c6c` e `15685690` no PC, mesmo com o utilitário GPON idêntico nas duas imagens.
- [ ] Liberar a porta serial para a conta da bancada e confirmar que outro terminal não está usando o adaptador.
- [ ] Confirmar o console UART a 115200 8N1 e registrar se a placa está no Linux ou no U-Boot. Se houver erros de recepção, resolver antes de transferir a imagem.
- [ ] Carregar a versão de RAM do kit no U-Boot, verificar o CRC recebido e conferir a inicialização sem gravação persistente.

## 2. Conferir a placa sem fibra

- [x] Confirmar em uma versão anterior duas cópias íntegras e iguais do perfil óptico de fábrica, LAN3, interrupção do switch e VLAN 600.
- [ ] Repetir as verificações na imagem atual. Conferir árvore de dispositivos, GPIO reservados, ausência de MTD, rádio desligado e `pon0` fora da bridge.
- [x] Exibir a via, o reset e os controles digitais no LuCI e rejeitar leituras contraditórias no teste MIPS.
- [ ] Executar `sh onu-id conferir` no kit. Comparar as três leituras do perfil, modo da via, reset e seletores de clock e rajada com o LuCI. Registrar o resultado.
- [ ] Validar o novo caminho DMA Ethernet nas quatro portas. Anotar numeração física, negociação, perda, erros, vazão e recuperação após queda do enlace.
- [ ] Confirmar que o reinício devolve a versão instalada e preserva o perfil original. Manter o procedimento de recuperação disponível.

## 3. Identificar e controlar o transceptor

- [x] Reler A0, A2, A4 e APC após o reset com TX bloqueado, sem reaplicar o perfil. Testar divergências nos quatro blocos, oito erros de leitura SMBus e perda do bloqueio ou do prazo na última amostra.

- [x] Validar a estrutura do perfil Europa, a leitura dos blocos A0, A2, A4 e APC e o descarte de estado parcial no teste virtual.
- [x] Validar o cliente antes de pedir energia, reservar o segmento em cada grupo de quatro leituras e exigir o comprimento exato dos blocos. Testar leituras SMBus no kernel virtual, conferir o perfil novamente antes da partida e interromper a sessão simulada se o bloqueio de TX falhar.
- [x] Limitar o tempo entre o pedido de alimentação e a preparação da interrupção. Verificar o prazo, a alimentação e o bloqueio de TX em 22 pontos da aplicação e 18 da releitura do perfil.
- [x] Supervisionar o transceptor virtual enquanto a partida não é solicitada. Testar prazo vencido, perda de confirmação de alimentação e falha do bloqueio de TX antes da IRQ.
- [x] Exibir o estado da proteção, a última falha monitorada, a fase e o total de ocorrências no LuCI e em `uf-gpon guard`. Manter bloqueada a nova associação após desligamento sem confirmação.
- [ ] Identificar o componente montado, sua revisão e o mapa elétrico de TXDIS, TXPWR, interrupção e I²C. Obter esquema ou medições da placa.
- [ ] Confirmar polaridade, sequência de alimentação e bloqueio físico independente do laser durante partida, falha e desligamento. Registrar medições com instrumentos adequados.
- [ ] Verificar a rota I²C0 e a compatibilidade com os demais pinos. Integrar o cliente do transceptor após confirmar endereço, temporização e leitura sem efeitos colaterais.
- [ ] Implementar o controle físico de alimentação e bloqueio, a tradução do perfil para a revisão confirmada e a leitura independente dos valores aplicados.
- [ ] Validar a calibração, a detecção de perda de sinal e as medições ópticas na bancada isolada. Um indicador de software não comprova a potência.

## 4. Inicializar a via e o MAC

- [x] Recusar a partida sem prazo de supervisão da sessão. Testar renovação após uma verificação completa e vencimento antes e durante uma verificação em O2. Confirmar a polaridade da interrupção depois do reset.

- [x] Testar em memória a ordem das operações, os limites de espera, os erros de barramento e a perda de sincronismo.
- [ ] Medir a referência e determinar como verificar o sincronismo da SerDes. Confirmar dependências com o switch e a recuperação após reset interrompido.
- [ ] Integrar o preparo da via 0, o reset do MAC e os controles de clock e rajada com bloqueio físico confirmado. Verificar a transição de reset e o estado dos enlaces de cobre.
- [ ] Confirmar recepção estável, alarmes LOS, LOF e LOM, contador de quadros e IRQ GPON. A interrupção da LAN testa apenas a rota compartilhada.

## 5. Integrar DMA e isolamento do switch

- [x] Validar a reserva de transmissão do GMAC, a configuração do anel de gerenciamento, cada descritor e a interrupção pendente com o canal fechado. Conferir a reserva novamente durante a sessão.

- [x] Repetir a verificação de isolamento após o reset da via. Testar máscara, cinco condições das portas, presença da PON na última entrada de VLAN, erro de barramento e prazo vencido na metade da varredura. Confirmar que nenhuma entrada foi alterada pelo controlador.

- [x] Recusar a associação de `pon0` e das VLANs da PON à bridge no Linux virtual. Recusar interfaces 802.1ad, empilhadas ou com ID reservado pelo switch.
- [x] Validar os IDs de 1 a 4083 e os contadores no LuCI, no gerenciador e no leitor do PC. Preservar a interface substituída por outra com o mesmo nome e índice diferente.
- [x] Validar em software a reserva de oito respostas OMCI, a fila RX dedicada, o retorno dos descritores, a saturação, a troca de revisão e o encerramento com quadros pendentes.
- [x] Conferir todos os descritores de recepção antes de abrir uma nova geração. Processar a PON dentro da sessão e manter a LAN no caminho DSA. Recusar uma entrega direta à interface inferior sem o descritor correspondente.
- [x] Testar no QEMU uma fila mista com 64 posições, lacuna, quadro de cobre e erros de endereço e fim de anel. Conferir o descarte de quadros anteriores e a reutilização das posições pelo serviço novo.
- [x] Validar a geração, o SID e a VLAN em cada envio de dados pelo GMAC. Bloquear a troca de serviço no QEMU com descritores pendentes e manter a reserva OMCI durante a saturação da fila.
- [x] Detectar falha do comando de TX, troca do endereço e vencimento do prazo na verificação do serviço e na devolução do descritor. Separar os contadores da LAN, de OMCI e de dados da PON no driver.
- [x] Testar no QEMU a recepção OMCI pelo NAPI do Linux, a espera com a interrupção mascarada e a retomada após a liberação de uma vaga na fila.
- [x] Recuperar no QEMU duas conclusões DMA sem interrupção entregue, com e sem evento de gerenciamento registrado. Preservar o evento da LAN e conferir uma única resposta por pedido.
- [x] Manter o prazo original do quadro retido até a admissão na fila. Interromper a sessão virtual se vencer o prazo de um descritor retido ou de uma cópia na fila.
- [x] Descartar conclusões da revisão anterior ao reprovisionar o serviço. Testar um anel cheio e um quadro fora de ordem após uma lacuna. Conferir os contadores acumulados no LuCI e em `uf-gpon dma`.
- [x] Integrar o despacho de interrupções ao GMAC no kernel MIPS. Testar no QEMU eventos simultâneos com a LAN, dois casos de chegada de quadros durante a reativação da interrupção e cinco falhas da fonte simulada.
- [x] Ligar o controlador ao driver de transmissão do GMAC no kernel MIPS. Testar no QEMU a reserva de espaço, a suspensão e retomada da LAN, a falha do comando de envio, a conclusão tardia e o desligamento da interface. Conferir a ordem das respostas na fila compartilhada e rejeitar 159 alterações de um bit na devolução de descritores de dados PON e outras 159 em descritores de gerenciamento.
- [x] No controlador virtual, recusar um tipo de recepção inesperado ao abrir o serviço e um GEM de transmissão divergente ao renovar a oferta. Testar o desligamento pelo monitor periódico com a via ainda sincronizada. Verificar o mapa de filas no PC e em MIPS emulado, incluindo a retenção das tabelas após uma parada sem confirmação e o bloqueio após perda da associação ao GMAC ou remoção incerta da CAM.
- [ ] Confirmar no GMAC o formato OMCI recebido, origem, motivo, SID, tamanho, deslocamento, FCS, tratamento de CRC e bit 27 de TX. Preservar as etiquetas DSA da LAN.
- [ ] Reservar as filas físicas e integrar as interrupções do GMAC ao NAPI na placa. Validar a publicação, a confirmação e a parada de DMA. Medir prazos e garantir que a memória não seja reutilizada antes da parada confirmada.
- [x] Integrar a tabela de VLANs ao driver DSA na compilação MIPS. No controlador virtual, examinar 4.096 entradas e verificar cinco condições de porta, 20 falhas de barramento, perda de confirmação, mudança de proprietário e atualização da LAN.
- [x] Conferir as entradas da PON antes e depois da publicação do serviço e na renovação. Varrer também as entradas sem concessão e retirar a sessão se a porta 5 aparecer na VLAN reservada 4084.
- [ ] Confirmar o controle da porta 5, das tabelas de fluxo e das VLANs no switch físico. Integrar o perfil autorizado da OLT ao agendador da placa. Conferir isolamento entre LAN, gerenciamento e dados em carga e durante falhas.

## 6. Registrar a ONU e provisionar o serviço

- [x] Testar 25 falhas antes e depois de enfileirar a confirmação de Configure_Port-ID. Manter o canal fechado e não repetir a confirmação. Testar vencimento no meio da mensagem, quatro divergências ao abrir e seis falhas com o canal em serviço, incluindo a divergência entre a fila de respostas e o GMAC.

- [x] Simular atraso do monitor em O5 enquanto o kernel aguarda a liberação do bloqueio de rede. Recusar dados e OMCI antes da limpeza. Conferir a retirada da concessão, o descarte de DMA antigo e a nova ativação.

- [x] Testar o prazo TO1 durante a preparação e a espera em O3 e O4 e até a confirmação final de O5. Conferir os contadores do controlador virtual em `uf-gpon gtc` e validar a leitura no LuCI com dados simulados.
- [x] Simular O1 a O5, resposta de serial, atribuição de ONU-ID, ranging, requisição de registro com dados fictícios e falhas de ativação.
- [x] Testar OMCI básico, descoberta, leitura e reinício da MIB, T-CONT, GEM e retirada e restauração do serviço.
- [x] Simular perda de sinal em O5 com uma recepção ainda sem interrupção e uma resposta em trânsito. Confirmar retorno a O1, limpeza da MIB e novo registro até O5. Repetir as transações OMCI e rejeitar os eventos da sessão anterior.
- [x] Conferir a captura de `uf-gpon binding` durante o serviço, após o reprovisionamento e após a perda de sinal simulada. Invalidar a leitura anterior e recusar alterações de criptografia na mesma geração.
- [ ] Identificar OLT, versão, perfil de serviço e método de registro da bancada. Confirmar cadastro da ONU com seu próprio identificador autorizado.
- [ ] Registrar o modelo do medidor, atenuação, potência no ponto de teste e capacidade de medir rajadas. Confirmar com o técnico a montagem isolada e o procedimento de retorno.
- [ ] Confirmar a ordem de bytes do slot automático e os tempos de rajada. Integrar os eventos físicos ao controlador, testar O2, O3, O4 e O5 e conferir o resultado na OLT.
- [ ] Integrar o método de autenticação provisionado, se exigido. Manter segredos fora dos relatórios e descartar os dados temporários ao encerrar a sessão.
- [ ] Validar o canal de gerenciamento com a OLT. Confirmar o inventário real, as instâncias, os atributos, o formato OMCI escolhido e os objetos adicionais exigidos pelo perfil contratado.
- [ ] Verificar OMCC, Alloc-ID, T-CONT, GEM, filas, criptografia negociada e VLANs na OLT e na ONU. Validar reconfiguração, queda de sinal e novo registro.

## 7. Demonstrar tráfego e fechar o ensaio

- [x] Bloquear a reabertura de cada VLAN direta com IPv4 da sessão anterior e a concessão sem tag com IPv4 residual em `pon0`. A leitura de WAN é específica da VLAN 600. Manter a proteção após a retirada parcial de dois endereços, aceitar uma nova configuração após a limpeza e sinalizar o bloqueio no LuCI e no verificador offline.
- [x] Testar o cliente DHCP MIPS sem encerrar o processo após a primeira concessão. Conferir renovação por temporizador, mudança de DNS, tentativas sem resposta, retirada do IPv4 e das rotas, nova descoberta e liberação explícita na mesma sessão GPON virtual.

- [x] Obter oito endereços distintos com o cliente DHCP MIPS na VLAN 600 do QEMU. Conferir o endereço, a rota até o DNS local e a retirada do serviço em quatro falhas. Verificar o IPv4 residual antes de retirar apenas o endereço de teste.
- [x] Expor a situação da VLAN 600 no LuCI e em `uf-gpon wan`. Comparar a geração e a autorização com a leitura da ONU e conferir o serviço da OLT em arquivos locais com `onu-id offline --olt … --onu … --wan …`.
- [x] Conferir que as VLANs 303 e 600 em uso ficam desativadas ao mudar o serviço OMCI, mesmo quando os dois IDs continuam autorizados na nova geração.
- [x] Injetar perda de sinal e da confirmação de alimentação com sockets abertos em `pon0.600`. Conferir a interrupção do tráfego UDP e a perda da rota para o par. Encerrar as conexões de teste, reativar a VLAN após novo registro virtual e repetir o tráfego nas mesmas portas.
- [x] Testar ARP, UDP e TCP bidirecionais nas interfaces virtuais `pon0`, `pon0.600` e `pon0.303`.
- [x] Verificar tráfego, MTU, rota temporária e DNS na VLAN 600 antes e depois da perda de sinal simulada. Recusar a ativação da VLAN enquanto a sessão estiver inativa.
- [x] Repetir o tráfego IP na VLAN 600 após o descarte de ofertas inconsistentes no QEMU. Incluir no kit os exemplos e o comparador de arquivos locais com saída em JSON.
- [x] Simular perda da confirmação da alimentação em O5, com RX e TX de gerenciamento pendentes e sem alarme GPON. Conferir descarte do estado anterior, novo provisionamento e tráfego IP na VLAN 600.
- [x] Comparar três leituras completas do controlador virtual em cada falha de sinal, alimentação, isolamento e supervisão. Conferir a retirada do serviço, a troca de sessão e o avanço das filas. Manter a criptografia pendente se não houver confirmação.
- [x] Auditar a recepção no intervalo entre a falha e a retomada do tráfego. Conferir `uf-gpon ingress` no QEMU e as leituras equivalentes no LuCI. Validar no PC arquivos de recuperação v1, v2 e v3.
- [x] Cruzar as leituras da concessão com a mesma interface WAN antes, durante e depois de cada falha no formato v4. Exigir bloqueio do IPv4 residual e verificar a pausa antes de reabrir a VLAN 600 na nova geração.
- [x] Conferir o saldo de descritores de dados nas quatro falhas. Mostrar os contadores em `uf-gpon data` e no LuCI. Verificar no PC se as pendências foram descartadas antes da retomada, com suporte aos relatórios anteriores.
- [x] Medir no QEMU o tempo de ida e volta de datagramas identificados e a transferência TCP nos dois sentidos. Verificar a perda da rota e a interrupção do tráfego após falha de isolamento com as conexões abertas.
- [ ] Confirmar a VLAN do serviço e o método de acesso. Medir tráfego real nos dois sentidos, MTU, perda, latência e vazão com destino de teste autorizado.
- [ ] Testar endereçamento, rota e DNS do serviço sem depender de outra interface do PC. Confirmar que a rede de administração continua isolada.
- [ ] Repetir com quedas de energia, perda de sinal, saturação e troca de serviço. Conferir ausência de pacotes da sessão anterior e recuperação da LAN.
- [ ] Se o Wi-Fi fizer parte da entrega, testar associação, DHCP, tráfego e recuperação do AP. Validar repetição apenas no modo usado na bancada.
- [ ] Consolidar os resultados, limitações e instruções de recuperação. A instalação permanente é uma decisão separada e não faz parte do teste em RAM.

## Registro de bancada

| Data e CRC32 | Etapa | Equipamento e revisão | Resultado observado | Próxima ação |
| --- | --- | --- | --- | --- |
| | | | | |
