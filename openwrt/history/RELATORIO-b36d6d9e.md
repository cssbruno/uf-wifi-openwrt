# UF-WIFI rev. A · Ensaio offline da WAN na imagem b36d6d9e

**22 de dezembro de 2026** · O cliente DHCP MIPS recebeu sete endereços distintos na VLAN 600 virtual. Em três falhas, o tráfego parou e as rotas para o par e para o DNS ficaram indisponíveis. O Linux ainda mantinha um IPv4 na interface desativada. O teste detectou esse endereço, retirou apenas o IPv4 concedido naquela rodada e confirmou a limpeza antes da próxima concessão.

A imagem de RAM mantém a WAN desativada na inicialização. O teste usou DHCP como hipótese de laboratório. A VLAN e o método de acesso da operadora ainda precisam ser confirmados.

## O que foi exercitado

O QEMU executou o código comum do driver em um kernel Linux x86-64, sem disco e sem placa de rede externa. O cliente `udhcpc` veio do BusyBox MIPS da imagem verificada. Um servidor de teste em outro espaço de rede da máquina virtual forneceu o endereço, a máscara, o gateway, o DNS e um prazo de 120 segundos. O servidor conferiu o identificador da transação, o MAC do cliente e a seleção do endereço e do servidor.

O [programa de teste](../gpon/vm/guest_dhcp.h) conferiu os parâmetros entregues ao script do cliente. O [teste IP](../gpon/vm/ip.c) aplicou o endereço e uma rota específica para o DNS, sem alterar a rota padrão. A consulta usou um socket sem vínculo com interface ou endereço de origem. O par conferiu a origem, o conteúdo da consulta e o isolamento da rede de administração.

| Rodada | Geração do serviço | Evento e resultado |
| ---: | ---: | --- |
| 1 | 9 | Primeira concessão e tráfego bidirecional |
| 2 | 10 | Nova concessão após reconfiguração OMCI |
| 3 | 11 | Perda de sinal com conexões abertas e rota para o DNS instalada |
| 4 | 12 | Novo O5 simulado e retomada com outro endereço |
| 5 | 24 | Perda da confirmação de alimentação do transceptor |
| 6 | 25 | Retomada e perda de isolamento no switch virtual |
| 7 | 26 | Novo serviço com a VLAN 600 e tráfego restabelecido |

Em cada falha, o controlador fechou a VLAN. Antes de remover o endereço, o teste abriu novos sockets e verificou que o gateway e o DNS ficaram inalcançáveis. As duas direções de UDP pararam. A limpeza do endereço foi feita pelo programa de teste da VM. O driver da imagem não remove endereços de terceiros. O ensaio usou novas concessões após a recuperação. Renovação por temporizador e expiração do contrato DHCP continuam sem validação.

## Como conferir uma captura

O comando `uf-gpon wan` informa o índice local, a geração da concessão, a autorização da VLAN, a abertura da interface, o enlace e a contagem de IPv4. Ele não mostra endereços nem identificadores de assinante. O LuCI indica **IPv4 mantido com a VLAN inativa** quando detecta o estado residual. A presença de um IPv4 sozinha não comprova acesso.

Para conferir o exemplo local, entre na pasta extraída do kit de RAM (`artifacts/UF-WIFI-RAM-b36d6d9e.zip`) e execute o comando abaixo.

```sh
sh onu-id offline --olt openwrt/gpon/exemplo-olt.json --onu openwrt/gpon/exemplo-onu.txt --wan openwrt/gpon/exemplo-wan.txt --json
```

O [guia de bancada](../gpon/BANCADA.md#wan-na-vlan-600) explica as leituras e os códigos de saída. O teste com a cópia extraída conferiu sete capturas do serviço e 14 leituras de WAN, incluindo os três endereços residuais. A troca de arquivos entre gerações gerou divergência. Campos extras e uma cópia corrompida da imagem foram rejeitados. As três sequências de recuperação mantiveram a criptografia sem confirmação. As comparações v1, v2 e v3 foram verificadas.

## Verificações

| Ensaio | Resultado |
| --- | --- |
| PC | 195 testes na suíte completa e 173 na rápida, com sobreposição |
| Código C | Testes do núcleo, ativação, canal e armazenamento com AddressSanitizer e UndefinedBehaviorSanitizer. O programa IP compilou com GCC e Clang com avisos tratados como erros |
| MIPS e LAN | 38 testes, incluindo o LuCI. Ensaio separado da bridge com DHCP, quatro enlaces virtuais, par do AP e isolamento da PON |
| Tráfego local | Dez rodadas entre `pon0`, `pon0.303` e `pon0.600`. MTU IPv4 de 1.500 bytes, DNS local e 320 respostas em 320 envios UDP de 1.024 bytes. TCP de 327.680 bytes em cada sentido |
| DMA de dados | 918 publicações, 910 conclusões válidas, oito descartes e nenhuma pendência ao final |
| Recepção | 894 quadros aceitos, 60 antigos, três sem serviço e 18 rejeitados |
| Ativação simulada | Cinco entradas automáticas em O5, nove prazos TO1 vencidos, três eventos tratados pelo monitor e cinco falhas de interrupção |

Na última execução, as medianas de ida e volta por rodada variaram de 0,047 a 0,060 ms, e o percentil 95 ficou entre 0,093 e 0,151 ms. A taxa de dados TCP ficou em 31,73 Mbit/s de saída e 169,50 Mbit/s de entrada. Essas medições refletem o ambiente virtual e a carga do PC.

## Arquivos locais

| Artefato | Bytes | SHA-256 |
| --- | ---: | --- |
| Imagem de RAM no kit da versão (`artifacts/UF-WIFI-RAM-b36d6d9e.zip`) | 4.130.263 | `c9a181009c1d207845bec621099d6105f342ef0e8474f16a24c98875773558eb` |
| `openwrt/UF-WIFI.dtb` no kit desta versão | 9.511 | `165a7f1f481afd0eafda51b4c2d3cef7c5157bd3b8fd56f674b59fbac6335b9c` |
| Kit (`artifacts/UF-WIFI-RAM-b36d6d9e.zip`) | 4.227.151 | `d531e118d2f31c5896ba33a92fb2bd007d7242202f9545f97890acb693a93387` |

Duas compilações produziram a mesma imagem, árvore de dispositivos e lista de hashes. O aviso existente sobre a ausência de endereço unitário no nó `/soc` permanece. Duas gerações do kit produziram o mesmo ZIP. O arquivo contém 49 entradas, incluindo o manifesto de integridade.

## Limites

A versão instalada conhecida continua sendo `9c457380`. Não houve acesso à placa, à serial física, à flash ou à OLT. As [29 verificações físicas](../../ROADMAP.md) permanecem abertas. As etapas 25 a 27 ganharam cobertura virtual. O controle e a calibração do transceptor, a integração do agendador e das filas DMA físicas, o registro e o serviço na OLT ainda dependem da bancada. Mantenha a fibra desconectada.
