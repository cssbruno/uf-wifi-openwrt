# UF-WIFI rev. A · Perfil persistente de bancada

O arquivo `ROADMAP.md` do kit contém o checklist de testes locais e as etapas que ainda exigem a placa e uma OLT de bancada.

**Mantenha a fibra desconectada.** Esta imagem permite editar o serial GPON e o MAC de `pon0`, consultar o controlador e testar o processamento local de quadros. O driver ainda não inicializa a parte óptica da placa. O teste local não confirma emissão de luz, registro na OLT ou acesso à internet.

## Conferência no PC sem USB

Use Python 3 na pasta extraída do ZIP. Estes comandos não consultam a placa, a porta serial nem a rede.

```sh
sh onu-id offline
sh onu-id offline --comparar openwrt/gpon/exemplo-servico.json --json
sh onu-id offline --olt openwrt/gpon/exemplo-olt.json --onu openwrt/gpon/exemplo-onu.txt --json
sh onu-id offline --recuperacao openwrt/gpon/exemplo-recuperacao.json --json
sh onu-id offline --recuperacao openwrt/gpon/exemplo-recuperacao-wan.json --json
```

O primeiro comando valida a imagem de RAM, o kernel e a árvore de dispositivos. Confira o CRC32 `21d1b9a1`. Para verificar também os arquivos auxiliares do ZIP, use `sha256sum -c SHA256SUMS`. No diretório de trabalho acima do repositório, a opção equivalente é `./onu-id offline`.

O segundo comando compara os dois registros **fictícios** do exemplo. Para uma análise futura, use uma cópia local de até 64 KiB com as mesmas chaves `olt` e `onu`. Os caminhos relativos partem da pasta do utilitário. Preencha cada lado com uma leitura independente do mesmo serviço e da mesma sessão. Não inclua serial GPON, senha, SLID, chaves ou dados pessoais. Campos extras ou repetidos invalidam o arquivo.

- Informe a fase como número em `estado` (5 corresponde a O5), o ONU-ID em `onu_id` e o formato `basico` ou `estendido` em `omci`.
- Use números para `omcc_gem`, `alloc_id`, `tcont`, `gem`, `fila_us` e `fila_ds`. Confira se os dois lados usam os mesmos identificadores de fila e de T-CONT.
- Use `true` ou `false` em `criptografado` e `sem_tag`. Em `vlans`, liste os IDs sem repetição. A ordem não importa.

O terceiro comando usa um JSON fictício só da OLT e uma linha gerada pela ONU virtual. O JSON da OLT tem as mesmas chaves do objeto `olt` do primeiro exemplo, sem o nível externo. A leitura da ONU segue o formato `binding=v1` do comando `uf-gpon binding` no OpenWrt. A captura é uma única linha sem prompt. A saída `binding=unavailable` indica que não há um serviço ativo confirmado para comparar. O verificador no PC lê arquivos locais. Ele não abre uma conexão com a ONU nem com a OLT.

A sessão, a revisão e a geração identificam o momento da leitura no controlador durante a mesma inicialização. Use a leitura correspondente do lado da OLT. O verificador não consegue determinar a origem nem a data dos arquivos. O campo `omci` descreve a última alteração aplicada ao serviço. O suporte a mensagens estendidas, por si só, não determina esse valor. O campo `criptografado=?` deixa o resultado pendente e retorna 1, mesmo que a OLT indique criptografia desativada. No QEMU, a tabela virtual fornece uma leitura independente do estado do serviço. A placa ainda precisa de uma fonte real dessa informação.

O resultado indica campos divergentes sem imprimir os valores. O código de saída é 0 para uma verificação bem-sucedida, 1 para divergências ou serviço incompatível com este perfil e 2 para erro no arquivo ou na imagem. Mesmo leituras idênticas precisam indicar O5, Alloc-ID compatível, GEMs distintos e ao menos um tipo de tráfego autorizado. A comparação não verifica a negociação de criptografia, o registro real nem o acesso à internet.

### Comparação local da árvore de dispositivos

O comando abaixo compara o DTB do kit consigo mesmo. É uma referência para verificar a instalação do comparador no PC.

```sh
sh onu-id offline --arvore openwrt/UF-WIFI.dtb --json
```

Na referência, espere 64 nós, 323 propriedades, `bytes_identicos` verdadeiro e nenhuma divergência. Para conferir outra árvore, substitua o último caminho por uma **cópia binária local** já obtida na inicialização que está sendo avaliada. Use FDT de até 16 KiB. Guarde a origem e o identificador do kernel separadamente. Evite compartilhar a árvore bruta.

O comparador verifica as reservas de memória, os nós e os valores das propriedades. O carregador pode acrescentar em `/chosen` o par `linux,initrd-start` e `linux,initrd-end`, ambos com quatro bytes e com início menor ou igual ao fim. Nesse caso, são 325 propriedades e duas adicionais aceitas. Diferenças na organização binária podem existir mesmo quando os campos conferem. A saída mostra nomes conhecidos do kit e omite os valores da captura.

O resultado não comprova a origem do arquivo, a ocupação dos pinos, os níveis elétricos ou o estado dos dispositivos. GPON-04 ainda exige comparar a árvore ativa, o estado dos pinos, MTD, rádio e interfaces na mesma inicialização.

### Perfil OMCI antes da bancada

```sh
sh onu-id offline --perfil-omci openwrt/gpon/exemplo-perfil-omci.json --json
```

O exemplo contém 13 pedidos fictícios para as dez classes implementadas. Use somente identificadores, nomes de operações e máscaras. Não inclua valores de atributos, mensagens brutas ou credenciais. Declare o inventário disponível em `inventario` (`ausente`, `basico` ou `estendido`), a instância do `tcont` e as instâncias de `ctp`, `gal` e `iw`. Use `null` para uma dessas três entidades ausentes. O ponto de interligação Ethernet depende de CTP e GAL.

Cada pedido informa o formato básico ou estendido, a classe, a instância, a operação e a máscara com quatro dígitos hexadecimais. Use `0000` nas operações sem máscara. A análise indica pedidos incompatíveis e respostas Get básicas que ultrapassariam 25 bytes de atributos. A ordem de provisionamento, os valores, o inventário físico e a aceitação pela OLT exigem confirmação separada.

### Ordem dos pedidos OMCI

Para uma lista em ordem cronológica, use o mesmo formato de perfil com a opção abaixo. O exemplo de 42 pedidos cobre uma leitura completa antes e outra depois da criação dos objetos. A saída JSON mostra cada pedido, a linha solicitada da MIB quando aplicável e as classes dinâmicas restantes.

```sh
sh onu-id offline --sequencia-omci openwrt/gpon/exemplo-sequencia-omci.json --json
```

O modelo começa após a abertura do canal de gerenciamento, com o T-CONT declarado e sem GEM CTP, GAL nem interligação Ethernet. Cada linha representa uma nova transação. Retire retransmissões da lista. O programa considera que os valores são válidos e o responsável pelas filas aceita a alteração. Um pedido incompatível com a ordem mantém o estado anterior e produz uma divergência. Se a estrutura do perfil for inválida, a análise de ordem não começa.

| Pedido | Conferência |
| --- | --- |
| `mib_upload` | Congela a lista de instâncias e máscaras da MIB naquele momento. Uma nova leitura substitui a anterior. |
| `mib_upload_next` | Pede a próxima linha, começando pelo índice zero, no formato em que a leitura começou. O exemplo curto de 13 pedidos solicita uma das dez linhas previstas. O resumo indica explicitamente quantas foram solicitadas. |
| `create` | A classe 266 exige as instâncias de 268 e 272. Cada classe dinâmica tem uma única instância neste driver. |
| `get` e `set` | A instância dinâmica precisa existir. Máscaras não revelam o valor configurado nem comprovam a alocação. |
| `delete` | É necessário retirar a classe 266 antes de excluir o CTP ou o GAL que ela referencia. |
| `mib_reset` | Descarta a leitura em andamento e retira as instâncias dinâmicas. A leitura seguinte precisa começar novamente. |

Uma leitura parcial é permitida. O código de saída zero indica consistência das operações apresentadas. Confirme os prazos, os números de sequência reais, os valores, a sincronização e o aceite da OLT em ensaio separado.

### Descritores de gerenciamento OMCI

Para conferir o exemplo no kit extraído, use o primeiro comando. O segundo também compara a sessão da ONU, o GEM do OMCC, a origem e o SID com os registros de serviço e de filas.

```sh
sh onu-id offline --descritores-omci openwrt/gpon/exemplo-descritores.json
sh onu-id offline --descritores-omci openwrt/gpon/exemplo-descritores.json \
  --olt openwrt/gpon/exemplo-olt.json --onu openwrt/gpon/exemplo-onu.txt \
  --filas openwrt/gpon/exemplo-filas.json --json
```

O arquivo `v1` traz quatro amostras sintéticas. O pedido básico e a resposta têm 48 bytes cada. O pedido estendido tem 1.980 bytes e a resposta tem 22. As duas últimas amostras usam a última posição de cada anel para testar o bit de fim. O exemplo descreve o formato que o driver espera. A escrita do GMAC físico ainda precisa ser medida.

| Campo | Como preparar o registro |
| --- | --- |
| `origem`, `crc32`, `epoch`, `omcc_gem`, `sid_omcc` | Identificar a origem como `simulacao` ou `bancada`. Usar a mesma imagem e sessão em todos os arquivos. O SID de sete bits identifica o fluxo de gerenciamento. O GEM é um identificador de doze bits. |
| `estendido` | Indicar a capacidade em teste. Incluir ao menos uma amostra básica de cada sentido. Se a capacidade estiver ativa, incluir também uma estendida por sentido. O formato do último pedido no vínculo pode ser básico. |
| `rx` | Informar posições, passo em bytes e deslocamento. Repetir os três valores em duas leituras independentes. Declarar em `base_confere` se a base coincidiu com a reserva. |
| `tx` | Informar posições, fila da API e valor de consulta. O modelo espera fila 4 e `poll` igual a 1. |
| `publicado` e `devolvido` | Usar palavras já interpretadas pela CPU, cada uma com oito dígitos hexadecimais minúsculos. Na ordem, usar `opts1`, `opts2`, `opts3` e, apenas no TX, `opts4`. Omitir a palavra de endereço em ambos os sentidos. |
| `indice`, `bytes_omci`, `dma_confere`, `fcs_no_buffer`, `integridade_omci` | Contar posições a partir de zero. Informar o tamanho da mensagem, a correspondência do mapeamento, a presença de FCS Ethernet e o resultado da verificação de integridade feita na origem. |

