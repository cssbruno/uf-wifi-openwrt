# UF-WIFI rev. A · Monitor de GPON em RAM

A fibra permaneceu no modem da operadora. O cabo USB serial transportou a imagem e os comandos. Na versão 2 o switch também identificou uma ligação Ethernet com o PC. O monitor não registra a ONU e não ativa a transmissão óptica.

## Referência do sistema original

Antes de reiniciar a unidade, as consultas locais no Linux 3.18.24 confirmaram a versão v4.0.4.1137, a ONU em O1, RX sem valor mensurável e as quatro portas Ethernet sem sinal. O modelo retornou 0x96071800 e a versão do controlador GPON, 0x11110320.

## Verificação da versão 1 fora da placa

- Os nove grupos de registradores do monitor têm os mesmos endereços e campos no kernel público e nas duas partições de kernel do backup. Nenhum dado de cadastro foi incluído.
- O objeto do driver foi compilado em C para MIPS32r2 big-endian e integrado ao Linux 6.18.68. A única função que ele importa para acessar registradores é regmap_read. O driver não exporta um método de escrita nem permite fornecer endereços.
- A imagem para RAM tem 4.126.989 bytes e CRC32 b7ab9d6d. Uma segunda compilação produziu a mesma imagem, o mesmo DTB e o mesmo arquivo SHA-256 da versão 1.
- Passaram 14 testes do monitor, 10 do AP, 5 da imagem de diagnóstico, 14 do diagnóstico óptico offline e 3 do híbrido. O teste em C cobre todas as combinações dos 11 bits inferiores do registro LOS e falhas em cada etapa da consulta. A única advertência observada do compilador de árvore de dispositivos é a já existente sobre a unidade do nó /soc na base do OpenWrt.

## Ensaio físico da versão 1 no Linux 6.18.68

A transferência YMODEM foi concluída pela serial. O U-Boot verificou o cabeçalho e o CRC na RAM antes do boot. O Linux reconheceu o RTL9607C, iniciou a árvore DSA e registrou o monitor. A versão do kernel, a identidade da imagem e a ausência de /proc/mtd foram conferidas de novo pelo console. A camada híbrida do sistema anterior se perdeu no reinício. O rádio permaneceu desativado na nova imagem.

| Campo | Firmware da Ubiquiti | Monitor nativo no Linux 6.18 |
| --- | --- | --- |
| Identificação do chip | 0x96071800 | Compatível com o mesmo valor |
| Versão do MAC GPON | 0x11110320 | 0x11110320 |
| Condição de reset | Os bits 8 e 0 sob a máscara 0x101 retornaram 0x100 | A condição não foi satisfeita. O monitor não distingue qual dos dois bits diferiu |
| Estado da ONU | Código 1, confirmado como O1 pelo diagnóstico da fábrica | Indisponível. O leitor interrompeu antes de acessar os registradores posteriores ao reset |
| LOS e contador | Óptico bruto 1, habilitação 1, polaridade 1. Contador 0 nas duas leituras | Indisponíveis |
| Portas 0 a 3 | Sem enlace | Sem enlace |
| Porta 5 | Sem enlace, bit de controle forçado ativo | Sem enlace e sem controle forçado |

Em nove amostras locais, as máscaras de atividade, enlace e controle forçado foram respectivamente 0x2f, 0x00 e 0x00. O driver informou ready=false e valid=false em todas elas. O programa ucode foi transferido para /tmp, validado pelo SHA-256 e iniciado em RAM. Duas consultas independentes a ufiber.status via ubus reproduziram os campos do driver. O resultado é consistente com a falta de inicialização no port nativo. Não permite atribuir a causa a um componente específico, à potência ou ao cadastro da operadora.

## Retomada e diagnóstico de reset

A v1 ainda estava executando no dia seguinte. O teste pelo PC inicialmente falhou antes de abrir a porta por uma importação ausente de sys. A correção foi conferida na placa e passou a ser coberta por um teste do ponto de entrada. Duas consultas pela serial e a leitura por ubus repetiram ready=false e valid=false.

Um leitor experimental separado foi copiado para tmpfs e teve seu SHA-256 conferido. Esse programa pretendia ler campos de reset, modo das pistas SerDes e relógios por meio de leituras pontuais do regmap. Durante a primeira execução, o console deixou de responder. Não chegou uma amostra. Como não há indicação do último endereço alcançado, não é possível identificar o que causou a perda da serial. O Fedora continuou a reconhecer o CP2102. O leitor foi retirado e ficou fora do projeto público.

## Versão 2

O driver separa RST_DONE e SOFT_RST no mesmo valor de GPON_RESET que já era consultado. A versão 2 não acessa registradores novos e mantém a validação antes de ler o estado óptico. Em caso de palavra com todos os bits em 1, a leitura falha. As duas compilações produziram a mesma imagem de 4.126.433 bytes, CRC32 5177a60e. Veja [SHA256SUMS](SHA256SUMS). A consulta em C foi testada com as 65.536 combinações dos 16 bits inferiores.

