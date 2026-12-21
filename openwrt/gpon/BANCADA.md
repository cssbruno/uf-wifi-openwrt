# UF-WIFI rev. A · Perfil persistente de bancada

**Mantenha a fibra desconectada.** Esta imagem permite editar o serial GPON e o MAC de `pon0`, consultar o controlador e testar o processamento local de quadros. O driver ainda não inicializa a parte óptica da placa. O teste local não confirma emissão de luz, registro na OLT ou acesso à internet.

## Abrir o LuCI sem USB

A imagem instalada `9c457380` reúne o kernel, o OpenWrt e o LuCI em um único arquivo. A versão `478ba677` é para testes em RAM. Ela verifica o caminho até o switch e impede que a retomada do serviço ative todas as VLANs. Ao desligar, a placa volta à versão instalada na próxima partida. Use o utilitário da versão instalada para salvar o perfil, pois ele confere o conteúdo do banco antes de gravar.

O UF-WIFI oferece o painel e endereços DHCP para a bancada. Deixe a fibra desconectada e use uma conexão Ethernet direta. Não conecte essa LAN a outra rede com DHCP.

1. Ligue a unidade e conecte o cabo a uma porta LAN. O Wi-Fi inicia desligado.
2. Use IPv4 automático no dispositivo de acesso. Se necessário, configure temporariamente `192.168.58.2/24` sem gateway.
3. Abra [LuCI](https://192.168.58.1/) e entre com o usuário `admin`. A senha está no PC de compilação, em `uf-wifi-openwrt/private/UF-WIFI-LuCI.txt`. Guarde-a com segurança. O certificado local é autossinado e muda a cada partida. Confira a impressão digital SHA-256 do certificado com `sha256sum /tmp/uf-luci/cert` pela UART antes de inserir dados sensíveis.
4. Em **Rede / GPON**, confira a VLAN configurada, a detecção de quadros e o estado real da ONU. **Atualizar** refaz as leituras. Use **Sair** no fim.

A sessão do LuCI e as novas edições ficam na RAM. Ao ligar novamente, o equipamento recupera da flash os dados do perfil que já estava gravado. O painel não oferece gravação direta na flash. Para tornar uma alteração de serial, MAC ou modo permanente nesta unidade, use a UART conforme descrito abaixo. O SLID fica fora desse perfil.

## Utilitário de manutenção por USB

Use Linux com Python 3, `fuser` e `sb` do pacote lrzsz. Extraia todo o ZIP e abra um terminal na pasta que contém este guia. Confira o pacote antes de conectar o equipamento.

```sh
sha256sum -c SHA256SUMS
sh onu-id verify
```

Use a fonte original e a conexão UART já validada para esta placa. No comando abaixo, substitua `NOME_DO_ADAPTADOR` pelo nome exato do adaptador verificado. Não alimente a placa pelo adaptador USB.

```sh
export UF_SERIAL=/dev/serial/by-id/NOME_DO_ADAPTADOR
```

## Antes do teste óptico

O [Broadband Forum](https://www.broadband-forum.org/certifications/bbf-247-gpon-onu-certification) classifica o MitraStar GPT-2741GNAC como ONU. Ele pode servir de referência para o técnico. Para registrar o UF-WIFI, a outra ponta precisa de uma OLT GPON de teste identificada e autorizada.

Mantenha o UF-WIFI sem fibra nesta versão. A [Ubiquiti](https://dl.ui.com/qsg/UF-WIFI/UF-WIFI_EN.html) alerta contra a ligação direta aos módulos UF-GP-B+ e UF-GP-C+. Não olhe na extremidade da fibra ou do módulo.

Para a próxima etapa, registre o modelo da OLT, o modelo do medidor, a potência em dBm na saída atenuada da bancada e a capacidade de medir rajadas da ONU. São necessários também os dados elétricos de TXDIS e TXPWR, o indicador de sincronismo da via e o procedimento de calibração do transceptor instalado. A faixa de potência do produto não define os valores dos registradores internos. Não envie senhas ou identificadores de assinantes.

## Partida opcional em RAM para diagnóstico

**Pule esta etapa na unidade já instalada.** O ZIP não instala o firmware nem seleciona bancos. A gravação de perfis exige a instalação específica desta bancada.

Somente com a placa parada no prompt `9607C/9603C#` do U-Boot, feche o terminal serial e execute no computador o comando abaixo. Se a placa estiver no Linux, pule esta etapa apenas se a imagem deste pacote já estiver em execução.

```sh
sh onu-id boot-ram
```

O carregador verifica a versão do U-Boot, a memória e o arquivo transferido. Aguarde a conclusão. Mantenha o rádio desligado e o terminal serial fechado durante o uso do utilitário.

## Escolher o modo da OLT

Sem perfil salvo, a placa usa **Auto**, serial vazio e MAC aleatório. Com perfil salvo, ela recupera o modo e os dados atribuídos durante a partida. O restante do sistema de arquivos continua em RAM.

No LuCI, escolha **Automático** ou **Somente bancada** e clique em **Aplicar modo**. O primeiro aceita os parâmetros de uma sessão simulada. O segundo impede a entrada em sessão e mantém os testes locais. Confirme o resultado com **Atualizar**. O atalho `sh onu-id preparar` abre o mesmo LuCI no navegador.

O modo Auto implementa parte do protocolo OMCI básico, com um T-CONT e uma porta GEM de dados. Os testes usaram sequências simuladas. Nenhuma OLT física Huawei, ZTE ou FiberHome foi validada. O modo não detecta o fabricante, não busca dados de outro modem e não liga o laser.

## VLAN da WAN e registro óptico

A imagem configura a VLAN **600** em `pon0.600` a cada partida. A interface `gpon_wan` fica fora da rede local, sem IP e com início desativado até existir serviço GPON. Os quatro conectores Ethernet continuam na LAN.

No LuCI, em **Rede / GPON → VLANs da WAN**, informe até oito IDs adicionais de 1 a 4094 separados por espaços ou vírgulas. **Aplicar VLANs** guarda a lista em RAM. Aguarde cinco segundos e clique em **Atualizar** para conferir as interfaces criadas. Deixe a lista vazia para remover as extras manuais. O driver do switch reserva os IDs de 4084 a 4094 para uso interno das bridges. O Linux pode criar essas interfaces, mas o encaminhamento físico delas não foi validado.

**Automática e manual** é a opção inicial. A cada cinco segundos, o serviço combina a lista com até oito VLANs vistas nos quadros de uma sessão GPON ativa. Ao encerrar a sessão, o serviço remove as interfaces inativas que criou somente por detecção. **Somente manual** conserva as extras da lista e a 600. O serviço não escolhe a VLAN de internet, não solicita IP e não une a WAN à LAN. As extras e a opção manual não fazem parte do perfil gravado por USB.

Use `sh onu-id vlan` para consultar a detecção automática. O primeiro trecho mostra o que foi configurado. O restante só conta quadros da sessão de dados atual. O detector não envia sondas nem troca a VLAN. Uma lista com vários IDs não permite identificar sozinha qual deles transporta internet. Sem serviço, o resultado esperado é **aguardando serviço GPON**.

O aviso `registration=unsupported` indica que esta placa ainda não tem um canal físico de registro ativo. O pedido de autenticação por senha foi testado com um controlador virtual e dados fictícios. A [recomendação G.984.3, apêndice VI](https://www.itu.int/rec/T-REC-G.984.3-201401-I/en) descreve como o identificador de registro pode ser usado na autenticação GPON. A operadora precisa confirmar o método e o formato. Não coloque o SLID nos campos de serial ou MAC. No campo **SLID de bancada**, use somente dados fictícios para os testes locais. São aceitos dez caracteres ASCII visíveis sem espaços ou vinte dígitos hexadecimais. **Guardar em RAM** grava dez bytes em um arquivo temporário restrito. O LuCI não exibe o conteúdo salvo. **Apagar** ou reiniciar remove o valor. O driver físico ainda não usa esse arquivo para autenticação.

## Consultar e testar

Em **Identificação**, informe apenas os campos que deseja atualizar. O LuCI confirma a leitura no driver sem mostrar os valores. **Aplicar dados** altera a sessão atual. Para salvar o serial, o MAC e o modo ativos, use `sh onu-id salvar` pela USB. O utilitário confere os dados após o reinício. A LAN cai brevemente. Não desconecte a alimentação durante a gravação.

A placa conserva até duas versões do perfil em texto legível na flash. Mantenha o acesso físico restrito. Uma atualização do banco 1 pode apagar essas versões. Para removê-las, execute na ordem `sh onu-id restore`, `sh onu-id perfil auto` e `sh onu-id salvar`. Se a confirmação falhar, confira a alimentação, a UART e o estado da placa antes de repetir.

Com a fibra desligada e um cabo na LAN, use `sh onu-id bancada`. O teste usa um evento de link que o switch pode ter registrado anteriormente. Também verifica os quadros locais e, caso haja um serial configurado, simula o registro. Se a interrupção falhar, confira a conexão LAN e a versão carregada. Um resultado positivo não autoriza conectar a fibra.

Execute cada comando no computador. Use somente os identificadores atribuídos a esta ONU. O editor pede os valores em campos ocultos. O serial tem quatro caracteres de fabricante e oito dígitos hexadecimais. O MAC usa seis pares hexadecimais separados por dois-pontos.

| Comando | O que conferir |
| --- | --- |
| `sh onu-id perfil` | Consulta o modo atual |
| `sh onu-id perfil auto` | Aceita os parâmetros da OLT quando o controlador estiver apto |
| `sh onu-id perfil bench` | Bloqueia novas sessões GPON e mantém os testes locais |
| `sh onu-id status` | Estado do driver sem exibir identificadores |
| `sh onu-id vlan` | VLAN local e observações passivas da sessão GPON |
| `sh onu-id irq-test` | Confirma a interrupção do switch pela LAN e a restauração da máscara |
| `sh onu-id channel` | Estado real do controlador. Com a via GPON desligada, espere `GTC unavailable` e código de saída 2. Se houver dados, o comando compara três leituras. |
| `sh onu-id set` | Grava o serial e o MAC em RAM. Use `set serial` ou `set mac` para alterar só um campo. |
| `sh onu-id test` | Simula a ativação GPON com o serial informado |
| `sh onu-id rx-tx` | Verifica três quadros Ethernet no driver, incluindo um com VLAN. O resultado esperado é 3.092 bytes em cada sentido. |
| `sh onu-id restore` | Limpa os identificadores na sessão atual e mantém o modo. |
| `sh onu-id salvar` | Grava os ajustes atuais, reinicia e confere os dados carregados. |

Se aparecer `lane 0x1f` e `rst_done=0`, a via GPON está desligada e o controlador não confirmou a conclusão do reset. Um teste local bem-sucedido pode coexistir com esse resultado. O indicador `tx_checks=1` descreve configurações digitais e não comprova transmissão.

O comando de gravação do perfil mantém o banco de inicialização. Não use o arquivo de teste com sysupgrade ou com o atualizador do fabricante. Os registros de partidas de diagnóstico ficam em `private/serial`. Mantenha esses arquivos privados.