Use `null` em uma palavra ou confirmação desconhecida. A comparação sinaliza a pendência e não recalcula a integridade sem a mensagem. Não inclua endereços DMA, conteúdo de pacotes, identificadores do equipamento ou credenciais. Campos extras, chaves duplicadas e palavras com largura incorreta invalidam o arquivo. Os códigos de saída são 0 para campos coerentes, 1 para divergências e 2 para entrada inválida. Nenhum deles comprova a entrega na fibra.

### Filas e fluxos autorizados

```sh
sh onu-id offline --olt openwrt/gpon/exemplo-olt.json \
  --onu openwrt/gpon/exemplo-onu.txt --filas openwrt/gpon/exemplo-filas.json --json
```

O exemplo contém três rotas de teste, a oferta e seis leituras do agendador virtual no QEMU. A oferta e o vínculo da ONU selecionam a segunda rota. As observações são comparadas com essa rota, mesmo quando outra combinação também seria autorizada para o mesmo serviço. A opção `--filas` também pode ser combinada com `--wan`. Use arquivos da mesma inicialização e intervalo. O programa não configura o agendador nem consulta o hardware.

| Dados do registro de filas | Origem e uso |
| --- | --- |
| `crc32`, `origem` | Versão da imagem de RAM e origem declarada, `simulacao` ou `bancada`. |
| `sid_omcc`, `slot_omcc` | Fluxo de gerenciamento e posição da alocação implícita. Nenhuma direção de dados pode usar o SID de gerenciamento. A posição da alocação só é compartilhada quando o Alloc-ID é o próprio ONU-ID. |
| `rotas` | Combinações aprovadas para o agendador. Informar T-CONT, instância do GEM CTP, filas e descritores nos dois sentidos, SID de recepção e transmissão, posição física, tipo de tráfego, permissão sem etiqueta e lista ordenada de VLANs. |
| `oferta` em `v2` e `v3` | Pedido capturado na reserva. Informar sessão, revisão, geração, ONU-ID, Alloc-ID, GEM, instância CTP, descritores e SIDs. O controlador obtém o T-CONT, as filas e a política de VLAN do vínculo da ONU. |
| `leituras` em `v2` e `v3` | Uma linha por observação, com `fase`, instante monotônico `ns` em nanossegundos, sessão, revisão, geração, disposição das filas e os estados booleanos de RX e TX. Os instantes devem ser estritamente crescentes. |
| `rx_ocioso` e `tx_ocioso` em `v3` | Informar em cada leitura se os motores de dados já concluíram os acessos da geração. Registrar cada sentido de forma independente. Não deduzir esses valores de `rx_ativo`, `tx_ativo` ou do retorno do comando de parada. |
| `leitura` em `v1` | O formato anterior continua aceito. Contém somente a observação com RX e TX ativos. Ele não permite verificar o ciclo de reserva. |

Em `v2` e `v3`, siga a ordem abaixo. Para um valor sem confirmação, use `null` na leitura. Uma lacuna impede a aprovação do ciclo.

| Fase | Momento | RX e TX |
| --- | --- | --- |
| `reserva` | Antes do primeiro acesso à CAM | Fechados |
| `programacao` | Após programar as tabelas e associar o GMAC | Fechados |
| `conferencia` | Após conferir outra vez a CAM, o switch e os anéis, imediatamente antes de publicar | Fechados |
| `publicacao` | Primeira confirmação após abrir os fluxos | Abertos |
| `supervisao` | Uma ou mais leituras durante o serviço | Abertos |
| `parada` | Após a suspensão, antes de liberar as tabelas | Fechados |

O exemplo atual usa `v3`. Em `reserva`, `programacao`, `conferencia` e `parada`, a admissão dos dois sentidos deve estar fechada e os dois motores devem estar ociosos. Em `publicacao` e `supervisao`, o estado de cada motor pode variar com a carga. A indicação de atividade continua obrigatória. Os valores de `rx_ocioso` e `tx_ocioso` são booleanos. Um valor `null` mantém a leitura pendente.

O resultado `drenagem_conferida` só pode ser verdadeiro em um ciclo completo `v3`. Uma captura `v2` coerente continua válida para as etapas e a admissão, com `drenagem_conferida` igual a `false`. O formato `v1` compara apenas uma observação. Nenhum desses arquivos confirma a devolução de buffers do GMAC compartilhado. Use os contadores de dados para essa análise separada.

O comando confere o pedido, a ordem e as observações. Os tempos do QEMU não definem prazos para a placa. A saída `ciclo_conferido` se refere às filas. Para avaliar também OLT, ONU e WAN, confira a lista completa de `divergencias`.

A linha de `uf-gpon binding` identifica a sessão e as filas do serviço. A posição física, os fluxos, o tipo de tráfego e os estados de habilitação exigem uma leitura separada do agendador. Ela está disponível apenas no modelo de teste. Não transcreva as rotas esperadas como se fossem medições. O programa rejeita rotas ambíguas, VLANs fora dos limites e misturas de campos de rotas distintas. Os relatórios não precisam de identificadores de assinante nem material de autenticação.

### Registros do bloqueio de TX e da alimentação

```sh
sh onu-id offline --protecao openwrt/gpon/exemplo-protecao.json --json
```

O comando usa registros existentes e não aciona a placa. O arquivo `exemplo-protecao.json` usa **tempos e limites fictícios**. Os instantes, a incerteza e os limites documentados estão em microssegundos. Não os use como especificação da placa. Sem documento da revisão ou medição válida, registre `null` no campo correspondente e mantenha a pendência. Mantenha a fibra desconectada.

O arquivo declara origem (`simulacao` ou `bancada`), CRC32 da imagem, incerteza absoluta por instante e limites documentados. O formato `v1` inclui os quatro primeiros ensaios. O `v2` inclui os sete, com 59 eventos. O exemplo `v3` tem 73 eventos nos mesmos sete ensaios e inclui os limites usados pelo controlador. Cada ensaio descreve uma tentativa independente. Informe se os registros pertencem à mesma inicialização dentro daquela tentativa, se o retorno da alimentação é independente do comando e se a inibição permaneceu confirmada entre as amostras. Os campos booleanos descrevem o estado físico interpretado. O programa não deduz polaridade de pinos.

| Ensaio | Marcos entre o início da conferência e a parada | Histórico esperado em `uf-gpon guard` |
| --- | --- | --- |
| `partida` | Perfil conferido, ainda sob inibição | Histórico anterior mantido |
| `reset` | Perfil conferido, reset e nova conferência | Histórico anterior mantido |
| `erro_i2c` | Erro de comunicação na verificação do perfil | Uma falha `profile` na fase 0 |
| `perda_alimentacao` | Retorno da alimentação perdido durante o preparo e ainda ausente ao desligar | Uma falha `supply` na fase 0 |
| `dma_antes_reset` | `perfil_conferido`, `falha_dma` | Uma falha `dma` na fase 0 |
| `dma_apos_reset` | `perfil_conferido`, `reset`, `perfil_reconferido`, `falha_dma` | Uma falha `dma` na fase 0 |
| `dma_antes_o2` | `perfil_conferido`, `reset`, `perfil_reconferido`, `isolamento_conferido`, `falha_dma` | Uma falha `dma` na fase 0 |

Nos três últimos casos, registre `falha_dma` no instante da falha observada. O tempo de desligamento inclui o intervalo até o pedido de corte. A causa e a fase de `guard` são iguais nos três casos. Para distinguir o momento da falha é preciso ter os marcos anteriores registrados na mesma tentativa. Se faltar algum deles, a sequência permanece inconclusiva. Não provoque falhas físicas para preencher o arquivo.

Cada linha registra o instante, o evento, a inibição e a alimentação observadas. `pedir_energia` e `desligar` descrevem o instante imediatamente anterior ao comando. A estabilização vai da confirmação da energia até o início da verificação. O intervalo de partida vai do pedido até o último marco da tabela. O tempo de desligamento termina na última confirmação da ausência de energia e começa no início da parada ou, nas falhas, no instante da falha.

No formato `v3`, o trecho final de cada tentativa contém quatro registros em ordem. Cada registro deve incluir a confirmação da inibição de TX.

| Evento | O que registrar |
| --- | --- |
| `inicio_parada` | Entrada do controlador na parada, antes do fechamento das filas ou de qualquer comando de corte. |
| `desligar` | Instante imediatamente anterior ao pedido de corte. A alimentação ainda está presente, salvo no ensaio de perda da alimentação. |
| `corte_observado` | Primeira leitura independente de alimentação ausente após o pedido. |
| `desligado` | Segunda leitura independente de alimentação ausente, depois de conferir a inibição novamente. |

Mantenha os limites documentados da revisão em `limites_us`. Em `controlador`, registre separadamente os três valores positivos de 32 bits configurados pelo responsável pela placa. O programa confere a configuração mesmo que todas as medições individuais estejam dentro dos limites da revisão.

| Campo | Comparação |
| --- | --- |
| `settle_us` | O valor precisa alcançar o mínimo documentado e caber no prazo de partida. A espera observada até o perfil precisa atingir esse valor. |
| `startup_timeout_ms` | Único campo em milissegundos. A conversão exata em microssegundos precisa respeitar o máximo documentado. O último marco de partida precisa ocorrer antes do vencimento. |
| `shutdown_timeout_us` | O valor precisa respeitar o máximo documentado. O intervalo desde `inicio_parada` até `desligado` pode atingir esse valor. A verificação externa inclui também o tempo de reação à falha. |

#### Prazos de retorno da alimentação

Em cada ensaio `v3`, o comparador calcula dois máximos com a incerteza dos dois extremos. O primeiro vai de `pedir_energia` a `energia_presente`. O segundo vai de `desligar` a `corte_observado`. No caso `perda_alimentacao`, a energia já estava ausente quando o controlador pediu o corte. O segundo intervalo mede quanto demorou a observação após o pedido. Ele não demonstra que o comando provocou uma transição.

Se o responsável pela placa usar o controle por GPIO e fornecer os prazos do componente, acrescente o objeto opcional `gpio` no mesmo nível de `controlador`. Este trecho usa números **fictícios**, apenas para testar o exemplo de sete ensaios no PC.

```json
"gpio": {"rise_us": 30, "fall_us": 20, "poll_us": 2}
```

