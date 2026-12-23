# UF-WIFI rev. A · Troca de serviço e renovação DHCP

**Imagem de RAM 74855386 · 22 de dezembro de 2026**

O driver bloqueou duas tentativas de reabrir a VLAN 600 com IPv4 da sessão anterior. A proteção permaneceu ativa após a remoção de um dos dois endereços. O driver preservou os endereços e aceitou uma configuração estática nova após a limpeza completa.

O teste foi executado no PC em uma máquina virtual sem disco e sem interface externa. A versão instalada conhecida continua sendo `9c457380`. Não houve acesso à placa, à serial física, à flash ou à OLT.

## Troca da concessão GPON virtual

O ensaio manteve a mesma interface Linux e a mesma VLAN durante a troca de serviço OMCI. As duas gerações permitiam a VLAN 600. A coluna `stale` registra a proteção em `uf-gpon wan`.

| Momento | Geração | Interface | IPv4 na lista | `stale` | Resultado |
| --- | ---: | --- | ---: | ---: | --- |
| Antes da troca | 9 | Aberta | 2 | 0 | Dois endereços de teste configurados |
| Após a troca | 10 | Fechada | 2 | 1 | Reabertura recusada |
| Após a primeira remoção | 10 | Fechada | 1 | 1 | Reabertura recusada de novo |
| Após a última remoção | 10 | Fechada | 0 | 0 | Bloqueio retirado |
| Nova configuração estática | 10 | Aberta | 1 | 0 | Abertura e novo ciclo administrativo aceitos |
| Limpeza do ensaio | 10 | Fechada | 0 | 0 | Pronta para a rodada DHCP seguinte |

O [driver](../gpon/rtl9607c_onu.c) acompanha o dispositivo VLAN ligado a `pon0`. A remoção do último IPv4 ou o encerramento do registro desse dispositivo desfaz a marca. O driver não guarda nem remove os valores dos endereços. O bloqueio se restringe ao IPv4 da VLAN 600. Ele não verifica IPv6, outras VLANs, tabelas de rotas ou caches DNS.

O LuCI mostra **Reabertura bloqueada · IPv4 da sessão anterior**. O [guia do kit](../gpon/BANCADA.md#wan-na-vlan-600) explica o campo `stale` em `wan=v2`. O comparador do PC ainda aceita `wan=v1`, que não informa se a reabertura está bloqueada.

## DHCP com a sessão GPON mantida

O [ensaio do temporizador](../gpon/vm/guest_lease_timer.h) executou o `udhcpc` MIPS da imagem. A VLAN ficou aberta, com enlace e concessão GPON na geração 9 durante toda a sequência. O servidor de teste ofereceu 32 segundos por concessão. A renovação automática manteve o IPv4 e mudou o resolvedor. A rota para o DNS anterior foi removida antes da consulta ao substituto.

O cliente renovou após **16,134 s** contados do primeiro ACK. Após responder à renovação, o servidor suspendeu as respostas. Os tempos abaixo partem desse segundo ACK e vêm do relógio monotônico da máquina virtual.

| Tempo | Evento observado |
| ---: | --- |
| 16,026 s | Primeiro pedido unicast sem resposta |
| 18,041 s | Primeiro pedido em broadcast |
| 24,105 s | O cliente sinalizou a perda da concessão. O programa do ensaio retirou a rota de DNS e o IPv4 |
| 32,004 s | Verificação após o prazo anunciado. A interface continuava sem IPv4 e sem rota para o gateway ou o DNS |

Houve 1 pedido unicast e 3 pedidos em broadcast sem resposta. **A desconfiguração ocorreu antes dos 32 segundos anunciados.** O ensaio mede separadamente a notificação do cliente e o estado após o prazo. Não há confirmação de que o endereço permaneça utilizável pelo prazo integral.

O mesmo processo retomou a descoberta, recebeu um endereço diferente, consultou um terceiro resolvedor e enviou uma liberação explícita. O programa de teste confirmou a retirada do último endereço e das rotas. A configuração de rede foi aplicada pelo auxiliar da VM. A imagem permanece com `proto none` e `auto 0` na WAN.

## Validação e reprodução

- O PC passou em 197 testes da suíte completa e 175 da rápida, com casos em comum. Passaram os 38 testes MIPS, incluindo LuCI, e o ensaio separado da bridge com as quatro portas virtuais, DHCP e o par do AP.
- A VM confirmou sete rodadas de DHCP na VLAN 600, além do ensaio por temporizador. Também validou perda de sinal, da confirmação de alimentação e do isolamento. A criptografia continuou sem confirmação na recuperação.
- Dez rodadas de tráfego verificaram a MTU de 1.500 bytes, 320 respostas UDP em 320 envios e 327.680 bytes TCP por sentido. Os resultados refletem a máquina virtual.
- O GMAC virtual registrou 939 publicações, 931 confirmações, oito descartes e nenhuma transmissão pendente no fim. Na recepção, aceitou 924 quadros e descartou 60 antigos, três sem serviço e 18 por critérios de admissão.
- O kit extraído conferiu sete vínculos de serviço, 14 amostras da WAN, seis da troca OMCI e seis do temporizador. O comparador detectou os estados bloqueados, uma leitura de outra geração e uma imagem alterada. As verificações dos três formatos de recuperação também passaram.

Para repetir o ensaio na árvore de desenvolvimento, consulte os [pré-requisitos do QEMU](../README.md#optional-virtual-kernel-test) e execute na raiz do repositório.

```sh
UF_QEMU_MIPS="$(command -v qemu-mips-static)" python3 -B openwrt/gpon/test_vm.py
```

## Arquivos conferidos

| Artefato | Bytes | SHA-256 |
| --- | ---: | --- |
| Imagem de RAM no kit 74855386 (`artifacts/UF-WIFI-RAM-74855386.zip`) | 4.130.375 | `f555d737cae28a02da3fab5edbd984126d16e1ae57c9ed23da8155b58d986eaa` |
| `openwrt/UF-WIFI.dtb` no kit desta versão | 9.511 | `165a7f1f481afd0eafda51b4c2d3cef7c5157bd3b8fd56f674b59fbac6335b9c` |
| Kit (`artifacts/UF-WIFI-RAM-74855386.zip`) | 4.227.901 | `78fad832859d1787157ce8de48510d3fb8d4e3e975eeb5c671d117a4c58bdb0a` |

Duas compilações da imagem, da árvore de dispositivos e do manifesto coincidiram byte a byte. O aviso anterior sobre o endereço unitário do nó `/soc` permanece. Duas gerações do arquivo ZIP produziram o mesmo SHA-256. O ZIP tem 49 entradas, incluindo o manifesto.

As [29 verificações físicas](../../ROADMAP.md) continuam abertas. A VLAN e o acesso por DHCP são hipóteses do ensaio. O controle e a calibração do transceptor, as filas DMA e o agendador físicos, o registro na OLT e o tráfego real ainda dependem da bancada. Mantenha a fibra desconectada.
