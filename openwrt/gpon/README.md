# Monitor GPON do RTL9607C

A [v3](v3/README.md) é a versão atual de bancada. Ela reutiliza o leitor da v2. O monitor consulta o MAC sob demanda e permanece sem inicialização óptica. A simulação em C é executada separadamente. Veja os [resultados](RESULTADO.md), o [inventário](RECURSOS.md) e a [análise da inicialização](INICIALIZACAO.md).

## O que foi implementado

- [rtl9607c_gpon.c](rtl9607c_gpon.c) registra duas consultas em debugfs após o registro do switch. O acesso usa regmap_read com os mesmos endereçamento e ordenação de bytes do switch. Não há sondagem periódica ou leitura óptica automática no boot.
- [rtl9607c_gpon.h](rtl9607c_gpon.h) contém os endereços fixos, as máscaras e as verificações de estabilidade. O driver descarta a leitura se o estado, os campos LOS ou a condição de reset mudarem durante a coleta. O código não publica o identificador da ONU.
- [dsa.patch](dsa.patch) integra o monitor ao Kconfig e ao driver do switch. [A árvore da placa](uf-wifi-gpon.dts) habilita o recurso só nesta variante. O código verifica a identidade da placa, o modelo 0x96071800 e a versão de hardware 0x11110320. Em outra versão do bloco GPON, a leitura encerra com valid=0.
- [uf-gpon](uf-gpon) consulta o driver localmente. [ufiber.uc](ufiber.uc) é um complemento opcional para publicar o diagnóstico pelo ubus local. Ele fica em tmpfs quando carregado pela serial. Não há serviço de administração pela rede.

## Como interpretar

No console da imagem de monitoramento já em RAM, cada comando faz uma leitura.

```sh
uf-gpon ports
uf-gpon status
```

| Saída | Significado |
| --- | --- |
| active, link, forced | Máscaras das portas lógicas 0 a 3 e 5. O bit 5 vale 0x20. O switch pode forçar o estado da porta. Não dá para deduzir sincronismo óptico a partir desse bit |
| version, ready | Revisão do bloco GPON e estado dos bits de reset. A revisão é independente da versão do software |
| rst_done, soft_rst | Bits 8 e 0 do registrador GPON_RESET. O firmware de fábrica indicou 1 e 0. Valores diferentes mostram qual parte do teste falhou. A causa ainda depende das condições de relógio e da inicialização do chip |
| valid | 1 significa que a amostra passou pelas verificações locais. Não atesta configuração nem conectividade |
| state_code | Quatro bits do registrador de estado. Na referência da fábrica, 1 coincidiu com O1. Um campo sem inicialização pode ser 0. Até um valor 5 precisa de confirmação pelo protocolo |
| opt_raw, cdr_raw | Entradas brutas de perda de sinal óptico e de recuperação de relógio. Confira também habilitação e polaridade. Nenhum desses valores representa potência |
| opt_en, cdr_en, opt_pol, cdr_pol, filter | Configuração de habilitação, polaridade e filtro encontrada no hardware. Não é alterada |
| superframe | Contador de 30 bits. Uma leitura sozinha não confirma tráfego |

O arquivo [RESULTADO.md](RESULTADO.md) separa a referência de fábrica, o ensaio do Linux 6.18 e o que ainda falta.

## Referências do mapa

Na [referência de inicialização do RTL9607C](https://github.com/BPI-SINOVOIP/BPI-RT2/blob/main/rtk_openwrt/target/linux/realtek_bb/files-5.10/drivers/net/ethernet/realtek/rtl86900/sdk/src/dal/rtl9607c/dal_rtl9607c_gpon.c#L534-L571), o software solicita e libera o reset do MAC antes de consultar a confirmação. O monitor da bancada lê os bits e preserva o estado encontrado. A referência trata de outra placa e não comprova que a parte óptica esteja pronta no UF-WIFI.

Os endereços relativos ao switch e os campos foram conferidos com as [tabelas de registradores do RTL9607C](https://github.com/jameywine/realtek-registers/blob/main/reglist-rtl9607c.csv), a [tabela de campos](https://github.com/jameywine/realtek-registers/blob/main/regfieldlist-rtl9607c.csv) e os descritores presentes nos kernels da unidade. A documentação do [controlador GPON](https://jameywine.github.io/realtek-registers/RTL9607C/register/GPON_VERSION/), das [entradas LOS](https://jameywine.github.io/realtek-registers/RTL9607C/register/GPON_GTC_DS_LOS_CFG_STS/) e do [contador](https://jameywine.github.io/realtek-registers/RTL9607C/register/GPON_GTC_DS_SUPERFRAME_CNT/) descreve os campos de leitura. Os endereços são específicos deste chip. O [guia da Ubiquiti](https://dl.ui.com/qsg/UF-WIFI/UF-WIFI_EN.html) trata da alimentação e dos limites da interface óptica.