Os três campos usam microssegundos inteiros positivos de 32 bits. Um `null` indica que falta o dado. O intervalo solicitado entre consultas, `poll_us`, não pode superar nenhum dos dois prazos. Os máximos observados precisam ficar estritamente abaixo de `rise_us` e `fall_us`. No exemplo, o máximo de presença é 29 µs e o de ausência é 19 µs ou 14 µs. A igualdade com o prazo indica vencimento. Sem o objeto, `gpio_informado` fica falso e os dois intervalos são informativos.

A medição externa começa imediatamente antes do comando. A rotina do controlador também gasta tempo nas verificações de entrada. Esses intervalos não medem a frequência real das consultas nem garantem que o controlador cumpriu todos os prazos internos. Os tempos da revisão, a polaridade e os retornos elétricos seguem sem validação física.

Nos formatos anteriores, o instante do pedido serve como início da parada normal e há uma única confirmação da ausência de energia. Não complete um registro antigo duplicando essa leitura. Os tempos de um arquivo de exemplo são independentes dos tempos usados pelo QEMU.

O comparador soma a incerteza dos dois extremos para conferir máximos e a subtrai para conferir o mínimo. Se os intervalos de dois eventos consecutivos se sobrepõem ou se tocam, a ordem fica inconclusiva. Um contador saturado impede conferir quantas falhas ocorreram. Um estado final `blocked` exige manter a partida interrompida. Um resultado sem divergências só confirma a coerência dos campos declarados.

### Medições ópticas já registradas

```sh
sh onu-id offline --medicoes openwrt/gpon/exemplo-medicoes.json --json
```

O exemplo tem origem `simulacao`. Use `bancada` somente para medições reais já disponíveis. Mantenha a fibra desconectada nesta etapa. O comando compara arquivos no PC, sem acionar o transceptor. Registre o CRC32 da RAM, a atenuação em dB, a capacidade do medidor de captar rajadas TX e o alarme LOS com sinal, durante a perda e após o retorno. A sequência esperada é `[false, true, false]`.

Use textos decimais com ponto e até três casas para potências em dBm, incerteza, atenuação e tolerância em dB. Use `null` para uma medida ou confirmação ausente. Para RX e TX, o erro máximo é a diferença absoluta entre ONU e referência externa mais a incerteza do instrumento. A tolerância precisa de justificativa própria. Os números do exemplo são fictícios.

