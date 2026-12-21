# UF-WIFI rev. A · Recuperação da unidade de bancada

A placa tem uma única imagem inicializável. O U-Boot carrega o OpenWrt com LuCI do banco 0. O banco 1 não contém firmware de resgate. A área reservada no fim de R1 ainda guarda os registros de identidade. Não altere os seletores para o banco 1.

## Acesso ao LuCI

Conecte um cabo direto à LAN, com IPv4 automático, e abra [o LuCI](https://192.168.58.1/). Em caso de falha do DHCP, teste `192.168.58.2/24` sem gateway. A senha está no PC que gerou a imagem, em `private/UF-WIFI-LuCI.txt`, dentro do projeto. O certificado é autossinado e muda a cada reinício. Confira a impressão digital SHA-256 com `sha256sum /tmp/uf-luci/cert` na UART.

## Se o sistema não iniciar

Mantenha a fibra desligada. Use a UART da bancada a 115200 8N1, sem controle de fluxo, e a alimentação original do UF-WIFI. Não alimente a unidade pela UART. Durante a partida, interrompa a contagem do U-Boot. Confira os seguintes valores sem gravar a flash.

```text
printenv sw_active sw_commit sw_tryactive img0_kernel img1_kernel
iminfo 94080000
```

Na configuração instalada, os três seletores são 0, 0 e 2. Os endereços são `94080000` e `95030000`. Um checksum inválido ou outra disposição exige diagnóstico antes de qualquer gravação.

Se o U-Boot ainda estiver disponível, o [procedimento de RAM](README.md) permite carregar a imagem local verificada por YMODEM. Ele não reinstala o firmware na flash. Não use sysupgrade, atualização pelo painel nem arquivos de outra revisão.

## Backups do PC

O diretório privado ao lado do projeto contém duas cópias de 32 MiB, cada uma com seu próprio `SHA256SUMS`.

- `stock-v4.0.4` contém a NOR da unidade com o software original.
- `antes-do-LuCI` contém a NOR imediatamente anterior à instalação do LuCI. A cópia foi reconstruída com os blocos inalterados do backup, a imagem dessa etapa, o perfil e as páginas atualizadas da placa. Os 128 blocos de 256 KiB foram conferidos contra a NOR.

Use `sha256sum -c SHA256SUMS` na pasta correspondente para conferir os arquivos. Eles contêm dados privados desta unidade. Não os distribua nem os use em outra placa. A restauração integral com gravador externo não foi testada.
