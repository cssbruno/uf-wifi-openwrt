# OpenWrt sobre o sistema de fábrica

A camada híbrida executa programas do OpenWrt 25.12.6 em uma pasta temporária sobre o Linux 3.18.24 da Ubiquiti. O firmware `v4.0.4.1137-c37.190905.1243` da unidade testada mantém os drivers GPON, OMCI, switch e Wi-Fi. O [monitor nativo](../gpon/README.md) pertence a uma experiência separada.

O pacote é um arquivo para extração em RAM. Não use no U-Boot, no atualizador web ou na recuperação da ONU. Mantenha a fibra desconectada durante os ensaios.

## Verificar sem equipamento

Siga o [guia de compilação](../README.md) e execute na raiz do projeto.

```sh
python3 -B openwrt/hybrid/run.py verify
python3 -B openwrt/hybrid/test_hybrid.py
python3 -B openwrt/hybrid/test_optica.py
```

Para simular uma amostra de ONU sem fibra, use `python3 -B openwrt/hybrid/offline.py --simular`. A simulação retorna 2 por diagnóstico parcial. O modo real por Ethernet é opcional e exige configuração local de interface, autenticação e chave de host previamente validada. Ele pode propor uma alteração temporária de endereço no PC com confirmação interativa.

## Ensaio realizado

O console de fábrica já estava autenticado. O [carregador](run.py) usou a [serial validada](../gpon/v3/README.md) para conferir a versão do sistema, a montagem somente para leitura da raiz e o tmpfs de `/var`. O [receptor](receive.c) verificou a transferência por blocos antes da extração. O [inicializador](isolate.c) preparou o chroot e reduziu o processo ao UID e GID 65534.

O [programa de coleta](uf) consultou os indicadores da ONU e o [serviço local](uf-service.uc) publicou um resumo no ubus. O sistema original permaneceu responsável pelo hardware. Os programas temporários se perdem no reinício. Não há servidor web ou DHCP adicional.

O [relatório](RESULTADO.md) registra O1 sem fibra, acesso a UCI e resposta do serviço `ufiber.status`. O estado O1 não confirma conectividade. O teste não avaliou cadastro, acesso à internet ou potência óptica em uma linha ativa.
