# UF-WIFI rev. A · Ensaio offline da imagem c79d0149

**Resultado em 22 de dezembro de 2026** — a imagem de RAM passou pelos ensaios no PC e no QEMU. A placa ficou fora do ensaio. Não houve acesso à serial física, à flash, à fibra ou à OLT. A última versão instalada conhecida é `9c457380`.

## Artefatos conferidos

| Artefato | Bytes | SHA-256 |
| --- | ---: | --- |
| Imagem de RAM no kit histórico (`artifacts/UF-WIFI-RAM-c79d0149.zip`) | 4.128.007 | `9777658348aa8e47e65c00be2e1920d755713e3cec5b7ad7caf38e4a58f308c5` |
| `openwrt/UF-WIFI.dtb` no kit desta versão | 9.511 | `165a7f1f481afd0eafda51b4c2d3cef7c5157bd3b8fd56f674b59fbac6335b9c` |
| Kit de RAM (`artifacts/UF-WIFI-RAM-c79d0149.zip`) | 4.220.229 | `2007816d4caebff514936e7205eb2e8317196af372116d62dc026ce7a0268a3c` |

A recompilação produziu a mesma imagem e a mesma árvore de dispositivos. O compilador da árvore manteve o aviso já existente de que o nó `/soc` tem propriedade `reg` ou `ranges` sem endereço no nome. Duas gerações do ZIP produziram arquivos idênticos. O manifesto da cópia extraída foi conferido. Uma cópia da imagem com um bit alterado foi rejeitada.

## Cobertura de software

| Ensaio | Evidência |
| --- | --- |
| PC | 187 testes na suíte completa. A suíte rápida passou em 165 testes que também cobrem parte dos mesmos casos. |
| MIPS e rede local | 38 testes MIPS. Em uma rede isolada, DHCP, queda e retorno de quatro enlaces virtuais, cliente do AP e separação da PON passaram. |
| Tabela de VLANs | 4.096 entradas examinadas. Cinco condições de porta e 20 falhas de acesso injetadas. Remoção das entradas próprias sem apagar a alteração de outro proprietário. |
| Ativação virtual | Cinco entradas automáticas em O5, nove expirações de TO1, três eventos tratados pelo monitor e cinco falhas de interrupção. |
| DMA de gerenciamento | 47 pedidos admitidos na fila e 35 respostas com conclusão confirmada. Dois descritores aguardaram vaga. Houve nove descartes por revisão antiga, duas recuperações sem interrupção e dois prazos vencidos. |
| Serviço | Sete capturas de serviço e onze leituras de proteção verificadas. Criptografia sem confirmação nas capturas de recuperação. |

## Recuperação com as conexões abertas

| Falha simulada em O5 | Durante a falha | Depois da nova ativação |
| --- | --- | --- |
| Perda de sinal com DMA pendente | VLAN 600 desativada, tráfego interrompido e rota retirada | Novo provisionamento OMCI e rejeição das conclusões antigas |
| Perda da confirmação de alimentação do transceptor | Serviço indisponível e proteção acionada sem alarme GPON | Nova geração, filas de gerenciamento em atividade e tráfego restabelecido |
| Porta 5 na VLAN reservada 4084 | Serviço retirado. O controlador preservou a entrada alheia e recusou a verificação inicial | O responsável virtual removeu a entrada. Uma nova concessão permitiu reabrir a VLAN 600 |

Em cada caso, as pilhas Linux bloquearam a entrega UDP nos dois sentidos e um novo socket ficou sem rota. A aplicação encerrou as conexões de teste e reutilizou as portas na nova sessão. A VLAN ficou desativada até a abertura explícita.

## Medições dentro do QEMU

As dez rodadas usaram duas pilhas Linux isoladas. Foram duas em `pon0`, uma em `pon0.303` e sete em `pon0.600`. Todas verificaram MTU, rota temporária, DNS local e separação da rede de administração.

| Medida | Resultado desta execução |
| --- | --- |
| UDP de 1.024 bytes | 320 respostas em 320 envios, com conferência do conteúdo |
| Tempo de ida e volta por rodada | Mediana de 0,035 a 0,043 ms. Percentil 95 de 0,085 a 0,198 ms |
| TCP | 327.680 bytes por sentido. Taxa útil agregada de 76,12 Mbit/s de saída e 224,59 Mbit/s de entrada |

Os tempos incluem o escalonamento da máquina virtual e a execução das duas pilhas. A amostra é curta e não permite estimar vazão ou latência da placa, da fibra ou do Wi-Fi.

## Como conferir o kit sem USB

Na pasta extraída, execute

```sh
sha256sum -c SHA256SUMS
sh onu-id offline --recuperacao openwrt/gpon/exemplo-recuperacao.json --json
```

O exemplo usa dados fictícios. O [guia](../gpon/BANCADA.md) explica o formato. As três comparações com as leituras do QEMU sinalizaram a criptografia sem confirmação em ambas as pontas do intervalo. Nenhuma delas comprova negociação com uma OLT.

## Limites e retorno

As [29 verificações de bancada](../../ROADMAP.md) continuam abertas. Faltam medições do transceptor e da via, o agendador de rajadas, a validação do GMAC e do switch, o inventário e o registro na OLT autorizada e o tráfego real. Mantenha a fibra desconectada.

Não há alteração na placa a desfazer neste ensaio. Após um futuro teste em RAM, confira no reinício a versão instalada, o perfil e a LAN. Esse retorno ainda não foi comprovado para esta imagem.
