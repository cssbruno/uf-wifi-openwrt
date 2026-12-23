# UF-WIFI rev. A · Abertura do canal de gerenciamento GPON

**Imagem de RAM b936d0e2 · 22 de dezembro de 2026**

Uma ONU pode chegar a O5 e ainda não conseguir trocar mensagens de gerenciamento. Esta versão verifica se os recursos reservados para o canal OMCI continuam disponíveis enquanto o controlador prepara a confirmação de `Configure_Port-ID`.

## O que o driver verifica

O [controlador](../gpon/rtl9607c_controller.c) faz duas verificações com a recepção de gerenciamento bloqueada. A primeira ocorre depois de preparar a sexta palavra da resposta e antes de colocá-la na fila urgente. A segunda ocorre após o enfileiramento e antes de liberar a recepção.

| Momento da falha | Comportamento exigido |
| --- | --- |
| Antes do enfileiramento | Nenhuma confirmação entra na fila. O canal permanece fechado. |
| Após o enfileiramento | Uma confirmação já entrou na fila. O controlador interrompe a sessão sem habilitar o canal nem repetir a mensagem. |
| Durante a preparação da resposta | Se a supervisão vencer, a escrita para antes da próxima palavra. |
| Durante a operação | Se a reserva de transmissão mudar, o monitor retira a sessão e exige nova ativação. |

Enfileirar uma confirmação no MAC não prova que a OLT a recebeu. O software não pode retirar uma confirmação já entregue à fila. O responsável pela placa precisa garantir que o motor DMA não consuma o novo anel antes da abertura e que a parada seja confirmada antes de liberar os buffers.

## Falhas introduzidas no QEMU

O [ensaio](../gpon/vm/guest_activation.h) usa uma sessão nova para cada falha. Os testes de descritores modificam a última posição do anel e mantêm a primeira intacta. Assim, conferir apenas a cabeça da fila seria insuficiente.

| Recurso | Alterações individuais | Por momento |
| --- | --- | ---: |
| Anel de recepção | Endereço do buffer, conclusão prematura, fim do anel, tamanho e duas palavras de metadados | 6 |
| Configuração e interrupção | Endereço base publicado, erro de leitura da interrupção e evento pendente | 3 |
| Reserva de transmissão | SID, GEM, sessão, identificador da última resposta e suporte ao formato estendido | 5 |
| Rota de gerenciamento | Decodificador de recepção e GEM de transmissão | 2 |
| Isolamento e supervisão | Filtragem de entrada da porta PON e prazo vencido | 2 |

Os 18 casos são repetidos dos dois lados do enfileiramento. Dois ensaios adicionais vencem o prazo após a terceira palavra da confirmação e alteram o GEM reservado para transmissão depois da abertura. O controlador precisa preservar a primeira causa da falha, fechar o caminho no switch, encerrar a recepção e liberar os recursos após a parada confirmada. Nenhum desses testes deve contabilizar uma mensagem OMCI recebida ou transmitida.

## Resultado da abertura do canal

Os 38 ensaios passaram. Nas 18 falhas anteriores ao enfileiramento, o MAC virtual não recebeu nenhuma confirmação. Nas 18 falhas posteriores, recebeu uma por tentativa. A recepção ficou fechada nos 36 casos. O teste do prazo interrompeu a resposta após a terceira palavra. No último caso, o canal abriu corretamente e o monitor detectou a alteração posterior do GEM da reserva TX. A sessão foi retirada.

O contador `uf-gpon gtc` registrou 44 entradas automáticas em O5, incluindo as 38 tentativas dedicadas a falhas do canal de gerenciamento. A verificação de serviço também precisa conferir se o canal de gerenciamento está operacional, se houve provisionamento OMCI e se existe uma concessão de dados ativa.

## Recuperação e rede

O teste completo manteve o canal operacional nos cenários válidos, incluindo provisionamento OMCI, perda de sinal e reativação. Cada falha abaixo deixou um descritor de dados pendente. O controlador descartou esse descritor antes de retomar o tráfego e recusou um quadro de teste durante a interrupção. O driver bloqueou a reabertura da VLAN 600 enquanto restava um endereço IPv4 anterior.

