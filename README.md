# OpenWrt em RAM no Ubiquiti UF-WIFI

Projeto experimental para o **UFiber WiFi rev. 1.0, Realtek RTL9607C rev. A**. O Linux 6.18.68 iniciou pela serial em um aparelho real com 256 MiB de RAM, 32 MiB de flash NOR e rádio MediaTek MT7603. O projeto reúne os fontes, as alterações no kernel, os testes e as medições da bancada.

> **Use somente em RAM, com a fibra desconectada do UF-WIFI.** O monitor GPON é de leitura. O registro em OLT e o tráfego óptico continuam pendentes. Não use os artefatos em sysupgrade, recuperação TFTP ou atualização web.

[Compilação](openwrt/README.md) · [Driver em C](openwrt/gpon/rtl9607c_gpon.c) · [Relatório de bancada](openwrt/gpon/RESULTADO.md) · [Inventário de recursos](openwrt/gpon/RECURSOS.md)

## O que funciona hoje

| Área | Resultado no aparelho | Falta testar ou implementar |
| --- | --- | --- |
| [Linux nativo v3](openwrt/gpon/v3/README.md) | Boot por YMODEM, console serial, quatro LANs na bridge e diagnóstico local por ubus | Persistência e recuperação de flash ficam fora do escopo das imagens |
| Ethernet | A interface lógica `lan3` negociou 1 Gb/s full duplex e respondeu a 3 de 3 pings IPv6 locais na v3 | Mapear cada conector físico, medir vazão e testar acesso à internet |
| [Wi-Fi de 2,4 GHz](openwrt/ap/README.md) | Na imagem AP compacta, o hostapd ativou a rede WPA2 e o computador detectou o SSID | Associação de cliente, DHCP e tráfego pela bridge |
| Repetidor | O rádio aceitou criar interfaces de cliente e AP no mesmo canal, ambas inativas | Teste de tráfego com o cliente associado. O suporte a quatro endereços do outro lado também precisa ser verificado |
| [Monitor GPON](openwrt/gpon/README.md) | Nove amostras da v3 confirmaram a versão `0x11110320`, com `RST_DONE=0` e `SOFT_RST=0` | Inicialização do MAC, SerDes, OMCI e transporte GEM |
| [Modo híbrido](openwrt/hybrid/README.md) | Programas do OpenWrt em RAM sobre o Linux 3.18.24 de fábrica. UCI e ubus responderam. A ONU ficou em O1 sem fibra | Não houve registro nem teste em rede de operadora |

## Testar sem equipamento

Em um PC Linux com Bash, Python 3.10+, GCC e `hexdump`, execute na raiz do projeto. Os testes usam dados sintéticos, arquivos temporários e pseudoterminais. Não precisam de internet, credenciais ou acesso ao UF-WIFI. O teste do receptor requer `/dev/shm` gravável.

```sh
bash scripts/test.sh
```

Para testar também as imagens de firmware, as árvores de dispositivos e o pacote híbrido, siga o [guia de compilação](openwrt/README.md). Os binários são gerados localmente. O repositório inclui os hashes das compilações de referência.

## Limites da bancada

- A v3 mantém o rádio desativado. O [teste de inicialização](openwrt/gpon/INICIALIZACAO.md) usa uma simulação isolada e não aciona o transmissor.
- A reserva de GPIOs no Linux não comprova o estado elétrico do circuito óptico. Mantenha a fibra em serviço no equipamento da operadora.
- A configuração da placa é específica da revisão testada. Não há suporte oficial da Ubiquiti ou do OpenWrt para este projeto.

## Contribuições

São úteis relatos com a revisão da placa, a variante da imagem, o resultado esperado e o resultado observado. Não publique logs brutos, MACs, números de série, senhas, arquivos de calibração, imagens de flash ou dados da operadora. As pastas `private/` e `work/` ficam fora do Git.

Os arquivos com identificadores SPDX mantêm as licenças indicadas neles. O monitor do kernel usa GPL-2.0-only. Consulte também os [avisos do firmware do rádio](openwrt/ap/LICENSE.mt7603).
