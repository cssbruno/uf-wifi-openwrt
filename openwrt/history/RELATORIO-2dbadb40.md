# UF-WIFI rev. A · Ensaio offline da imagem 2dbadb40

**Resultado de 22 de dezembro de 2026** — o GMAC virtual impediu que uma nova sessão reutilizasse o mesmo fluxo e a mesma VLAN com um envio antigo pendente. A imagem foi compilada para MIPS. O teste de DMA rodou em um kernel Linux x86-64 no QEMU com o código comum do driver e um dispositivo simulado. A placa, a serial física, a flash, a fibra e a OLT ficaram fora do ensaio.

## O que mudou nas etapas 16 a 18, 24 e 27

O driver de `pon0` entrega os quadros da PON diretamente ao produtor de DMA do GMAC após validar a sessão e preparar o quadro. A fila inferior da LAN não retém esses pacotes. A geração fica na memória da CPU, fora do quadro enviado. A fila de cobre continua separada e o GMAC preserva espaço para oito respostas OMCI.

A cada troca de serviço, o driver revoga a geração antiga. Se o DMA ainda detiver um buffer, a nova reserva aguarda antes de alterar as tabelas de fluxo e VLAN. O esgotamento das tentativas invalida a oferta. O prazo fornecido pelo agendador limita a espera por uma conclusão válida. Mesmo após esse prazo, o driver só libera o buffer com a devolução do descritor ou após a parada confirmada do motor.

## Artefatos

| Arquivo | Bytes | SHA-256 |
| --- | ---: | --- |
| Imagem de RAM no kit histórico (`artifacts/UF-WIFI-RAM-2dbadb40.zip`) | 4.128.695 | `1afe8e1e443e47a4704cb8d5522dd7005fb243a185558f986fc34c164ab0973a` |
| `openwrt/UF-WIFI.dtb` no kit desta versão | 9.511 | `165a7f1f481afd0eafda51b4c2d3cef7c5157bd3b8fd56f674b59fbac6335b9c` |
| Kit de RAM (`artifacts/UF-WIFI-RAM-2dbadb40.zip`) | 4.222.636 | `6d42150d4b6db28a4c5435d075cd2d11eec79ccb45f4311b2784753fb15347b2` |

A recompilação produziu a mesma imagem, a mesma árvore de dispositivos e o mesmo manifesto. Permanece o aviso do compilador sobre o nó `/soc`, que tem a propriedade `reg` ou `ranges` sem endereço no nome. Duas gerações do kit produziram ZIPs idênticos. A conferência dos 48 arquivos extraídos passou. O verificador recusou uma cópia da imagem com um bit alterado.

## Cobertura

| Ensaio | Resultado |
| --- | --- |
| PC | 190 testes completos e 168 na suíte rápida, com sobreposição. Os testes C de núcleo, ativação, canal e armazenamento também passaram com verificações de memória e comportamento indefinido. |
| MIPS e bridge | 38 testes MIPS, inclusive o LuCI. O ensaio separado de DHCP, queda e retorno de quatro enlaces virtuais, par do AP e isolamento da PON passou. |
| Admissão de dados | 128 SIDs, 256 máscaras de destino, 64 alterações de um bit na etiqueta, 4.096 IDs de VLAN e limites de tamanho. |
| Ativação virtual | Cinco entradas automáticas em O5, nove expirações de TO1, 3 eventos tratados pelo monitor e cinco falhas de interrupção. |
| DMA de gerenciamento | 49 pedidos admitidos e 37 conclusões confirmadas. Duas esperas por espaço, nove descartes por revisão, duas recuperações sem IRQ e dois prazos vencidos. |
| DMA de dados | 894 publicações, 886 conclusões válidas, oito descartes, nenhuma pendência antes da retirada final. Uma tentativa com fila cheia e quatro falhas injetadas. |
| Serviço | Sete leituras do vínculo e onze da proteção. As três sequências de recuperação indicaram criptografia sem confirmação antes e depois da falha. |

### Por que houve oito descartes

No teste com SID 87 e VLAN 600, sete quadros ocuparam todas as vagas de Ethernet do anel de 16 posições. A resposta OMCI ainda entrou na fila. O teste provocou cinco descartes de dados, um por troca de geração, um por falha do comando de envio, um por mudança de endereço e dois por prazo vencido. O monitor detectou um dos prazos atrás de um quadro da LAN. O driver detectou o outro ao recuperar o descritor.

As outras três ocorrências vieram das falhas abaixo. Cada amostra durante a interrupção tinha exatamente um descritor de dados pendente. Na reativação, o contador de descarte aumentou em um, sem avanço de publicações ou conclusões durante a pausa.

| Falha em O5 | Durante a interrupção | Antes de retomar o tráfego |
| --- | --- | --- |
| Perda de sinal | Serviço retirado com dados e OMCI pendentes | Devolução tardia rejeitada e novo provisionamento |
| Perda da confirmação da alimentação | Proteção acionada sem alarme GPON | Cancelamento após parada confirmada do motor virtual |
| Porta 5 na VLAN reservada 4084 | Auditoria retirou o serviço e preservou a entrada de outro proprietário | Proprietário virtual corrigiu a tabela e o controlador descartou o envio antigo |

Em cada falha, a VLAN 600 foi desativada, a rota saiu da tabela e a entrega UDP parou nos dois sentidos. As pilhas virtuais reutilizaram as portas de teste após o novo registro e a reabertura da VLAN.

## Medições no QEMU

As dez rodadas usaram duas pilhas Linux isoladas, duas vezes em `pon0`, uma em `pon0.303` e sete em `pon0.600`. Cada rodada conferiu MTU, rota temporária, DNS local e isolamento da administração.

| Medida | Resultado desta execução |
| --- | --- |
| UDP de 1.024 bytes | 320 respostas em 320 envios, com conferência do conteúdo |
| Tempo de ida e volta por rodada | Mediana de 0,040 a 0,054 ms. Percentil 95 de 0,094 a 0,164 ms |
| TCP | 327.680 bytes por sentido. Taxa útil agregada de 44,07 Mbit/s de saída e 181,17 Mbit/s de entrada |

As medições incluem o escalonamento da máquina virtual. A amostra não permite estimar o desempenho da placa, da fibra ou do rádio.

## Conferência sem USB

Execute os comandos na pasta extraída do kit.

```sh
sha256sum -c SHA256SUMS
sh onu-id offline --recuperacao openwrt/gpon/exemplo-recuperacao.json --json
```

O [guia](../gpon/BANCADA.md) descreve o exemplo fictício e as leituras de `uf-gpon data`. O formato v2 detectou uma pendência preservada indevidamente em cada cenário adulterado. A leitura do formato anterior v1 continua disponível sem essa verificação.

## Limites e retorno

As [29 verificações de bancada](../../ROADMAP.md) continuam abertas. Faltam a identificação e o controle elétrico do transceptor, a calibração, a via física, a integração do agendador de rajadas e das interrupções, a validação do GMAC e do switch e o registro na OLT autorizada. Os prazos físicos exigem medições. O controle de transmissão e os contadores virtuais não comprovam potência, recepção óptica nem negociação da criptografia. Mantenha a fibra desconectada.

A última versão instalada conhecida é `9c457380`. A placa não sofreu nenhuma alteração neste ensaio. Após um futuro teste em RAM, ainda será preciso verificar o retorno à versão instalada e conferir o perfil e a LAN.