Seguindo o [guia do UF-WIFI](https://dl.ui.com/qsg/UF-WIFI/UF-WIFI_EN.html), o verificador exige que o intervalo da referência com incerteza fique entre −28 dBm e o limiar de sinal forte de −8 dBm em RX, excluindo o próprio limiar. Em TX usa a [faixa nominal de +1,5 a +5 dBm](https://techspecs.ui.com/uisp/fiber/ufiber-wifi?s=us). Um resultado sem divergências informa apenas coerência do registro. O programa não atesta a calibração, a origem das leituras ou a segurança para habilitar TX.

### WAN na VLAN 600

Acrescente `--wan` à comparação de OLT e ONU quando o ensaio exigir IPv4 na VLAN 600. Este exemplo usa somente arquivos fictícios do kit.

```sh
sh onu-id offline --olt openwrt/gpon/exemplo-olt.json --onu openwrt/gpon/exemplo-onu.txt --wan openwrt/gpon/exemplo-wan.txt --json
```

Na imagem de RAM, a leitura **Rede / GPON → WAN na VLAN 600** também está disponível em `uf-gpon wan`. O comando não ativa a WAN. O driver identifica a VLAN pelo vínculo com `pon0` e conta os endereços IPv4 sem revelar seus valores. A configuração inicial conserva `proto none` e `auto 0`.

| Campo | Interpretação |
| --- | --- |
| `ifindex` | Índice da interface local. Zero indica que a VLAN não foi encontrada. |
| `generation` | Geração atual do serviço de dados. Zero indica que a concessão não foi confirmada. |
| `allowed` | A concessão atual permite a VLAN 600. |
| `up`, `carrier` | Interface aberta e enlace informado pelo kernel. |
| `ipv4` | Quantidade de endereços. Um endereço pode permanecer após a perda de serviço. |
| `stale` | Na versão `wan=v2`, o valor 1 indica que o driver bloqueia a reabertura por haver IPv4 da concessão anterior. |

Quando o serviço muda e a VLAN 600 ainda tem endereços IPv4, o driver fecha a interface e conserva os endereços. O LuCI mostra **Reabertura bloqueada · IPv4 da sessão anterior**. O bloqueio permanece mesmo se a nova concessão também autorizar a VLAN 600. Ele termina quando o responsável pela configuração retira o último IPv4 da lista antiga. É possível configurar um novo endereço estático antes de reabrir a interface. Um ciclo administrativo de fechamento e abertura na mesma sessão não aciona a proteção.

A proteção cobre cada VLAN 802.1Q direta da sessão anterior, inclusive a VID 0, mesmo que esteja administrativamente fechada. Um IPv4 residual em `pon0` impede a abertura de outro serviço sem tag. A retirada do último endereço libera apenas a interface correspondente. A leitura `uf-gpon wan` continua específica da VLAN 600. O driver preserva endereços, rotas e DNS configurados pelo administrador. Verifique quem configurou os endereços e preserve as configurações necessárias antes de alterar a interface.

Para comparar arquivos da mesma inicialização, capture `uf-gpon binding` antes e depois de `uf-gpon wan`. Confirme que as duas leituras de serviço são iguais. Salve apenas uma delas em `--onu` e a linha completa `wan=v2` em `--wan`. O verificador aceita também as capturas `wan=v1` de kits anteriores. Nessas capturas, o estado do bloqueio é desconhecido. A opção exige a mesma geração, autorização para a VLAN 600, interface aberta, enlace e pelo menos um IPv4. Um endereço residual em uma interface inativa gera um aviso. O verificador não identifica a origem do IPv4, o servidor DHCP, a rota ou o DNS. O DHCP só foi exercitado no ambiente virtual.

### Recuperação de uma falha

O comando com `--recuperacao` usa um exemplo fictício. Ele compara três momentos de **uma mesma inicialização**. Se o controlador reiniciou ou houve várias falhas entre as leituras, registre ensaios separados. O campo `crc32` precisa coincidir com a imagem local. O campo `motivo` aceita `signal` para sinal, `supply` para perda da confirmação de alimentação do transceptor, `isolation` para isolamento do switch ou `watchdog` para vencimento do prazo de supervisão da sessão.

| Momento | Leituras do controlador | Leitura da OLT |
| --- | --- | --- |
| `antes` | Serviço ativo em O5 e proteção em `running` | Serviço esperado antes da falha |
| `durante` | `binding=unavailable`, proteção em `idle`, uma nova ocorrência na fase 5 | Não incluir o campo `olt` |
| `depois` | Novas sessão e geração, uma entrada a mais em O5 e avanço de RX e TX de gerenciamento | Serviço esperado na nova sessão |

Use os campos `onu`, `guard`, `gtc`, `dma`, `data` e `ingress` para as linhas completas de `uf-gpon binding`, `uf-gpon guard`, `uf-gpon gtc`, `uf-gpon dma`, `uf-gpon data` e `uf-gpon ingress`. Em cada momento, confira a leitura de serviço antes e depois dos contadores. Descarte a amostra se o serviço mudar entre as duas leituras. A revisão pode recomeçar na nova sessão. A OLT pode autorizar outras VLANs depois da falha. Cada lado é comparado com a leitura correspondente daquele momento.

O exemplo `exemplo-recuperacao.json` usa `recuperacao` na versão `v3`. Para isolar a troca de sessão, mantenha a VLAN de dados sem tráfego entre as leituras `durante` e `depois`. Faça a última leitura após a nova concessão e antes de retomar o tráfego. Nesse intervalo, cada descritor que ficou pendente na falha deve aparecer entre os descartes. Novas publicações ou conclusões impedem confirmar o descarte isoladamente. Uma falha de DMA ou um contador saturado também deixa a análise pendente. O contador de quadros aceitos pela PON também deve permanecer estável durante a pausa. A contagem de descartes por inatividade pode ficar em zero quando nenhum quadro chega.

O arquivo `exemplo-recuperacao-wan.json` usa a versão `v4` para acompanhar a mesma interface VLAN 600 com IPv4. Além dos campos de `v3`, inclua quatro leituras de `uf-gpon wan` no formato `wan=v2`. Use o mesmo índice de interface durante todo o ensaio.

| Campo | Momento da coleta |
| --- | --- |
| `antes.wan` | Serviço de origem ativo com IPv4 e portadora. |
| `durante.wan` | Sem autorização, geração zero e interface fechada. Se restar IPv4, o bloqueio `stale=1` deve estar ativo. |
| `depois.wan` | Nova geração autorizada e interface ainda fechada, sem IPv4 anterior. Colete os contadores de recuperação nesta pausa. |
| `depois.wan_ativa` | Após reabrir a interface e obter IPv4 na nova geração. Não substitua os contadores coletados na pausa. |

As leituras mostram contagens e gerações. Confirme a atribuição do endereço, a rota, o DNS e o tráfego em ensaios separados. Para outro serviço ou para uma interface recriada durante a falha, use `v3` para verificar apenas a recuperação GPON.

Cada arquivo deve usar uma única versão nas três leituras. O formato `v2` não inclui `ingress` e confere apenas a transmissão de dados. O formato `v1` não inclui `ingress` nem `data`. Ambos continuam aceitos.

O verificador aceita somente os campos do exemplo e não reproduz as linhas originais na saída. Um contador que recua ou uma leitura de criptografia sem confirmação produz uma pendência. A perda da confirmação elétrica do transceptor com o controlador ligado é diferente de um reinício completo da placa. Os arquivos locais não comprovam a origem das amostras nem o tempo de recuperação.

### Série de quatro recuperações virtuais

Para verificar o arquivo da execução do QEMU sem extraí-lo, use o comando abaixo no repositório. Dentro do kit extraído, use `sh onu-id offline --serie-qemu` com o caminho absoluto do ZIP da simulação, que é distribuído separadamente.

```sh
python3 -B openwrt/offline.py --serie-qemu openwrt/QEMU-21d1b9a1.zip --json
```

O campo `gerenciamento` mostra a variação dos contadores de pedidos aceitos e respostas concluídas até a falha e durante a retomada. Uma diferença entre esses contadores não mede a ocupação da fila. A verificação acusa saturação nos contadores de proteção, gerenciamento e GTC.

Na sequência programada do convidado há uma solicitação adicional com resposta adiada nas falhas de sinal, alimentação e supervisão. No teste de isolamento, os dois contadores ficam estáveis até a queda. Na retomada de cada caso, o convidado envia dois pedidos OMCI e recebe duas respostas. O comparador do ZIP confere esses números, a ausência de eventos inesperados da fila e a ausência de novos vencimentos de TO1 ou erros de interrupção. A comparação de um registro individual permite outros volumes.

O verificador aceita o ZIP original com quatro registros v4, em ordem de perda de sinal, falha na confirmação de alimentação, perda de isolamento e vencimento do prazo de supervisão. Confere o CRC da imagem, os dois lados do serviço simulado, a retirada e a retomada da WAN, o descritor pendente, o descarte com serviço inativo e o IPv4 residual. Entre ensaios, confere se a sessão continua, se os contadores acumulados avançam ou ficam estáveis e se a interface continua a mesma. As gerações podem avançar dentro de uma sessão por causa das tentativas de serviço recusadas.

O código 0 indica coerência dos registros virtuais. O código 1 indica uma pendência ou divergência. O código 2 indica erro de formato, entrada ou verificação da imagem. Para registros individuais de bancada, use `--recuperacao`.

### Tráfego e recuperação no QEMU

O kit traz uma captura das 11 rodadas executadas em duas pilhas IPv4 do convidado virtual. O teste ocorreu sem placa de rede externa. Para abrir a tabela, use o primeiro comando na pasta extraída. O segundo confere também as leituras do ZIP de recuperação da mesma execução. Ajuste o caminho do ZIP se ele estiver em outra pasta.

```sh
sh onu-id offline --trafego openwrt/gpon/exemplo-trafego.json
sh onu-id offline --trafego openwrt/gpon/exemplo-trafego.json --serie-qemu ../QEMU-21d1b9a1.zip --json
```

| Campo | Como interpretar |
| --- | --- |
| Interface e concessão | Duas rodadas em `pon0`, uma na VLAN 303 e oito na VLAN 600. A leitura da concessão precisa permanecer igual nos dois extremos da medição. A VLAN 600 usa o cliente DHCP MIPS. |
| MTU IPv4 | Nos dois sentidos, a pilha confirmou MTU 1.500 com fragmentação proibida, entregou 1.472 bytes úteis UDP e recusou localmente 1.473 bytes úteis. |
| Ida e volta | Cada rodada tem 32 ecos UDP de 1.024 bytes. Os tempos p50 e p95 são os valores nas posições 16 e 31 da lista ordenada, incluindo o tempo de resposta do par. |
| TCP por sentido | Primeiro o teste envia 32.768 bytes na subida, depois a mesma carga na descida. A taxa útil usa os bytes recebidos e o tempo de cada transferência. |
| Tráfego simultâneo | Antes de ler as respostas, o programa envia nos dois sentidos. O UDP usa oito datagramas de cada tamanho, com 64, 512, 1.280 e 1.472 bytes. O TCP usa 16 blocos de 8.192 bytes. Cada ponta compara o conteúdo recebido. A taxa por sentido divide a carga de uma ponta pela duração comum. |
| DNS e administração | Cada consulta usa um nome novo no domínio de teste. O programa confere a origem escolhida pelo kernel e a interface de retorno. Há três consultas adicionais na obtenção, renovação e recuperação da concessão temporizada. O par virtual não tem rota para a administração. |
| Contadores e falhas | A janela de dados inclui ARP, TCP, UDP e DNS. O verificador exige avanço nos dois sentidos, saldo de TX correto e ausência de novos erros e descartes. A falha é provocada depois dessa janela. |

O tempo de fechamento vai da solicitação de falha até a confirmação da interface fechada. O tempo de retomada parte do mesmo instante e termina após a primeira troca UDP de 1.472 bytes nos dois sentidos da nova geração. Inclui o tempo do roteiro, do novo provisionamento e do DHCP. Os tempos e as taxas são do emulador. Não use esses números para definir metas na fibra.

Sem o ZIP adicional, o campo `serie_conferida` fica falso. Com o ZIP, o programa compara seu SHA-256, os vínculos da ONU, as leituras da WAN e a sequência dos contadores. Dois ensaios com o mesmo CRC da RAM podem ter resultados diferentes. Mantenha os arquivos de cada execução juntos. O formato aceita exclusivamente o ensaio virtual descrito aqui.

### Contadores de uma porta Ethernet

O diagnóstico opcional `guarded.py status --ethernet` requer o console da placa e um cabo dedicado em etapa futura. Antes e depois dos três pings locais, registra a variação de RX, TX, erros e descartes nos dois extremos. Recusa troca de interface, oscilação do enlace, regressão dos contadores e amostras insuficientes. As contagens incluem o tráfego de fundo do intervalo. Anote o conector físico, a porta lógica, a velocidade e o duplex. A medição de vazão sustentada é um ensaio separado.

Com `--save` e `--ethernet` juntos, o diagnóstico guarda o resultado Ethernet e as três amostras ópticas no relatório privado. Uma falha de Ethernet conserva as leituras ópticas já concluídas. O campo `ethernet.verified` classifica a troca local de pacotes. O campo `exit_code` continua descrevendo apenas o diagnóstico óptico. Os dados Ethernet salvos não incluem o nome da placa de rede do PC, endereços ou a resposta bruta do ping.

Depois de coletar os relatórios, use o comando abaixo no PC com os respectivos caminhos. Os nomes são ilustrativos.

```sh
sh onu-id offline --portas lan1.json lan2.json lan3.json lan4.json --json
```

A conferência aceita de um a quatro relatórios já salvos, em qualquer ordem. O [guia do UF-WIFI](https://dl.ubnt.com/qsg/UF-WIFI/UF-WIFI_BR.html) informa velocidades de LAN de 10, 100 ou 1.000 Mbit/s. O verificador sinaliza outras velocidades e amostras com a porta testada inativa ou com enlace forçado. Ela compara o SHA-256 da imagem local, exige uma única LAN com enlace nas três leituras, confronta essa porta com a interface aprendida e verifica os contadores e as três respostas nos arquivos. Ausência de uma porta, repetição, amostra incompleta ou contadores incompatíveis retornam código 1. A comparação não identifica o conector físico nem confirma a origem dos arquivos. Registre separadamente a numeração externa e os ensaios de vazão e recuperação.

### Comparar vazão e recuperação das quatro portas

O arquivo `exemplo-lan.json` contém uma **simulação**. A numeração dos conectores, as metas e os tempos são fictícios. O primeiro comando lê apenas o exemplo. O segundo é para dados já registrados na mesma versão e nas mesmas condições dos quatro relatórios.

```sh
sh onu-id offline --matriz-lan openwrt/gpon/exemplo-lan.json --json
sh onu-id offline --matriz-lan matriz.json --portas lan1.json lan2.json lan3.json lan4.json --json
```

| Campo | Como interpretar |
| --- | --- |
| `origem`, `crc32` | Use `simulacao` ou `bancada` e o CRC32 da imagem da tentativa. Cada relatório adicional de `--portas` deve pertencer à mesma imagem. |
| `conector`, `porta`, `phy` | Identifique cada posição externa de 1 a 4 e anote a interface aprendida. O arquivo da placa associa `lan1` a `lan4` aos PHY 0 a 3, nessa ordem. O número externo precisa de observação independente. |
| `carga_bytes` | Tamanho fixo da carga útil por quadro de teste. Use o mesmo formato e equipamento nas quatro portas. |
| `enviados`, `recebidos`, `duracao_us` | Registre quadros de teste transmitidos e recebidos uma única vez no destino correto e o intervalo em microssegundos. Faça uma janela por sentido antes e outra depois da queda. Não use como volume de teste os contadores que incluem tráfego de fundo. |
| `velocidade_mbps`, `duplex`, `gmac` | Anote o valor negociado, `full` ou `half`, e a leitura `matched`, `unavailable` ou `mismatch`. A comparação sinaliza mudança de negociação ou ausência de confirmação dos anéis. |
| `erros`, `descartes`, `quadros_fora_da_porta` | Some as variações de erros e descartes nas duas pontas em cada etapa. Conte separadamente os quadros de teste destinados a uma porta que apareceram em outra. |
| `queda_confirmada`, `retorno_ms` | Registre se o enlace caiu e o tempo desde a reconexão até o primeiro tráfego confirmado nos dois sentidos. |
| `limites` | Defina com a bancada a vazão mínima em Mbit/s, a perda máxima em partes por milhão e o tempo máximo de retorno em milissegundos. Use inteiros. Uma meta `null` deixa o resultado inconclusivo. |

A vazão em Mbit/s corresponde aos bits úteis recebidos divididos pelos microssegundos do intervalo. A perda em ppm corresponde à fração de quadros ausentes multiplicada por um milhão. O comparador aplica as metas antes do arredondamento. O arquivo exige as quatro portas e as 16 medições. Sem os relatórios, `portas_conferidas` continua falso. A validação do arquivo não atesta a origem das medições, a numeração física ou o comportamento das quatro portas em carga simultânea.

## Conferir três leituras e o retorno com arquivos locais

Os dois exemplos são simulações. Nenhum destes comandos abre a UART ou reinicia a placa.

```sh
sh onu-id offline --amostras openwrt/gpon/exemplo-amostras.json
sh onu-id offline --retorno openwrt/gpon/exemplo-retorno.json
```

### Três amostras e painel do LuCI

Para uma futura coleta em bancada com UART disponível, a opção `conferir --relatorio` salva um arquivo privado no PC depois de três leituras estáveis. O coletor compara o identificador do kernel com o kit nas duas extremidades. Ele também exige que o identificador de inicialização do Linux permaneça igual e o descarta. Se uma verificação falhar, a coleta termina sem gerar um registro de sucesso. O relatório omite os dados de identidade e os bytes de calibração.

O campo `luci` começa em `null`. Preserve o original. Na mesma sessão, atualize **Rede / GPON**. Em uma cópia do arquivo, use a estrutura do exemplo e transcreva os quatro valores do painel, sem copiar os resultados de teste.

| Campo em `luci` | Linha do painel | O que a comparação confere |
| --- | --- | --- |
| `perfil` | Perfil óptico de fábrica | Duas cópias conferidas em RAM |
| `via` | Via óptica | Desligada, modo `0x1f` nas três amostras |
| `reset` | Reset do MAC GPON | Sem confirmação, com os dois bits em zero |
| `controles` | Controles digitais | Texto correspondente a `clock_stop`, `override125` e `burst_override` |

A opção `--amostras` mostra as três linhas e compara a transcrição com os seletores. Sem a leitura do LuCI, a comparação fica pendente. Ela não mede frequência, sincronismo, calibração ou emissão.

### Retorno à imagem instalada

A opção `--retorno` compara três registros declarados, na ordem `antes`, `ram` e `depois`. Para esta unidade, as extremidades devem indicar `9c457380` e o centro deve coincidir com o CRC32 da imagem local. Use o mesmo conector e o mesmo modo em um ensaio sem mudança de configuração. Em cada fase, registre integridade do perfil, modo `auto` ou `bench`, VLANs locais, acesso ao LuCI e quantas das três sondas tiveram resposta. A VLAN 600 deve existir nas três fases. A lista final deve coincidir com a inicial, em qualquer ordem.

Declare `inicio_automatico`, `sem_nova_carga` e `perfil_preservado` somente com base em observações independentes. Para um dado desconhecido, mantenha a chave e use `null`. Marque `origem` como `bancada` apenas para uma tentativa real. Em caso de diferença, interrompa o ensaio e guarde os registros. O verificador não identifica o banco em uso nem demonstra sozinho que houve reinício.

## Versão de RAM 21d1b9a1

Na máquina virtual, o controlador confirma o bloqueio de TX e a alimentação antes de aplicar o perfil. Se a interrupção do switch estiver ocupada ou a polaridade for incompatível, ele desliga a alimentação simulada sem alterar a interrupção. Se o desligamento não for confirmado, uma nova associação fica bloqueada. A placa ainda não tem as operações elétricas necessárias para executar esse caminho.

O autoteste `uf-gpon test-reset` incluído nesta imagem usa somente memória e dados artificiais. A linha `UF RESET SIM ONLY` identifica a verificação de cinco prazos, três operações sem alteração confirmada e seis leituras incompatíveis durante o reset. O ensaio separado do QEMU interrompeu cada uma das cinco fases antes de abrir uma sessão. Esses resultados não comprovam o reset na placa.

O controlador compara a configuração dos anéis Ethernet antes de preparar a via, depois do reset e ao terminar as verificações de VLAN e interrupção. Cada conferência lê oito registradores duas vezes. Se houver divergência, a partida é interrompida antes de O2. O diagnóstico `last=dma phase=0` também pode indicar uma reserva anterior ou uma transferência PON pendente. Preserve o registro e confira a fase e a causa antes de interpretar o resultado.

No preparo do RX de gerenciamento, o controlador volta a conferir os anéis compartilhados antes de armar os descritores, imediatamente antes de publicar o endereço e depois da releitura da configuração. Ele exige admissão fechada, motor ocioso, interrupção mascarada e ausência de evento pendente. A indicação `shared=matched` sozinha não confirma essas condições. Um evento pendente interrompe o preparo e permanece sem confirmação. Anote a etapa e o estado de cada fonte de interrupção.

Na perda de serviço que exige parada completa, o controlador fecha a fila de gerenciamento e impede o rearmamento da interrupção. Em seguida solicita e verifica o desligamento óptico antes de esperar o NAPI terminar. As quatro interrupções do ensaio virtual confirmam essa ordem. O tempo de corte físico continua sem medição.

### Estado da recepção de gerenciamento

O driver exige que o responsável pelo GMAC informe separadamente se a fila admite quadros, se a interrupção de gerenciamento está mascarada e se o DMA concluiu seus acessos. Um retorno incompleto interrompe a operação. A leitura precisa funcionar com as interrupções locais desativadas e preservar eventos pendentes da LAN.

Antes de confirmar a configuração do canal e novamente depois de enfileirar a confirmação, o controlador exige fila fechada, interrupção mascarada e DMA ocioso. Ao abrir a fila, confere a configuração do anel e a abertura antes de aceitar pedidos. Durante o serviço a máscara acompanhada pelo NAPI precisa coincidir com a leitura. Na parada, só apaga os descritores e os buffers depois de receber a confirmação do responsável pelo DMA e reler os três indicadores em estado de repouso.

O controlador conserva a identidade do anel, as duas áreas de memória e suas dimensões desde a associação. Antes de processar cada pedido OMCI e de enviar a resposta, ele exige duas leituras completas de base, quantidade, passo e deslocamento. Uma divergência interrompe a sessão. Se a memória mudar enquanto o controlador aguarda a parada, o vínculo fica retido para evitar a limpeza do buffer errado.

A imagem não fornece os registradores físicos dessa fila na UF-WIFI. O QEMU usa um dispositivo virtual e inclui falhas em que o comando aparenta sucesso, mas a interrupção mantém o estado anterior.

### Reserva e parada das filas de dados

O controlador exige um perfil de rotas fornecido pelo responsável pelo hardware. Uma oferta nova fora desse perfil não substitui uma concessão ativa. Na reserva, a posição do T-CONT, o tipo de tráfego e o mapa do switch precisam coincidir antes de qualquer comando às tabelas de fluxo. O driver verifica as duas direções fechadas na reserva e antes de publicar, abertas depois da publicação e na supervisão e novamente fechadas antes de retirar as entradas. Antes do primeiro comando, da publicação e da liberação das tabelas, o controlador exige a confirmação de que os motores não têm trabalho pendente. Ele relê as duas CAMs com as filas fechadas e volta a verificar a atribuição da OLT e o estado independente do GEM antes de chamar `publish`. Ele não envia comandos à CAM com os fluxos abertos. Uma parada incerta, a perda da associação com o GMAC ou um erro na retirada da CAM bloqueiam novas reservas. A imagem de RAM não inclui as rotas fictícias do QEMU.

### Anéis compartilhados do GMAC

Na imagem de RAM, `uf-gpon gmac` procura um único arquivo `/sys/class/net/*/uf_gmac_rings`. A leitura exige `CAP_NET_ADMIN`. O diagnóstico não liga a interface, não configura filas nem grava registradores. O driver compara duas vezes os campos estáveis de oito registradores com o formato, a capacidade RX e os endereços dos anéis do próprio GMAC. Ele omite os endereços no relatório.

| Retorno | Interpretação |
| --- | --- |
| `gmac=v1 shared=matched` | As duas leituras conferem. A entrega de tráfego e a fila OMCI ainda precisam de ensaios próprios. |
| `gmac=v1 shared=down` | A interface está inativa. |
| `gmac=v1 shared=layout` | A disposição ou a capacidade dos anéis é inválida. |
| `gmac=v1 shared=mismatch` | Um campo lido diverge da configuração esperada. |
| `gmac=v1 shared=unavailable` | Faltam dados do controlador ou houve erro de leitura. |

Sem um único arquivo legível, o comando devolve `gmac=unavailable` e código 1. Uma leitura negada ou ocupada também invalida a coleta. Em `guarded.py status --ethernet`, a primeira leitura precede os três pings e a segunda vem depois da amostragem dos contadores. O verificador `--portas` exige `gmac_before` e `gmac_after` iguais a `matched` em cada relatório. Registros antigos sem esses campos não comprovam esta etapa.

### Recepção de dados da PON

No LuCI, abra **Rede / GPON** e confira **Quadros recebidos da PON** e **Descartes por troca ou perda de serviço**. A leitura local `uf-gpon ingress` consulta os mesmos contadores. Sem agendador associado ao GMAC, o resultado previsto é `ingress=unavailable`.

| Campo | O que o GMAC registra |
| --- | --- |
| `accepted` | Quadros da porta 5 admitidos em `pon0` após conferir a geração, o fluxo, a etiqueta e a VLAN. |
| `stale` | Quadros dessa porta já concluídos antes da nova concessão, inclusive após uma lacuna na fila. |
| `inactive` | Quadros da porta 5 que chegaram sem serviço ativo. |
| `rejected` | Quadros recusados na validação de dados, como um SID divergente ou uma VLAN indevida. |

Essas contagens acompanham o GMAC e param em 4.294.967.295. Os quadros de cobre seguem para o DSA. Erros de descritor antes da classificação ficam nas estatísticas do GMAC. Os descartes por revisão em `uf-gpon dma` pertencem à fila OMCI. O campo `accepted` não comprova entrega à aplicação. Ainda falta medir se a placa realmente interrompe e esvazia o fluxo anterior antes da troca.

### Transmissão de dados da PON

Em **Rede / GPON**, consulte **Descritores DMA de transmissão da PON** e **Eventos do DMA de transmissão**. O comando de leitura `uf-gpon data` mostra os mesmos dados. Sem GMAC associado, o comando retorna `data=unavailable` e o LuCI indica **Sem leitura**. Esse é o estado previsto na placa enquanto faltar o agendador físico.

| Campo | Significado |
| --- | --- |
| `posted` | Descritores de dados entregues ao DMA, inclusive quando o comando de envio falhou depois da entrega. |
| `completed` | Devoluções válidas na sessão ativa, dentro do prazo do agendador. |
| `discarded` | Devoluções rejeitadas ou cancelamentos após parada confirmada. |
| `pending` | Descritores ainda reservados. O valor pode diminuir. |
| `busy` | Envios de dados recusados por falta de vaga. Oito posições ficam reservadas para OMCI enquanto o canal está associado. |
| `faults` | Falhas de mapeamento, comando de envio, endereço, formato do descritor ou prazo. Um mesmo descritor pode gerar mais de um evento. |

Os totais acompanham o anel do GMAC entre sessões e param em 4.294.967.295. Antes da saturação, `posted` deve ser igual a `completed + discarded + pending`. Uma conclusão indica que o controlador recuperou o buffer. A recepção na outra ponta exige medição independente. A troca de serviço aguarda a devolução dos descritores antigos mesmo se o identificador do fluxo e a VLAN forem reutilizados.

O software desta versão exige que o GMAC preserve os campos do descritor TX ao devolver a posse. Confira essa hipótese na revisão da placa para os quadros de dados PON e de gerenciamento. Registre somente os campos verificados e os totais de divergências. Se o hardware gravar informações de estado sobre esses campos, o formato precisa ser revisto antes de ativar o caminho.

O controlador também compara as respostas OMCI pendentes com suas posições na fila do GMAC, inclusive quando há tráfego de cobre entre duas respostas. Uma divergência interrompe a sessão. O indicador `faults` acima é exclusivo dos dados da PON. Confira separadamente os contadores em `uf-gpon dma` e o estado de proteção em `uf-gpon guard`.

### Recepção OMCI

Em **Rede / GPON**, consulte **OMCI desde a inicialização** e **Eventos do DMA de recepção**. O comando `uf-gpon dma` lê os mesmos contadores no OpenWrt. A leitura é local e não inicia uma sessão. Os valores persistem entre tentativas até a recriação do controlador. Cada contador para em 4.294.967.295.

| Campo | O que o controlador contabiliza |
| --- | --- |
| `rx` | Pedidos aceitos na fila de software, inclusive os que depois forem descartados. |
| `tx` | Respostas com conclusão confirmada na ordem de envio. |
| `stalled` | Descritores que precisaram aguardar uma vaga na fila. |
| `stale` | Descritores descartados por mudança de revisão ou vínculo. |
| `recovered` | Retomadas pelo monitor ao encontrar um descritor concluído sem interrupção entregue. |
| `expired` | Falhas por vencimento do prazo de recepção na fila ou no descritor retido. |

Compare duas leituras do mesmo controlador durante o ensaio. Uma diferença entre RX e TX pode incluir mensagens inválidas, quadros retirados no encerramento ou envios ainda em andamento. Esses números não comprovam registro ou tráfego na fibra.

### Supervisão da partida e da sessão

O responsável pelo hardware precisa definir um prazo para a partida. A contagem começa no pedido de alimentação e inclui a espera entre a preparação do perfil e o início da sessão. O controlador verifica a alimentação e o bloqueio de TX durante essa espera, inclusive antes de haver uma interrupção disponível. Se uma confirmação falhar ou o prazo vencer, ele solicita o desligamento. O controlador confere os quatro blocos do perfil antes e depois do reset da via. Uma divergência interrompe a partida antes de O2.

Após a entrada em O2, um segundo prazo limita o intervalo entre verificações completas. O valor `last=watchdog` indica que a supervisão da sessão venceu. O controlador recusa novas admissões de dados e de OMCI. A retirada do serviço e a liberação dos descritores dependem da execução do kernel e da confirmação de parada do DMA. O prazo usado no QEMU serve apenas para a emulação. A placa ainda precisa de proteção elétrica independente e de medições de tempo.

Em **Rede / GPON**, consulte **Proteção do transceptor** e **Última falha monitorada**. No OpenWrt, a leitura equivalente é `uf-gpon guard`. O comando lê o estado do controlador em memória. Ele não solicita alimentação nem inicia a sessão.

| Estado | Significado |
| --- | --- |
| `idle` | Sem supervisão ativa. É o resultado esperado nesta placa sem o controlador físico. |
| `prepared` | Perfil preparado e aguardando partida, com bloqueio de TX exigido. |
| `running` | O controlador acompanha a sessão. O registro na OLT precisa de confirmação independente. |
| `blocked` | O desligamento ficou sem confirmação. A nova associação está bloqueada. Mantenha a fibra desconectada. |

O campo `last` guarda a primeira falha monitorada da tentativa mais recente que apresentou falha. A fase 0 indica uma ocorrência fora da sessão. O campo `trips` conta as tentativas com falha monitorada desde a criação do controlador. Uma retomada bem-sucedida preserva a leitura anterior. Por exemplo, `guard=running last=supply phase=5 trips=2` indica supervisão ativa após uma falha de confirmação da alimentação em O5. O histórico fica na RAM e não identifica o assinante.

### Ativação e interrupções GPON

Consulte **Ativação desde a inicialização** e **Eventos GPON** em **Rede / GPON**. No OpenWrt, `uf-gpon gtc` mostra os mesmos contadores em memória. A consulta não altera o controlador. O valor inicial de cada campo é zero.

| Campo | Como interpretar |
| --- | --- |
| `o5` | Entradas automáticas em O5 depois da confirmação do MAC e da via. |
| `to1` | Tentativas encerradas por vencimento do prazo de ativação. |
| `polled` | Eventos GPON tratados pelo monitor periódico antes da rotina de interrupção. |
| `irq_faults` | Falhas na verificação das máscaras, da rota ou da confirmação da interrupção. |

O prazo TO1 de dez segundos começa com a leitura da mensagem de preparação e continua durante O3 e O4. A transição para O5 só termina após a confirmação do MAC e da via. Em `uf-gpon guard`, `last=activation phase=5` pode indicar que o prazo venceu durante essa confirmação. Nesse caso, o contador `o5` não aumenta. A entrada em O5 no controlador local ainda precisa ser conferida na OLT.

O monitor trata somente eventos que o switch ainda indica como pendentes. Uma alta em `polled` também pode ocorrer se o monitor chegar antes da rotina de interrupção. Em caso de `last=irq`, registre a fase e os contadores antes de reiniciar. Os valores ficam na RAM e são zerados ao recriar o controlador.

### VLANs do switch

O controlador exige a filtragem global e de entrada da porta 5, PVID 0 nessa porta e preservação das etiquetas nas portas 5 e 9. Essas condições dependem do responsável pela configuração física do switch. A imagem não as força na partida. A associação das VLANs só ocorre com o serviço reservado e as filas de dados paradas.

No ensaio virtual, o driver procura a porta 5 nas 4.096 entradas antes de alimentar o transceptor e novamente após o reset da via. Na segunda leitura, o controlador reconfirma o bloqueio de TX, a alimentação e o prazo de partida entre grupos de 32 entradas. Uma falha encerra a partida sem corrigir a tabela. Durante o serviço, o monitor confere as VLANs autorizadas e mais 32 entradas por rodada. A varredura completa exige 128 rodadas bem-sucedidas. Não há garantia de detecção instantânea. Se a remoção não puder ser confirmada, uma nova associação permanece bloqueada. Em caso de `last=isolation`, preserve as leituras de proteção e interrompa o ensaio.

### Serviço e DMA

O teste de DMA confere o endereço, o número de descritores, o espaço por buffer e o deslocamento do quadro. O anel fica retido enquanto houver dúvida sobre a parada do DMA. O controlador verifica o isolamento entre a porta 5 e a CPU e encerra a sessão se o contador parar, retroceder ou houver alarme óptico.

Em **Rede / GPON**, confira **Gerenciamento GPON**, **Filas OMCI** e **Serviço de dados**. Nesta placa, o resultado previsto é **Sem controlador associado**. Uma leitura ausente ou incompatível com o estado do driver aparece como **Sem leitura**. As filas mostram quantos dos oito espaços estão ocupados em cada direção. O contador da MIB acompanha alterações de configuração. Com serviço ativo e leitura estável, a página também mostra os identificadores do serviço, T-CONT, Alloc-ID, filas, último formato OMCI, criptografia e VLANs autorizadas. Os contadores de tráfego recebido aparecem à parte.

O perfil do QEMU inclui uma ONU virtual, duas imagens de software fictícias e um serviço Ethernet. Ele permite testar os formatos básico e estendido do OMCI. A imagem da placa não anuncia o formato estendido sem confirmação do GMAC e do inventário. A consulta das versões de software não altera a flash.

Se a reserva do serviço estiver ocupada antes de qualquer alteração no hardware, o controlador tenta novamente após 50, 100 e 200 ms. Uma retirada do serviço invalida as tentativas. Se a reserva continuar ocupada, o controlador aguarda uma nova atribuição. Esse mecanismo não aciona o transceptor.

A entrada em O5 pode ocorrer antes de o canal OMCI ficar disponível. Ao receber uma nova atribuição de porta de gerenciamento, o controlador confere o caminho antes de enfileirar a confirmação e repete a conferência antes de abrir o canal. Se a segunda leitura falhar, a confirmação já enfileirada pode ter sido transmitida. O controlador interrompe a sessão sem repetir o envio.

Essas verificações abrangem a reserva de transmissão, a configuração do anel e cada descritor de recepção, a interrupção pendente, o mapeamento do GEM e o isolamento do switch. Um descritor já concluído com o canal fechado impede a abertura. Durante a operação, o monitor também verifica se a reserva de transmissão continua associada à sessão.

Esta versão inclui duas filas de oito quadros para o canal de gerenciamento OMCI. O controlador processa automaticamente os quadros recebidos. Quando a fila de transmissão enche, ele aguarda a conclusão de um envio antes de retomar o processamento. Uma falha de envio ou o vencimento do prazo de confirmação interrompe a sessão. Se um quadro chegar depois do vencimento, a fila rejeita o quadro e solicita o encerramento da sessão sem esperar a próxima verificação periódica. O componente que controla a fila define o prazo. O valor usado no teste virtual não foi validado na placa.

A análise dos kernels originais 4.0.4 e 4.11.1 confirmou o código de recepção 229 para o caminho RTL9607, o envio de 48 bytes e os bits de controle do fluxo OMCI. A máquina virtual usa esses valores. A fila 4 original usa o mesmo comando de envio da LAN do OpenWrt. O driver Ethernet agora limpa os campos de destino em cada envio para impedir que um descritor reutilizado mantenha uma rota anterior.

O driver Ethernet usa a mesma rotina de DMA testada no kernel virtual. Na recepção, ele confere o endereço do buffer, o tamanho e a conclusão do quadro antes de entregá-lo à rede. Na transmissão, guarda o endereço de cada buffer até o hardware devolver o descritor. A LAN continua usando etiquetas dentro dos quadros.

O controlador inclui um anel de recepção DMA exclusivo para OMCI. Na máquina virtual, oito descritores recebem os quadros. Se a fila de software encher, o controlador aguarda uma vaga e confere se a revisão do serviço ainda é a mesma. Quando muda a revisão, o controlador marca todos os descritores já concluídos que encontra no anel, inclusive depois de uma posição vazia. Ele apaga esses quadros antes de devolver os descritores ao DMA. O monitor periódico retoma a recepção se uma conclusão ficar sem interrupção. A espera por espaço e a entrada na fila preservam o prazo original. Se o prazo vencer, o controlador encerra a sessão. Se o endereço de um buffer ou a marca de fim do anel mudar, o controlador interrompe a sessão. A placa ainda precisa de um driver que reserve esse canal no hardware e confirme o formato recebido.

O controlador associa o NAPI de gerenciamento ao GMAC enquanto a fila OMCI está reservada. O tratamento da interrupção da LAN continua separado. Ao reativar as notificações, o controlador consulta de novo o estado da fila e o próximo descritor. Assim ele pode receber um quadro que chegou enquanto a interrupção estava bloqueada. Na placa faltam as operações de leitura, bloqueio e confirmação da fonte específica. Sem essas operações, a associação é recusada.

Ao perder o sinal, o controlador encerra o serviço de dados, interrompe a recepção e descarta o estado de ativação, as atribuições, a MIB e as respostas armazenadas. O LuCI informa falha na sessão. O driver preserva os contadores que distinguem pedidos e respostas antigos. A liberação de cada buffer continua dependendo da confirmação do DMA.

A reativação na máquina virtual exige uma nova preparação da via, incluindo o reset simulado da tabela de gerenciamento e da interrupção pendente. Esse comportamento ainda precisa ser verificado na placa. O ensaio usa a mesma VLAN 600 e repete as transações de provisionamento para conferir se o novo serviço foi realmente configurado.

O controlador passou a reservar espaço para oito respostas OMCI antes de confirmar a atribuição do canal de gerenciamento. Com o canal ativo, a LAN só pode usar a capacidade restante. Se o controlador encerrar a sessão com um envio pendente, o driver mantém o buffer até receber a confirmação de término. Uma nova sessão aguarda essa liberação. A LAN pode continuar usando os outros espaços.

O kernel MIPS liga a reserva, o envio e a liberação das respostas OMCI à fila de transmissão do GMAC. A LAN e o canal de gerenciamento compartilham o bloqueio da fila e o comando de envio. Se esse comando falhar depois da entrega do descritor ao DMA, o controlador encerra a sessão sem repetir o envio. A fila continua exclusiva da LAN nesta placa até a validação do formato e a integração do controle óptico.

No teste virtual, oito respostas OMCI e sete quadros de LAN ocupam os 15 espaços utilizáveis de uma fila com 16 descritores. A nona resposta aguarda a liberação do primeiro descritor OMCI. A simulação testa a devolução tardia desse descritor e a continuidade da LAN. O kernel virtual executa o mapeamento de memória. Na placa, o envio pela fila continua restrito à LAN. Faltam confirmar o formato recebido, o tratamento do CRC, o controle do transceptor e o registro em uma OLT de teste.

Antes de solicitar energia, o controlador verifica se o cliente pertence ao adaptador registrado e se o segmento está disponível. Na partida, cada grupo de quatro leituras de estado mantém o segmento reservado. O responsável pela placa deve impedir a remoção do dispositivo durante o uso e confirmar o bloqueio e a alimentação por uma via independente. O controlador libera as referências ao encerrar ou falhar.

O controlador confere o perfil do RTL8290 e os dois indicadores de partida novamente antes de iniciar a sessão. Essa etapa só faz leituras. O teste com um adaptador I²C virtual verificou falhas nas oito leituras de estado, alteração do perfil e perda do bloqueio de TX. Os testes também interromperam a ativação ao perder esse bloqueio durante a preparação da resposta de serial e a atualização do ONU-ID.

O controlador exige que o componente responsável pelo transceptor confirme os quatro blocos do perfil antes de aceitar a conexão da via óptica. O driver exige a confirmação de 256, 256, 125 e 3 bytes lógicos, respectivamente, para A0, A2, A4 e APC. Uma contagem diferente interrompe a aplicação antes da próxima etapa. O driver lê os quatro blocos em ordem direta e inversa. Na máquina virtual, uma alteração no primeiro bloco entre as leituras interrompe a tentativa e descarta os dados preparados. Uma nova tentativa com dados íntegros pode prosseguir. A imagem para a placa mantém os dois mestres I²C desativados. Ainda não há rotina de aplicação física para esta revisão. O teste de RX/TX local usa apenas software.

## Abrir o LuCI sem USB

A imagem instalada `9c457380` reúne o kernel, o OpenWrt e o LuCI em um único arquivo. A versão `21d1b9a1` é para testes em RAM. Ela verifica o caminho até o switch e impede que a retomada do serviço ative todas as VLANs. O retorno automático à imagem instalada após testar esta versão ainda exige comprovação. Use o utilitário da versão instalada para salvar o perfil, pois ele confere o conteúdo do banco antes de gravar.

O UF-WIFI oferece o painel e endereços DHCP para a bancada. Deixe a fibra desconectada e use uma conexão Ethernet direta. Não conecte essa LAN a outra rede com DHCP.

1. Ligue a unidade e conecte o cabo a uma porta LAN. O Wi-Fi inicia desligado.
2. Use IPv4 automático no dispositivo de acesso. Se necessário, configure temporariamente `192.168.58.2/24` sem gateway.
3. Abra [LuCI](https://192.168.58.1/) e entre com o usuário `admin`. A senha está no PC de compilação, em `uf-wifi-openwrt/private/UF-WIFI-LuCI.txt`. Guarde-a com segurança. O certificado local é autossinado e muda a cada partida. Confira a impressão digital SHA-256 do certificado com `sha256sum /tmp/uf-luci/cert` pela UART antes de inserir dados sensíveis.
4. Em **Rede / GPON**, confira a VLAN configurada, a detecção de quadros e o estado real da ONU. **Atualizar** refaz as leituras. Use **Sair** no fim.

A sessão do LuCI e as novas edições ficam na RAM. Ao ligar novamente, o equipamento recupera da flash os dados do perfil que já estava gravado. O painel não oferece gravação direta na flash. Para tornar uma alteração de serial, MAC ou modo permanente nesta unidade, use a UART conforme descrito abaixo. O SLID fica fora desse perfil.

## Utilitário de manutenção por USB

Use Linux com Python 3, `fuser` e `sb` do pacote lrzsz. Extraia todo o ZIP e abra um terminal na pasta que contém este guia. Confira o pacote antes de conectar o equipamento.

```sh
sha256sum -c SHA256SUMS
sh onu-id verify
```

Use a fonte original e a conexão UART já validada para esta placa. No comando abaixo, substitua `NOME_DO_ADAPTADOR` pelo nome exato do adaptador verificado. Não alimente a placa pelo adaptador USB.

```sh
export UF_SERIAL=/dev/serial/by-id/NOME_DO_ADAPTADOR
```

### Verificação da USB

Use `sh onu-id diagnostico` na pasta extraída ou `./onu-id diagnostico` na pasta principal deste PC. O comando confere a imagem, as ferramentas e o acesso ao adaptador selecionado. A porta permanece fechada. O código de saída 2 indica que ainda há pendências no PC. Uma verificação bem-sucedida não confirma a ligação dos cabos nem a resposta da placa.

Se aparecer **Sem permissão de leitura e escrita**, confirme que `UF_SERIAL` identifica o adaptador correto. Em um terminal local do Fedora, um administrador pode liberar o acesso para o usuário atual até desconectar o adaptador. Execute o utilitário da placa como usuário comum.

```sh
sudo setfacl -m "u:$(id -u):rw" "$UF_SERIAL"
sh onu-id diagnostico
```

Se aparecer **Porta ocupada**, feche o terminal serial antes de prosseguir. O diagnóstico não encerra processos. Se a consulta demorar mais de três segundos, emitir um aviso ou falhar, o uso da porta fica sem confirmação. O terminal e as ferramentas de bancada que consultam o `fuser` interrompem a operação nesse caso. O resultado vale para o instante da consulta. Outro programa ainda pode iniciar depois dela.

### Console com filtro de caracteres

Na pasta extraída do ZIP, use `python3 console.py` com Python 3, pySerial, `fuser` e apenas um CP2102 conectado ao PC. No repositório, use `python3 scripts/console.py`. O terminal abre a 115200, 8N1, sem controle de fluxo. Se `UF_SERIAL` estiver definido, ele deve apontar para o único CP2102 detectado. O terminal verifica permissão de leitura e escrita e confere novamente o destino do adaptador depois da consulta de ocupação. Confirme em qual placa o cabo está ligado antes de digitar qualquer comando.

O filtro remove sequências de cor como `␛[m` e marca falhas de decodificação com `[erro RX]`. Ele não recupera bytes corrompidos. Se o aviso persistir, anote se começa durante a partida ou só depois de entrar no Linux. Encerre com **Ctrl+]** antes de usar o utilitário de manutenção.

Registre as duas fases em separado. Deixe como **sem observação** a fase que não apareceu. Uma lacuna impede concluir que toda a partida foi legível. Omita números de série, endereços e credenciais.

| Fase | Referência para identificar a fase | Primeira falha de RX e tempo desde o início | Resultado |
| --- | --- | --- | --- |
| U-Boot | Banner do carregador ou prompt próprio | Sem observação | Sem observação |
| Linux | Mensagens do kernel ou prompt do sistema | Sem observação | Sem observação |

## Antes do teste óptico

O [Broadband Forum](https://www.broadband-forum.org/certifications/bbf-247-gpon-onu-certification) classifica o MitraStar GPT-2741GNAC como ONU. Ele pode servir de referência para o técnico. Para registrar o UF-WIFI, a outra ponta precisa de uma OLT GPON de teste identificada e autorizada.

Mantenha o UF-WIFI sem fibra nesta versão. A [Ubiquiti](https://dl.ui.com/qsg/UF-WIFI/UF-WIFI_EN.html) alerta contra a ligação direta aos módulos UF-GP-B+ e UF-GP-C+. Não olhe na extremidade da fibra ou do módulo.

Para a próxima etapa, registre o modelo da OLT, o modelo do medidor, a potência em dBm na saída atenuada da bancada e a capacidade de medir rajadas da ONU. São necessários também os dados elétricos de TXDIS e TXPWR, o indicador de sincronismo da via e o procedimento de calibração do transceptor instalado. A faixa de potência do produto não define os valores dos registradores internos. Não envie senhas ou identificadores de assinantes.

## Partida opcional em RAM para diagnóstico

**Só use esta etapa para testar a versão de RAM.** O ZIP não instala o firmware nem seleciona bancos. A gravação de perfis exige a instalação específica desta bancada.

Somente com a placa parada no prompt `9607C/9603C#` do U-Boot, feche o terminal serial e execute no computador o comando abaixo. Se a placa estiver no Linux, pule esta etapa apenas se a imagem deste pacote já estiver em execução.

```sh
sh onu-id boot-ram
```

O carregador verifica a versão do U-Boot, a memória e o arquivo transferido. Aguarde a conclusão. Mantenha o rádio desligado e o terminal serial fechado durante o uso do utilitário.

### Confirmar a versão em execução

Depois da partida do Linux desta imagem, use `sh onu-id conferir` na pasta do kit. O comando precisa de acesso à UART. Ele confere o identificador do kernel antes e depois de três leituras, compara a árvore de dispositivos e verifica o serviço GPON. A via precisa estar desligada. As duas cópias do perfil óptico precisam coincidir. A conferência não muda o perfil, as máscaras de interrupção ou as configurações da placa.

Compare os campos `clock_stop`, `override125` e `burst_override` com o painel do LuCI. Um valor 1 corresponde ao respectivo seletor ativo. O CRC32 impresso identifica o arquivo local. O utilitário compara o identificador do kernel em execução com o do arquivo, sem ler a flash. Uma leitura divergente interrompe a conferência.

## Conferir o perfil óptico de fábrica

Na versão de RAM `21d1b9a1`, abra **Rede / GPON** no LuCI e procure **Perfil óptico de fábrica**. A mesma leitura está disponível com `sh onu-id optics` no PC, depois de configurar a USB e fechar o terminal, ou `uf-gpon optics` no console do OpenWrt.

**Duas cópias conferidas em RAM** significa que os arquivos de fábrica da própria placa passaram pelas verificações de integridade e são idênticos. O driver compara cada bloco de 4 KiB entre as duas leituras da partição. Se algum bloco mudar, descarta o perfil. A cópia temporária de 240 KiB é apagada ao fim da verificação. O driver mantém os dados validados em memória privada. Esta consulta não grava a flash, não aplica a calibração e não ativa a transmissão óptica.

O painel **Estado da ONU** mostra a seleção da via, o reset do MAC e os controles de clock e rajada. Um *override* indica que o seletor de controle forçado está ativo. O valor do seletor não mede frequência nem emissão. Se os dados do driver divergirem durante a leitura, o painel informa **Sem leitura**. A indicação **TX pelo driver** é separada da potência óptica, que permanece sem medição.

### Verificação do barramento óptico

Na árvore de dispositivos desta imagem, os dois mestres I²C ficam desativados.
O código local do kernel em `drivers/pinctrl/realtek/pinctrl-rtl9607c.c`
associa I²C0 aos pinos 0 e 1 e I²C1 aos pinos 8 e 9. O pino 8 também aparece
como interrupção nos parâmetros ópticos originais. O segundo barramento
pode conflitar com essa interrupção. O controlador em
`drivers/i2c/busses/i2c-rtl9300.c` escreve na configuração ao inicializar.
Ativar o mestre já altera o estado do hardware, mesmo sem consultar o módulo.

A [especificação do UF-WIFI](https://techspecs.ui.com/uisp/fiber/ufiber-wifi) informa as faixas nominais de recepção (−28 a −8 dBm) e transmissão (+1,5 a +5 dBm). Esses valores descrevem o produto. Eles não definem os parâmetros elétricos de controle do laser.

Falta confirmar a revisão gravada no transceptor e a ligação da placa rev. A.
O nome do arquivo Europa indica a família do software. A leitura dos espelhos
DDMI depende de atualização pelo driver e não comprova potência óptica.
A validação física requer confirmação independente de TXDIS e TXPWR,
sincronismo na recepção e medição de rajadas em bancada isolada.

## Escolher o modo da OLT

Sem perfil salvo, a placa usa **Auto**, serial vazio e MAC aleatório. Com perfil salvo, ela recupera o modo e os dados atribuídos durante a partida. O restante do sistema de arquivos continua em RAM.

No LuCI, escolha **Automático** ou **Somente bancada** e clique em **Aplicar modo**. O primeiro aceita os parâmetros de uma sessão simulada. O segundo impede a entrada em sessão e mantém os testes locais. Confirme o resultado com **Atualizar**. O atalho `sh onu-id preparar` abre o mesmo LuCI no navegador.

O modo Auto implementa parte do protocolo OMCI básico, com um T-CONT e uma porta GEM de dados. Os testes usaram sequências simuladas. Nenhuma OLT física Huawei, ZTE ou FiberHome foi validada. O modo não detecta o fabricante, não busca dados de outro modem e não liga o laser.

## VLAN da WAN e registro óptico

A imagem configura a VLAN **600** em `pon0.600` a cada partida. A interface `gpon_wan` fica fora da rede local, sem IP e com início desativado até existir serviço GPON. Os quatro conectores Ethernet continuam na LAN.

No LuCI, em **Rede / GPON → VLANs da WAN**, informe até oito IDs adicionais separados por espaços ou vírgulas. **Aplicar VLANs** guarda a lista em RAM. Aguarde cinco segundos e clique em **Atualizar** para conferir as interfaces criadas. Deixe a lista vazia para remover as extras manuais. O LuCI aceita IDs de 1 a 4083. O switch reserva os IDs de 4084 a 4094 para uso interno.

Cada serviço admite até 17 VLANs distintas entre 1 e 4083. Criar a interface no LuCI não autoriza tráfego. O controlador precisa receber a lista da sessão e permissão específica para quadros sem VLAN ou só com prioridade. O driver descarta VLANs não autorizadas, etiquetas empilhadas e etiquetas 802.1ad em ambos os sentidos.

Quando o serviço termina, o driver desativa as interfaces VLAN que estavam em uso. As interfaces criadas pela imagem ficam desativadas mesmo que a sessão seguinte permita o mesmo ID. O endereço IP pode permanecer configurado e uma conexão TCP aberta ainda pode ocupar a porta local. Antes de reativar a interface, encerre as conexões do ensaio anterior, confirme a nova autorização e confira a configuração de rede. O driver também impede a ligação de `pon0` e de suas VLANs à bridge da LAN.

**Automática e manual** é a opção inicial. A cada cinco segundos, o serviço combina a lista com até oito VLANs vistas nos quadros de uma sessão GPON ativa. Ao encerrar a sessão, o serviço remove as interfaces inativas que criou somente por detecção. **Somente manual** conserva as extras da lista e a 600. O serviço não escolhe a VLAN de internet, não solicita IP e não une a WAN à LAN. As extras e a opção manual não fazem parte do perfil gravado por USB.

O gerenciador confere o índice da interface antes de removê-la. Se outra interface tiver sido criada com o mesmo nome e um novo índice, ele a preserva. Evite alterar manualmente as interfaces durante a atualização da lista.

Na simulação de falha, verifique os três momentos separadamente.

| Momento | Evidência a registrar |
| --- | --- |
| Antes da falha | Geração do serviço, VLAN em uso, rota até o par de teste e tráfego bidirecional. |
| Durante a falha | Interface desativada, ausência da rota e nenhuma entrega de novos datagramas ao par. |
| Após o novo provisionamento | Nova geração, VLAN ainda desativada e tráfego confirmado somente após reativação e abertura de uma nova conexão. |

Use `sh onu-id vlan` para consultar a detecção automática. O primeiro trecho mostra o que foi configurado. O restante só conta quadros da sessão de dados atual. O detector não envia sondas nem troca a VLAN. Uma lista com vários IDs não permite identificar sozinha qual deles transporta internet. Sem serviço, o resultado esperado é **aguardando serviço GPON**.

O aviso `registration=unsupported` indica que esta placa ainda não tem um canal físico de registro ativo. O pedido de autenticação por senha foi testado com um controlador virtual e dados fictícios. A [recomendação G.984.3, apêndice VI](https://www.itu.int/rec/T-REC-G.984.3-201401-I/en) descreve como o identificador de registro pode ser usado na autenticação GPON. A operadora precisa confirmar o método e o formato. Não coloque o SLID nos campos de serial ou MAC. No campo **SLID de bancada**, use somente dados fictícios para os testes locais. São aceitos dez caracteres ASCII visíveis sem espaços ou vinte dígitos hexadecimais. **Guardar em RAM** grava dez bytes em um arquivo temporário restrito. O LuCI não exibe o conteúdo salvo. **Apagar** ou reiniciar remove o valor. O driver físico ainda não usa esse arquivo para autenticação.

## Consultar e testar

Em **Identificação**, informe apenas os campos que deseja atualizar. O LuCI confirma a leitura no driver sem mostrar os valores. **Aplicar dados** altera a sessão atual. Para salvar o serial, o MAC e o modo ativos, use `sh onu-id salvar` pela USB. O utilitário confere os dados após o reinício. A LAN cai brevemente. Não desconecte a alimentação durante a gravação.

A placa conserva até duas versões do perfil em texto legível na flash. Mantenha o acesso físico restrito. Uma atualização do banco 1 pode apagar essas versões. Para removê-las, execute na ordem `sh onu-id restore`, `sh onu-id perfil auto` e `sh onu-id salvar`. Se a confirmação falhar, confira a alimentação, a UART e o estado da placa antes de repetir.

Com a fibra desligada e um cabo na LAN, use `sh onu-id bancada`. O teste usa um evento de link que o switch pode ter registrado anteriormente. Também verifica os quadros locais e, caso haja um serial configurado, simula o registro. Se a interrupção falhar, confira a conexão LAN e a versão carregada. Um resultado positivo não autoriza conectar a fibra.

Execute cada comando no computador. Use somente os identificadores atribuídos a esta ONU. O editor pede os valores em campos ocultos. O serial tem quatro caracteres de fabricante e oito dígitos hexadecimais. O MAC usa seis pares hexadecimais separados por dois-pontos.

| Comando | O que conferir |
| --- | --- |
| `sh onu-id offline` | Verifica a imagem local sem consultar a USB |
| `sh onu-id diagnostico` | Imagem local, ferramentas e acesso à USB, sem abrir a porta |
| `sh onu-id conferir` | Identificador do kernel, perfil óptico e estabilidade de três leituras da placa |
| `sh onu-id perfil` | Consulta o modo atual |
| `sh onu-id perfil auto` | Aceita os parâmetros da OLT quando o controlador estiver apto |
| `sh onu-id perfil bench` | Bloqueia novas sessões GPON e mantém os testes locais |
| `sh onu-id status` | Estado do driver sem exibir identificadores |
| `sh onu-id vlan` | VLAN local e observações passivas da sessão GPON |
| `sh onu-id irq-test` | Confirma a interrupção do switch pela LAN e a restauração da máscara |
| `sh onu-id channel` | Estado real do controlador. Com a via GPON desligada, espere `GTC unavailable` e código de saída 2. Se houver dados, o comando compara três leituras. |
| `sh onu-id set` | Grava o serial e o MAC em RAM. Use `set serial` ou `set mac` para alterar só um campo. |
| `sh onu-id test` | Simula a ativação GPON com o serial informado |
| `sh onu-id rx-tx` | Verifica três quadros Ethernet no driver, incluindo um com VLAN. O resultado esperado é 3.092 bytes em cada sentido. |
| `sh onu-id restore` | Limpa os identificadores na sessão atual e mantém o modo. |
| `sh onu-id salvar` | Grava os ajustes atuais, reinicia e confere os dados carregados. |

Se aparecer `lane 0x1f` e `rst_done=0`, a via GPON está desligada e o controlador não confirmou a conclusão do reset. Um teste local bem-sucedido pode coexistir com esse resultado. O indicador `tx_checks=1` descreve configurações digitais e não comprova transmissão.

O comando de gravação do perfil mantém o banco de inicialização. Não use o arquivo de teste com sysupgrade ou com o atualizador do fabricante. Os registros de partidas de diagnóstico ficam em `private/serial`. Mantenha esses arquivos privados.