| Falha virtual | Sessão anterior → nova | Geração anterior → nova |
| --- | --- | --- |
| Perda de sinal | 101 → 102 | 11 → 12 |
| Perda de confirmação da alimentação | 102 → 103 | 24 → 25 |
| Perda do isolamento de VLAN | 103 → 104 | 25 → 26 |
| Prazo de supervisão vencido | 104 → 105 | 26 → 27 |

A diferença entre as gerações 12 e 24 decorre dos testes intermediários de ofertas rejeitadas e falhas de DMA. O ensaio terminou com 1.025 descritores de dados publicados, 1.016 concluídos, 9 descartados e nenhum pendente. O canal de gerenciamento contabilizou 52 recepções e 39 transmissões. O monitor recuperou duas recepções sem entrega de interrupção.

O cliente MIPS obteve oito concessões DHCP. As 11 rodadas de tráfego virtual devolveram 352 de 352 datagramas UDP. Cada rodada transferiu 32.768 bytes TCP por sentido. Os resultados descrevem o ambiente virtual. A vazão da fibra continua desconhecida.

## Validação local

A compilação para MIPS e a recompilação produziram imagem, árvore de dispositivos e manifesto idênticos. O aviso anterior sobre o endereço unitário do nó `/soc` permanece. O ZIP do kit saiu idêntico em duas gerações e contém 50 entradas, incluindo o manifesto. A suíte completa passou em 200 testes e a rápida em 178, com casos em comum. Passaram também os 38 testes MIPS e o ensaio de DHCP em bridge isolada com quatro portas virtuais e um par Ethernet simulando a ligação do ponto de acesso.

Os testes do controlador usam o módulo do driver em um kernel x86-64, com GMAC, barramento, interrupções e transceptor virtuais. As ferramentas MIPS vêm da imagem de RAM. O QEMU não tem disco nem adaptador de rede externo. Não houve acesso à placa, à porta serial física, à flash ou a uma OLT.

| Arquivo | Bytes | SHA-256 |
| --- | ---: | --- |
| `openwrt/UF-WIFI-RAM.uImage` no kit desta versão | 4.131.287 | `bc730839ab70af289a99d4c8162aed860c8e401bfbbbea8e7a654134840e11ef` |
| `openwrt/UF-WIFI.dtb` no kit desta versão | 9.511 | `165a7f1f481afd0eafda51b4c2d3cef7c5157bd3b8fd56f674b59fbac6335b9c` |
| `artifacts/UF-WIFI-RAM-b936d0e2.zip` | 4.231.526 | `54f660a7d350d1788350ab80452af9c53c5c54d71ae24d24e7c4c38e0b579317` |
| `artifacts/QEMU-b936d0e2.zip` | 10.915 | `6eb50a66cb31c39a1d413f1bd277ec445db2fbd6b851de9abb5ecf62dea5c346` |

Extraia os quatro registros JSON do QEMU na pasta do kit descompactado, junto de `onu-id`. Confira um caso com o comando abaixo.

```sh
sh onu-id offline --recuperacao qemu-b936d0e2-watchdog.json --json
```

O verificador retorna código 1 nos quatro casos. As duas pendências esperadas em cada registro são a criptografia da ONU antes e depois da recuperação. A OLT virtual fornece o perfil esperado, mas o agendador não confirma a negociação de forma independente. Os arquivos descrevem as quatro recuperações de serviço. Os testes de falha na abertura do canal são executados pelo [módulo de teste](../gpon/vm/guest_activation.h).

Para repetir os testes na árvore de desenvolvimento, siga as [dependências do ensaio virtual](../README.md#optional-virtual-kernel-test) e escolha um novo nome de arquivo para a exportação.

```sh
bash openwrt/build.sh --recheck
bash scripts/test.sh --full
bash scripts/test.sh
export UF_QEMU_MIPS="$(command -v qemu-mips-static)"
bash scripts/test.sh --mips
bash scripts/test.sh --bridge
python3 -B openwrt/gpon/test_vm.py --recoveries qemu.zip
```

As [29 verificações físicas](../../ROADMAP.md) permanecem abertas. A versão instalada conhecida continua sendo `9c457380`. Faltam o controle elétrico e a calibração do transceptor, a temporização da via, as filas e interrupções reais do GMAC e a validação do registro e do tráfego em uma OLT de bancada. Mantenha a fibra desconectada.
