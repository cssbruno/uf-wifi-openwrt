# Inicialização do GPON no UF-WIFI rev. A

**O MAC ainda não foi inicializado pelo driver nativo.** O controlador respondeu ao monitor v2. A simulação de reset passou no Fedora e no processador MIPS da placa. A imagem v2 permaneceu na RAM durante a simulação. Para o teste posterior da v3, veja o [relatório](RESULTADO.md). O teste não acionou reset, GPIO, I²C ou transmissão óptica.

## Evidência do firmware original

O [verificador de inicialização](check_init.py) lê os arquivos no PC. Ele localiza os símbolos exportados, confere os descritores de registradores e compara pontos específicos das chamadas MIPS, incluindo os argumentos em instruções de atraso. Também confere os parâmetros do módulo óptico no sistema de arquivos. Ele não executa os binários da Ubiquiti.

A imagem pública 4.11.1 e as duas cópias da versão 4.0.4 no backup apresentaram os mesmos padrões. As duas partições de kernel do backup são idênticas entre si, assim como as duas partições SquashFS. São cópias da mesma versão, sem independência estatística.

| Evidência | Consequência para o driver |
| --- | --- |
| A chamada de seleção do modo PON precede a inicialização do MAC. O caminho de erro sai antes da chamada do MAC | Um reset isolado do MAC não reproduz o procedimento da fábrica |
| Dois caminhos de preparação do SerDes, bloco que converte entre sinais seriais e paralelos, referenciam campos de reset do SerDes e do switch. Há duas chamadas de espera de 10 ms e uma consulta com intervalo de 200 µs e limite de 1.000 tentativas | A preparação também pode afetar a rede local. O bit consultado é identificado como FEP_V2ANALOG. Sua função elétrica não foi confirmada |
| O código de seleção de modo tem chamadas de configuração do GPIO 4. O script de carga do módulo Europa informa 4 como TXPWR, 2 como TXDIS, 8 como interrupção e 0 como barramento I²C | Faltam a polaridade, o circuito entre o chip e o transmissor, o estado de partida e a comprovação de bloqueio físico |
| A rotina do MAC solicita e libera o reset e consulta a conclusão com limite de 65.535 verificações | O limite conta amostras. Ele não define uma duração segura de espera |
| O monitor nativo encontrou RST_DONE e SOFT_RST em zero | A solicitação de reset está inativa e o MAC não sinalizou conclusão. O resultado não identifica o estado do relógio, a causa do bloqueio ou a potência da fibra |

Os nomes dos campos seguem a [tabela de registradores da Realtek documentada pela comunidade](https://github.com/jameywine/realtek-registers/blob/main/regfieldlist-rtl9607c.csv#L347-L360) e a [descrição do campo consultado no SerDes](https://github.com/jameywine/realtek-registers/blob/main/regfieldlist-rtl9607c.csv#L2004-L2012). Uma [implementação de referência para o mesmo SoC](https://github.com/jf-xf/BPI-RT2/blob/main/rtk_openwrt/target/linux/realtek_bb/files-5.10/drivers/net/ethernet/realtek/rtl86900/sdk/src/dal/rtl9607c/dal_rtl9607c_gpon.c#L534-L571) também separa o pedido de reset e a consulta de conclusão. Essas referências não identificam a fiação desta placa.

O [verificador do módulo óptico](check_europa.py) confere as referências e as chamadas do código MIPS sem carregar o módulo. No módulo 4.0.4 e nos dois arquivos Europa da versão pública 4.11.1, o caminho RTL8290 passa TXDIS e TXPWR pela mesma função de GPIO com o mesmo valor lógico inicial. O código também configura o controlador por I²C. A coincidência do argumento não determina a polaridade do circuito nem mostra qual caminho estava ativo. Não houve tentativa de reproduzir o comando na placa.

A comparação é estática. Não há registro de qual ramo foi executado durante o boot original. O verificador recusou três cópias alteradas em memória no PC, com alterações individuais no identificador do campo de reset, na chamada de acesso ao campo e na chamada de seleção de modo.

## O que foi medido pela serial

O [teste de configuração](board_check.py) conferiu o SHA-256 do FDT recebido com o que o Linux calculou na placa. A árvore em execução tinha 9.429 bytes e a anexada à imagem, 9.361. Os 64 nós coincidiram. As únicas propriedades adicionais estavam em /chosen e indicavam início e fim do initrd. O teste permite apenas esse par de metadados adicionais. Um erro de transmissão, um dispositivo extra ou uma alteração nas propriedades da placa interrompe a verificação.

Os dois controladores I²C constavam como desativados. Não havia interface pon0. O gerenciador de pinos do Linux mostrou o GPIO 40 reservado, compatível com a configuração de reset do rádio. Os pinos 0, 1, 2, 3, 4, 8 e 9 apareceram sem reserva. Isso não informa o nível nos terminais ou o que o carregador de boot programou. Nenhum pino foi solicitado pelo teste.

## O que foi simulado na RAM

A [lógica em C](reset_flow.h) recebe eventos sintéticos. A cada etapa, confere modelo, versão, isolamento, inibição do transmissor e relógio. Verifica a ordem das confirmações, rejeita uma indicação de conclusão antiga e interrompe a sequência em caso de erro ou esgotamento do prazo. A confirmação de que o reset foi solicitado é uma exigência conservadora do modelo. Ainda não se sabe se o pulso é observável desta forma no hardware.

O [teste](test_reset.c) usa o mesmo decodificador de bits do driver. Os sinais de segurança são fictícios e existem apenas no teste. O executável não recebe parâmetros, não abre dispositivos e não contém uma rotina de escrita no hardware. O objeto MIPS compilado importou apenas memcpy e puts. O [programa de bancada](replay_reset.py) valida a imagem, confere a montagem tmpfs e o SHA-256 do teste antes de executá-lo.

| Verificação | Resultado |
| --- | --- |
| Perda de uma das cinco condições em sete etapas | 35 rejeições esperadas |
| Eventos fora de ordem | 35 rejeições esperadas |
| Erro de leitura, prazo vencido e perda de prontidão | Interrupção confirmada |
| Conclusão no último ciclo permitido e ausência de conclusão | Sucesso e esgotamento, respectivamente |
| Leituras reais antes e depois do teste MIPS | RST_DONE 0, SOFT_RST 0, máscara Ethernet 0x04 nas duas consultas |

## Repetição no PC

O [guia de compilação](../README.md) descreve como preparar a ferramenta MIPS. O teste de simulação também roda no PC com `bash scripts/test.sh`. A análise do sistema original depende de arquivos externos da mesma versão, ausentes deste repositório e desnecessários para compilar o monitor.

## O que ainda impede o teste físico

É preciso confirmar a polaridade e a alimentação do transmissor por documentação da revisão ou medição em bancada apropriada, comprovar a inibição independente do software, validar o relógio e separar a inicialização do SerDes do reset do switch. A consulta experimental que perdeu a serial continua fora do repositório. Para registro e tráfego é preciso implementar o controle da ONU, OMCI e GEM e testar em uma OLT isolada. A utilização posterior na linha depende de cadastro pela operadora. Mantenha a fibra da operadora no modem atual.