O mapa de 17 descritores foi validado somente nos arquivos do PC. Os testes de captura reconheceram duas contagens de inicialização anteriores, rejeitaram uma captura corrompida na identificação da flash e não aceitaram uma contagem vencida.

## Retomada da serial e teste físico da v2

Após religar o UF-WIFI, a serial voltou a mostrar o U-Boot. A transferência da v2 por YMODEM e a verificação do CRC terminaram com sucesso. O Linux 6.18.68 iniciou na RAM com o switch e o monitor nativo. O rádio ficou desativado e o sistema não expôs `/proc/mtd`. O teste não gravou a flash. O backup privado da NOR passou na verificação SHA-256.

As três coletas pela serial tiveram 3, 5 e 3 amostras. Os valores abaixo se repetiram nas 11 leituras. O serviço local `ufiber` em RAM respondeu pelo ubus nas duas últimas coletas. As duas respostas coincidiram com a última amostra de cada coleta.

| Campo | Sistema original | Monitor v2 |
| --- | --- | --- |
| Versão do MAC GPON | `0x11110320` | `0x11110320` |
| RST_DONE | 1 | 0 |
| SOFT_RST | 0 | 0 |
| Estado da ONU | O1 | Indisponível |

O bit de pedido de reset estava inativo. Faltou a indicação de conclusão do reset. Por isso o driver retornou `ready=false` e `valid=false` e interrompeu a consulta antes de ler o estado óptico. O código de saída 2 do teste registra essa condição. Esses valores não identificam a causa. Os arquivos gerados com `--save` ficaram no PC, fora do repositório.

### Ethernet local

A máscara de enlace foi `0x04`. O switch aprendeu o endereço do PC na interface lógica `lan3`. A correspondência com a numeração impressa na caixa ainda não foi conferida. Os dois lados negociaram 1 Gb/s em full duplex. A bridge do UF-WIFI respondeu aos seis pings IPv6 locais em duas séries de três. O PC confirmou o endereço físico da bridge. Não houve alteração de endereços ou rotas. O ensaio não mediu vazão nem testou DHCP, clientes Wi-Fi ou internet.

No PC passaram 55 testes, incluindo 23 do monitor. Os testes da Ethernet cobrem a seleção do endereço local e a identificação do PC na porta correta.

## Comparação da inicialização e simulação no processador

A [análise da inicialização](INICIALIZACAO.md) confirmou que o caminho de seleção de modo da fábrica inclui o GPIO associado à alimentação do transmissor e campos de reset do switch. A consulta pela serial conferiu os 64 nós da árvore do dispositivo. O teste em C passou no PC e no MIPS, com dados simulados e sem alterar o estado de reset observado nas duas leituras reais adicionais. A suíte local passou a ter 64 testes, com os nove novos testes de inicialização.

## Versão 3 em RAM

A v3 tem 4.117.147 bytes e CRC32 6d5654a6. As recompilações coincidiram com a imagem inicial. O objeto compilado do monitor GPON permaneceu idêntico ao da v2. A transferência YMODEM terminou e o U-Boot validou o cabeçalho e o CRC na RAM antes do boot. A mudança de versão não gravou a NOR.

A verificação pela serial identificou o Linux 6.18.68 e a máscara efetiva 0x0000031f no primeiro banco GPIO. Os 64 nós da árvore de hardware coincidiram, com os dois campos de initrd adicionais em /chosen. Não foram encontrados os arquivos genéricos de registradores do regmap, pinmux-select, dispositivos de GPIO ou de I²C, exportação de GPIO por sysfs, /dev/mem ou /proc/mtd. O rádio permaneceu desativado. A [descrição da v3](v3/README.md) registra os limites das proteções.

As nove amostras das três coletas confirmaram MAC 0x11110320, RST_DONE=0, SOFT_RST=0 e máscara de enlace 0x04. A consulta pelo serviço ubus temporário confirmou os valores do driver nas duas últimas coletas. A LAN lógica lan3 negociou 1 Gb/s em full duplex e o UF-WIFI respondeu a três pings locais pela Ethernet. Na última coleta o enlace permaneceu ativo, mas o PC já estava sem endereço IPv6 local nessa interface. O programa não repetiu os pings. A rota de internet do Fedora permaneceu fora do enlace em teste.

O [inventário de recursos](RECURSOS.md) também descreve a correção do link wpa_supplicant em RAM e o teste simultâneo de duas interfaces Wi-Fi sem transmissão. A v3 não foi testada como repetidor com tráfego real.

## Limite do teste

A versão do controlador comprova que o novo kernel acessa o bloco de registradores. A próxima etapa de engenharia é confirmar a sequência de relógios, reset e SerDes específica da placa e verificar como manter o transmissor fisicamente inibido na bancada durante esse trabalho. Ainda faltam a ativação GPON, o processamento das mensagens de controle, o provisionamento OMCI e o encaminhamento de dados. A validação ativa depende de uma OLT de teste isolada, com medição e atenuação apropriadas. A fibra em serviço da operadora permanece no modem atual.
