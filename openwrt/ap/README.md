# UFiber-AP com OpenWrt em RAM

O UF-WIFI rev. 1.0 tem RTL9607C revisão A, 256 MiB de RAM, 32 MiB de flash NOR e um rádio MT7603 de 2,4 GHz. Esta adaptação usa Linux 6.18.68 com os patches Realtek do OpenWrt e programas do OpenWrt 25.12.6. O sistema de arquivos fica na RAM. A administração é pelo console serial, sem painel web ou acesso remoto.

**Para voltar ao sistema original**, reinicie o UF-WIFI sem interromper o U-Boot. A configuração feita na RAM se perde. Não use a imagem no atualizador web, em sysupgrade ou para gravar a flash.

## Resultado na placa

Em um [teste posterior com o monitor GPON v2](../gpon/RESULTADO.md), o PC e a interface lógica `lan3` negociaram 1 Gb/s e os seis pings locais tiveram resposta. Nesse ensaio o rádio ficou desligado. Falta testar um cliente Wi-Fi recebendo IP e navegando pelo cabo.

- O Linux iniciou pela serial, reconheceu os 256 MiB, o switch RTL9607C e os quatro PHYs internos. A bridge `br-lan` reúne as LANs e a interface Wi-Fi. O roteador principal fornece DHCP, DNS e acesso à internet.
- O reset do MT7603 usa o GPIO 40, ativo em nível baixo. O teste com a primeira versão completa confirmou o link PCIe a 2,5 GT/s após acionar esse pino. O driver carregou o firmware da MediaTek e leu a calibração da própria placa.
- Depois de carregar os esquemas de configuração do OpenWrt, o hostapd confirmou `ENABLED` em `phy0-ap0`. O Fedora detectou **UFiber-AP** no canal 1 com WPA2. O perfil usa 20 MHz, país BR e WPA2-PSK com CCMP.
- A imagem **compacta** passou pela verificação de CRC no U-Boot e iniciou na própria placa. O reset do rádio já ocorreu automaticamente. O programa `activate.py` ativou o AP. A busca do Fedora confirmou que o endereço do rádio correspondia ao SSID UFiber-AP com WPA2, canal 1 e sinal indicado de 100%. A versão completa final foi verificada localmente. O teste anterior na placa usou a versão completa com ajustes aplicados durante a sessão.
- Nos dois testes de AP, nenhum dos quatro PHYs indicou enlace. Apesar da luz relatada na LAN 2, os quatro registradores de estado retornaram `0x7989` com o bit de enlace em zero. Não houve confirmação de associação de cliente, DHCP ou internet pelo AP.
- O campo de endereço MAC da eFuse desta unidade tem o bit de grupo ligado. O mt76 escolhe um endereço local unicast a cada boot. A verificação exige que a EEPROM lida pelo driver corresponda à eFuse, além de conferir o identificador do chip e campos de potência, temperatura e cristal. Não há arquivo de calibração genérico.

| Imagem para RAM | Tamanho | CRC32 do arquivo |
| --- | ---: | --- |
| [Compacta](compact/SHA256SUMS) | 4.125.829 bytes | `a4fc1c2d` |
| [Completa](SHA256SUMS) | 4.289.349 bytes | `33027441` |

A compacta remove bibliotecas sem uso e mantém os drivers. Restam 68.475 bytes em relação ao limite de 4 MiB de cada partição de kernel original. A completa excede esse limite. As duas usam initramfs, sem MTD, GPON ou persistência. Uma instalação permanente ainda depende de acesso validado à NOR, recuperação testada e suporte a configurações e atualizações persistentes.

## Consulta local

Os [passos de compilação](../README.md) geram as duas variantes. O perfil de exemplo usa o domínio regulatório brasileiro, canal 1, HT20 e WPA2-CCMP. Mantenha o rádio desligado fora das condições locais permitidas. A imagem inicia sem chave. Para testar a variante AP em uma bancada isolada, o comando local `uf-ap on` solicita a chave sem eco. Não é necessário guardar uma senha no repositório. O carregador e o console requerem uma serial previamente validada.

| Comando | O que verificar |
| --- | --- |
| `uf-check` | Modelo, memória, interfaces e dados básicos de calibração |
| `phy-status` | Registradores de leitura dos quatro PHYs. O bit 2 do registrador 1 indica sinal |
| `cat /sys/class/net/lan*/carrier` | Quatro valores, em ordem lógica. O valor 1 indica enlace |
| `iw dev` | Modo AP, SSID, canal e largura |
| `ubus call hostapd.phy0-ap0 get_status` | Estado ENABLED |
| `uf-ap off` | Desliga o rádio e remove a chave do perfil na RAM |
| `uf-ap on` | Alternativa ao activate.py para digitar uma senha sem eco |

Conserve o par assinado `regulatory.db` e `regulatory.db.p7s` em `work/uf-wifi-build/radio/`. O script verifica os arquivos contra [radio.sha256](radio.sha256). O kernel verifica a assinatura da base regulatória. Os binários do MT7603 vêm do pacote mt76 do OpenWrt e seguem a [licença da MediaTek](LICENSE.mt7603). O aviso sobre o nome do nó /soc vem do arquivo rtl960x.dtsi do OpenWrt.
