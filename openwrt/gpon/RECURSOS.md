# Recursos do UF-WIFI rev. A verificados na v3

**A descoberta mais útil para o repetidor foi a combinação de cliente Wi-Fi e ponto de acesso no rádio MT7603.** A placa aceitou as duas interfaces ao mesmo tempo e o pedido de quatro endereços no lado cliente. As duas ficaram administrativamente inativas durante o teste e foram removidas ao final. Ainda falta associar ao roteador, receber IP pelo caminho escolhido e testar o tráfego de outro aparelho.

## Como aproveitar o rádio

- **Com cabo do roteador principal** a opção mais simples é o ponto de acesso na bridge das LANs. Em uma imagem anterior o SSID UFiber-AP foi detectado com WPA2. Na v3 a Ethernet foi testada separadamente e o rádio ficou desligado.
- **Sem cabo até o roteador** o rádio permite tentar cliente e AP simultâneos no mesmo canal de 2,4 GHz. O driver exige intervalos de beacon iguais. Para uma ponte transparente por WDS, o equipamento que recebe a conexão do UF-WIFI também precisa aceitar quatro endereços. O teste não confirmou suporte no roteador de origem. Consulte a [explicação técnica do OpenWrt](https://lists.openwrt.org/pipermail/openwrt-devel/2015-August/008893.html).
- **Se o roteador não aceitar WDS**, uma alternativa é rotear uma sub-rede própria. Esta imagem de diagnóstico não inclui a pilha necessária para NAT, firewall e servidor DHCP. Também não inclui relayd. O uso do rádio pelos dois lados compartilha o tempo de transmissão. A velocidade de um repetidor não foi medida.

O pacote original do OpenWrt contém um único programa wpad com dois nomes de execução. A seleção de arquivos para o AP compacto trouxe hostapd e deixou de fora o link wpa_supplicant. A verificação comparou o programa da RAM com o da imagem por SHA-256 e repôs o link na sessão de bancada. Nenhum serviço de cliente ou AP foi iniciado. A imagem de boot v3 permanece inalterada. A [receita do pacote OpenWrt](https://git.openwrt.org/openwrt/openwrt/tree/package/network/services/hostapd/Makefile) documenta essa organização e os recursos da versão básica.

## O que foi conferido no equipamento

| Recurso | Evidência | Limite |
| --- | --- | --- |
| Rádio MT7603 | O driver anuncia até quatro interfaces no total, um canal, HT20/HT40, MCS 0 a 15 e AP/VLAN. A checagem dos campos de calibração passou | Um único rádio de 2,4 GHz. Quatro interfaces não significam quatro rádios ou quatro SSIDs já testados |
| Funções do wpad | hostapd e wpa_supplicant v2.12-devel informaram SAE para WPA3-Personal, 802.11r, seleção automática de canal e OWE | São recursos compilados. A sessão não testou autenticação, roaming ou escolha de canal. WPS, EAP e mesh não foram anunciados |
| Processamento | Dois núcleos MIPS interAptiv com duas unidades lógicas por núcleo. Quatro CPUs lógicas online | Não mede capacidade de roteamento |
| Memória | 256 MiB instalados. O Linux relatou 251.880 KiB utilizáveis, com aproximadamente 188 a 195 MiB disponíveis durante as consultas | A memória disponível varia e o sistema de arquivos consome RAM |
| Temperatura do SoC | A zona cpu-thermal informou 55 a 57 °C nas amostras. O kernel usa um ponto crítico de 105 °C | Não é temperatura ambiente nem temperatura do laser. O ponto crítico não constitui recomendação de operação |
| Ethernet | Quatro LANs na br-lan. A interface lógica lan3 negociou 1 Gb/s full duplex. Três pings IPv6 locais respondidos na v3. Os contadores de erro RX e TX estavam zerados | As outras portas não tinham enlace. Não foram medidos throughput ou navegação |
| VLAN, multicast e STP | O kernel inclui 802.1Q, filtragem de VLAN e IGMP snooping. A bridge mostrou vlan_filtering, multicast_snooping e stp_state em zero | Não há segmentação ou prevenção de loops testadas. Mantenha um único caminho de subida |
| Rede adicional | IPv6, fila FQ-CoDel e cliente DHCP udhcpc presentes | Não há PPP, Netfilter, WireGuard, serviço dnsmasq, interface web, SSH ou persistência na v3 |
| Watchdog e LEDs | O kernel inclui o watchdog e existem /dev/watchdog e /dev/watchdog0. Somente mt76-phy0 apareceu na classe LED do kernel | Sem comprovação de watchdog armado. Não se abriu o dispositivo para testar. Os indicadores do painel e o botão Reset não foram mapeados na v3 |
| GPON | A versão do MAC foi lida. O driver da v3 e o serviço ubus concordaram. As nove amostras salvas mostraram RST_DONE e SOFT_RST em zero | Sem inicialização ou medição óptica pela v3. A máscara dos GPIOs não garante que o transmissor esteja fisicamente inibido |

## Outros recursos no firmware da Ubiquiti

No sistema 4.0.4 do backup, o módulo Europa contém funções para monitorar potência óptica recebida e transmitida, temperatura do controlador, tensão de alimentação, corrente de polarização e alarmes. O sistema de arquivos traz ferramentas OMCI, PPP, DHCP, IGMP proxy, LLDP e administração web. Também há componentes EPON. A presença dos arquivos não demonstra suporte de hardware a EPON ou ativação de cada recurso. Os módulos antigos não foram carregados no Linux 6.18.

O [guia oficial da Ubiquiti](https://dl.ui.com/qsg/UF-WIFI/UF-WIFI_EN.html) identifica a LAN 1 física como entrada alternativa de alimentação PoE passiva de 24 V. Não é uma saída para alimentar outro equipamento. A bancada manteve a fonte original. Não altere a alimentação nem os cabos da placa exposta.

## Repetir a consulta no Fedora

Após a [compilação](../README.md), com a placa já na v3, UF_SERIAL definida e a serial livre, a opção `--live` acrescenta as informações da placa às da imagem. Sem essa opção o comando verifica somente arquivos no PC.

```sh
python3 -B openwrt/gpon/features.py --live
```

Para repor o link do cliente em uma sessão nova da v3, use o comando abaixo. Ele exige a raiz em tmpfs e o rádio desativado, não substitui arquivo existente e não inicia a conexão.

```sh
python3 -B openwrt/gpon/features.py --live --prepare-client
```

O campo `programs` descreve a imagem guardada no PC. O campo `live.client_link` descreve a sessão atual. É esperado que um mostre o link ausente e o outro o mostre presente após a correção.

O [ensaio opcional de interfaces](pair_check.py) requer a v3 isolada, sem interface Wi-Fi em uso. Cria e remove duas interfaces de teste na RAM e verifica a ausência da flag IFF_UP. Não chama scan, não solicita credenciais nem cria um perfil. A [análise do GPON](INICIALIZACAO.md) explica os limites do teste óptico. A fibra continua no equipamento da operadora.
