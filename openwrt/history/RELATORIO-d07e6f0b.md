# UF-WIFI rev. A · Verificação após reset e perda de supervisão

**Imagem de RAM d07e6f0b · 22 de dezembro de 2026**

O [controlador GPON](../gpon/rtl9607c_rxtx.c) agora repete as verificações do transceptor e do switch depois do reset da via. A partir de O2, se o monitor não concluir a verificação no prazo, o driver bloqueia novos pedidos de gerenciamento e tráfego de dados.

O trabalho ocorreu no PC. A máquina virtual usou um kernel x86-64, o módulo de teste com o código do driver, dispositivos sintéticos e ferramentas MIPS extraídas da imagem. A VM não teve disco ou interface externa. Não houve acesso à placa, à porta serial física, à flash ou a uma OLT.

## Verificações antes de O2

O perfil é aplicado uma única vez. O controlador relê A0, A2, A4 e APC na ordem direta e inversa durante a aplicação, antes da preparação da via e após o reset. São 24 leituras de blocos e 24 amostras de estado SMBus por partida bem-sucedida. A verificação termina com TX bloqueado e antes de habilitar a interrupção.

Após o reset, o [controle de VLANs](../gpon/rtl9607c_tables.c) repete as cinco verificações de porta e lê novamente as 4.096 entradas, incluindo as reservadas. A cada 32 entradas e ao terminar, o controlador confere o bloqueio de TX, a alimentação e o prazo de partida. Ele preserva a tabela ao encontrar uma divergência.

| Falha introduzida após o reset virtual | Casos |
| --- | ---: |
| Alteração de um byte em cada um dos quatro blocos ópticos | 4 |
| Falha de barramento em cada amostra de estado SMBus | 8 |
| Perda de isolamento na máscara do switch | 1 |
| Vencimento do prazo ou perda do bloqueio na última amostra | 2 |
| Filtragem global, ingresso, PVID e retenção das etiquetas nas duas portas | 5 |
| Porta PON na entrada 4095, erro de leitura ou vencimento após 2.048 entradas | 3 |
| Mudança de polaridade da interrupção | 1 |

O [ensaio de partida](../gpon/vm/fixture.c) exige a interrupção de cada tentativa sem abrir uma sessão, sem assumir a IRQ, sem reescrever a tabela e sem manter alimentação ou perfil parcial. Ao testar a metade da tabela, a primeira simulação alterava o prazo depois que a rotina já o tinha lido. O teste detectou a diferença de 32 entradas. A injeção agora ocorre antes da leitura do prazo.

## Prazo durante a sessão

A integração física precisa fornecer separadamente os prazos de partida e de supervisão. A margem de cinco minutos usada na VM acomoda a emulação. Os testes forçam o vencimento e dispensam uma espera de cinco minutos. A escolha dos valores da placa depende das medições de bancada.

O controlador só renova o prazo após confirmar avanço dos quadros, processar eventos GTC e verificar os caminhos ativos. A chegada de pacotes ou interrupções isoladas não renova a sessão. O relógio inclui o tempo de suspensão do sistema. O LuCI e `uf-gpon guard` identificam essa falha como `watchdog`, separadamente da partida e do prazo TO1 de ativação.

A rotina de limpeza precisa de acesso ao bloqueio de rede do kernel, chamado RTNL. O teste em O5 mantém esse bloqueio ocupado e força o vencimento com uma resposta OMCI e uma transmissão de dados em andamento. Ele exige a rejeição de um novo envio e de uma nova solicitação OMCI antes de liberar o bloqueio. Os descritores já entregues ao DMA continuam dependentes da confirmação de devolução. O software não consegue interromper uma operação física em andamento nem substituir a proteção elétrica do transmissor.

## Resultados no QEMU

O ensaio recusou as 24 partidas com falha. Em O2, confirmou a renovação após uma verificação completa e interrompeu a sessão quando o prazo venceu antes ou durante a verificação. Em O5, o teste manteve conexões abertas durante quatro falhas independentes.

| Evento virtual | Sessão antes → depois | Geração antes → depois | Resultado |
| --- | --- | --- | --- |
| Perda do sinal | 63 → 64 | 11 → 12 | Novo registro virtual e provisionamento OMCI |
| Perda da confirmação de alimentação | 64 → 65 | 24 → 25 | Serviço retirado mesmo sem alarme GTC |
| Inclusão da PON em VLAN reservada | 65 → 66 | 25 → 26 | Suspensão do serviço e recuperação após restauração do isolamento |
| Prazo de supervisão vencido | 66 → 67 | 26 → 27 | Recusa de dados e OMCI antes da rotina de limpeza |

