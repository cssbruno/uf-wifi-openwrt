# UF-WIFI rev. A · Ensaio offline da imagem 9bdd34fa

**Resultado de 22 de dezembro de 2026** — na troca de serviço, o GMAC virtual descartou 60 quadros antigos da PON e preservou o quadro de cobre. A nova sessão reutilizou o mesmo fluxo de recepção e a VLAN 600. O teste foi executado no PC, sem acesso à placa, à serial física, à flash ou à OLT.

## Recepção antes e depois da troca

A imagem MIPS usa o anel de 1.024 posições do GMAC. Antes de publicar a concessão, o driver marca todos os descritores já concluídos. O NAPI confere o endereço, o tamanho, a segmentação e o marcador de fim do anel. A marca só sai ao rearmar a posição. Quadros de cobre seguem para o DSA. Os da porta 5 precisam de uma geração ativa, SID, motivo de entrega e VLAN válidos.

Para evitar que quadros da sessão antiga aguardem em uma fila da interface inferior, a PON usa entrega imediata a `pon0`. Esse caminho dispensa o agrupamento de pacotes por GRO, o redirecionamento por RPS e o XDP genérico. A recepção de cobre conserva o caminho original. O efeito sobre o desempenho da placa ainda precisa ser medido.

O ensaio no QEMU usou um kernel Linux x86-64, o código comum do driver e um anel simulado com 64 posições. O NAPI processou até 16 descritores por rodada.

| Posições | Condição | Resultado |
| ---: | --- | --- |
| 60 | Quadros da PON prontos antes da nova concessão, inclusive após a lacuna | Descartados antes da entrega a `pon0` |
| 1 | Posição ainda livre na troca de sessão | Aceitou um quadro novo após a concessão |
| 1 | Quadro de cobre na mesma fila | Seguiu pelo caminho da LAN |
| 2 | Endereço alterado em um descritor e marcador de fim invertido em outro | Descartados antes da classificação, com restauração dos descritores |

A volta seguinte aceitou outro quadro novo em uma posição que antes continha tráfego antigo. Os testes também recusaram injeção direta pela interface inferior, fluxo incorreto, motivo de gerenciamento, destino indevido, VLAN inválida, uso da reserva de memória e quadro nativo acima do limite.

## Resultados da execução

| Ensaio | Resultado |
| --- | --- |
| PC | 192 testes completos e 170 na suíte rápida, com sobreposição. Os testes C de núcleo, ativação, canal e armazenamento passaram com AddressSanitizer e UndefinedBehaviorSanitizer. |
| MIPS e bridge | 38 testes em MIPS, incluindo o LuCI. O ensaio separado em rede isolada verificou DHCP, queda e retorno de quatro enlaces, par do AP e isolamento da PON. |
| Recepção da PON | 864 quadros aceitos, 60 antigos, 3 com serviço inativo e 18 rejeitados na admissão. Os erros de descritor e as injeções fora do anel ficam fora desses totais. |
| Transmissão da PON | 904 publicações, 896 conclusões válidas, oito descartes e nenhuma pendência no fim. Uma fila cheia e quatro falhas provocadas. |
| OMCI | 49 pedidos admitidos e 37 respostas com conclusão confirmada. Nove descartes por revisão, duas retomadas sem interrupção e dois prazos vencidos. |
| Ativação virtual | Cinco entradas automáticas em O5, nove prazos TO1 vencidos, 3 eventos tratados pelo monitor e cinco falhas de interrupção. |
| Tráfego local | Dez rodadas em `pon0`, `pon0.303` e `pon0.600`. Conferência de MTU, rotas, DNS local e isolamento da administração. |
| UDP | 320 respostas em 320 envios de 1.024 bytes. Mediana por rodada de 0,039 a 0,058 ms e percentil 95 de 0,083 a 0,151 ms. |
| TCP | 327.680 bytes por sentido. Taxa agregada de 57,11 Mbit/s de saída e 177,20 Mbit/s de entrada na máquina virtual. |

### Falhas de sinal, alimentação e isolamento

Cada falha interrompeu a entrega UDP e retirou a rota. Em cada intervalo, um quadro recebido sem serviço foi descartado. Uma transmissão pendente foi retirada sem contar como conclusão válida. A contagem de quadros aceitos permaneceu estável até a nova leitura em repouso. O tráfego voltou depois de reabrir a VLAN.

O kit extraído comparou sete capturas de serviço e as três sequências de recuperação. A criptografia continuou sem confirmação antes e depois de cada falha. O verificador v3 identificou amostras adulteradas com avanço de RX durante a pausa ou com TX ainda pendente. Os formatos v1 e v2 passaram nas verificações que seus campos permitem.

## Arquivos conferidos

| Arquivo | Bytes | SHA-256 |
| --- | ---: | --- |
| Imagem de RAM no kit da versão (`artifacts/UF-WIFI-RAM-9bdd34fa.zip`) | 4.130.087 | `1a442b7fdd76177dc46b53984fcb39f767a2bf1a56b295c9282996f0658ef1f1` |
| `openwrt/UF-WIFI.dtb` no kit desta versão | 9.511 | `165a7f1f481afd0eafda51b4c2d3cef7c5157bd3b8fd56f674b59fbac6335b9c` |
| Kit de RAM (`artifacts/UF-WIFI-RAM-9bdd34fa.zip`) | 4.225.198 | `be2f5e8ffce2f6032b1a05ea56ea3af7584c0b44e994faa63742da779fdfc836` |

A recompilação reproduziu a imagem, a árvore e o manifesto byte a byte. Continua o aviso do compilador sobre a ausência de endereço no nome do nó `/soc`. Duas gerações do ZIP foram idênticas. A conferência dos 48 arquivos passou. O verificador recusou uma cópia da imagem com um bit alterado e um campo inesperado no JSON.

Para conferir o exemplo fictício sem USB, execute na pasta extraída do kit.

```sh
sha256sum -c SHA256SUMS
sh onu-id offline --recuperacao openwrt/gpon/exemplo-recuperacao.json --json
```

## Limites e retorno

As [29 verificações físicas](../../ROADMAP.md) continuam abertas. As etapas 16 a 18, 24 e 27 ganharam cobertura de software. A detecção de quadros antigos só abrange descritores já concluídos durante a verificação. O agendador físico precisa bloquear e esvaziar o fluxo antigo. O comportamento da placa, os prazos, o controle elétrico e a calibração do transceptor, a sincronização da via e o registro na OLT ainda dependem da bancada. O [guia](../gpon/BANCADA.md) descreve os contadores e o procedimento de conferência.

A versão instalada conhecida continua sendo `9c457380`. Mantenha a fibra desconectada. Após um futuro teste em RAM, confirme no reinício o retorno da versão instalada, do perfil e da LAN.