As gerações entre 12 e 24 correspondem aos testes intermediários de ofertas inconsistentes e falhas de DMA. Em cada interrupção, o controlador retirou o serviço com um descritor de dados pendente. O descritor ficou entre os descartes antes da retomada. O contador de RX aceito permaneceu estável durante a pausa. Cada teste enviou um quadro com a concessão ausente e confirmou o descarte.

Na última interrupção, o LuCI e o comando `uf-gpon guard` usam a causa `watchdog`. A VM registrou `guard=idle last=watchdog phase=5 trips=106`. A nova sessão preservou o número 106. O total de descritores publicados permaneceu em 940 durante a pausa, com 931 concluídos, 8 descartados e 1 pendente. Após a devolução, havia 9 descartados e nenhum pendente. O contador de recepção aceita ficou em 919 nas duas amostras.

O cliente MIPS obteve oito concessões DHCP na VLAN 600. O ensaio verificou DNS e perda da rota nas quatro interrupções. Em todas havia um IPv4 residual com reabertura bloqueada. A nova geração começou sem IPv4 e com a interface fechada. O cliente voltou a obter endereço após a reabertura. O teste separado de renovação automática confirmou a renovação em 16,150 s e, após a suspensão das respostas, a retirada do endereço em 24,113 s da segunda concessão.

As 11 rodadas de tráfego devolveram 352 de 352 datagramas identificados. O percentil 95 do tempo de ida e volta variou de 0,101 a 1,055 ms por rodada. O TCP transferiu 32.768 bytes por sentido em cada rodada. As taxas agregadas foram 26,69 Mbit/s no envio e 75,45 Mbit/s na recepção. Esses tempos e taxas descrevem a VM e o escalonamento do PC. A velocidade da fibra continua desconhecida.

## Conferência local

O arquivo de registros (`artifacts/QEMU-d07e6f0b.zip`) contém somente os quatro ensaios sintéticos em JSON v4. O perfil de OLT vem do cenário de teste. Os contadores e as leituras da WAN vêm da execução. Extraia os JSON na pasta do kit de RAM (`artifacts/UF-WIFI-RAM-d07e6f0b.zip`) já descompactado, junto ao programa `onu-id`. Confira, por exemplo, o caso de supervisão.

```sh
sh onu-id offline --recuperacao qemu-d07e6f0b-watchdog.json --json
```

O resultado esperado em cada caso é **código 1**, com a criptografia da ONU sem confirmação nas leituras anterior e posterior. O verificador não presume a negociação. O exemplo fictício `openwrt/gpon/exemplo-recuperacao-wan.json` do kit usa dois lados concordantes e retorna zero.

Para repetir os ensaios na árvore de desenvolvimento, confira as [dependências](../README.md#optional-virtual-kernel-test) e use um caminho novo para o ZIP.

```sh
bash openwrt/build.sh --recheck
bash scripts/test.sh --full
bash scripts/test.sh
export UF_QEMU_MIPS="$(command -v qemu-mips-static)"
bash scripts/test.sh --mips
bash scripts/test.sh --bridge
python3 -B openwrt/gpon/test_vm.py --recoveries qemu.zip
```

Passaram 200 testes na suíte completa e 178 na rápida, com casos em comum. Também passaram os 38 testes MIPS e o ensaio isolado da bridge com quatro portas virtuais e um par Ethernet no lugar do rádio. A imagem, a árvore de dispositivos e o manifesto coincidiram byte a byte em duas compilações. O aviso anterior do nó `/soc` permanece. O ZIP do kit teve o mesmo SHA-256 em duas gerações e contém 50 entradas, incluindo o manifesto.

| Arquivo | Bytes | SHA-256 |
| --- | ---: | --- |
| UF-WIFI-RAM.uImage no kit d07e6f0b (`artifacts/UF-WIFI-RAM-d07e6f0b.zip`) | 4.130.727 | `eb3e09c7658990fe6f67ec0897d4884b7f3fa0b0a3d688ed8c0b8315b0f3563e` |
| `openwrt/UF-WIFI.dtb` no kit desta versão | 9.511 | `165a7f1f481afd0eafda51b4c2d3cef7c5157bd3b8fd56f674b59fbac6335b9c` |
| `artifacts/UF-WIFI-RAM-d07e6f0b.zip` | 4.230.608 | `956fa1bfa6ab52afe9327cd7158caae02c2e0d7f6cbbf6dabd6c56faa51a1aa4` |
| `artifacts/QEMU-d07e6f0b.zip` | 10.895 | `0891fe2043c61de1ff188788ee0e8eba41b6a2038ee5fee05fa0f0c606476d22` |

As [29 verificações de bancada](../../ROADMAP.md) permanecem abertas. A versão instalada conhecida é `9c457380`. Ainda faltam o controle elétrico e a calibração do transceptor real, a temporização da via, a integração das filas e interrupções físicas do GMAC, o registro na OLT e a confirmação do serviço e do tráfego na placa. Mantenha a fibra desconectada.
