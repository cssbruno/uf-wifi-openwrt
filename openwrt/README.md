# Compilação local

Execute os comandos na raiz do repositório, em Linux x86-64, com usuário comum e caminho sem espaços. A compilação não acessa a placa. Os scripts com `--download` obtêm os arquivos externos e verificam as somas antes de usá-los.

O kernel Linux 6.18.68 recebe os patches genéricos e Realtek do [OpenWrt 571bfe7](https://github.com/openwrt/openwrt/tree/571bfe73483f99db2f062eea13222155ab0ee35c). O [initramfs](ramfs.py) usa uma seleção dos programas MIPS big-endian do OpenWrt 25.12.6 para Malta, sem seu kernel ou seus módulos. A [configuração do kernel](kernel.config) e a [árvore do UF-WIFI](rtl9607_ubnt_uf-wifi.dts) estão aqui.

## Preparação

- Instale GCC, GNU make, binutils, patch, tar, xz, zstd, bison, flex, bc, cabeçalhos de desenvolvimento de OpenSSL e ELF, Bash, Python 3.10+ e curl. A variante híbrida também usa CMake e Ninja.
- Para executar todos os testes locais, inclua `hexdump` e `lrzsz`. O teste com pseudoterminal usa `/dev/shm`.
- Veja [sources.sha256](sources.sha256) para os quatro arquivos de base. A compilação do AP também exige o par assinado `regulatory.db` e `regulatory.db.p7s` conforme [radio.sha256](ap/radio.sha256). O script usa os arquivos de `/lib/firmware/` quando ausentes em `work/uf-wifi-build/radio/`. Se os hashes divergirem, interrompa e confira a versão. Não desative a verificação.

## Imagens nativas

Cada etapa usa a anterior. Para gerar somente a v3, a linha da variante AP completa pode ser omitida. Para a suíte completa, execute todas as etapas.

```sh
bash openwrt/build.sh --download
bash openwrt/ap/build.sh --download
bash openwrt/ap/build.sh --compact --download
bash openwrt/gpon/build.sh
bash openwrt/gpon/v3/build.sh
python3 -B openwrt/gpon/guarded.py verify
```

O diretório `work/uf-wifi-build/` recebe as árvores do kernel e a ferramenta MIPS. A v3 depende da v2 para conferir o objeto do monitor e as alterações no DTB. Os verificadores de imagem usam os arquivos nas respectivas pastas do projeto.

| Variante | Local dos hashes | Uso |
| --- | --- | --- |
| Base | [SHA256SUMS](SHA256SUMS) | Diagnóstico inicial, PCIe desativado |
| AP completa | [ap/SHA256SUMS](ap/SHA256SUMS) | Imagem de referência para o rádio |
| AP compacta | [ap/compact/SHA256SUMS](ap/compact/SHA256SUMS) | Ponto de acesso com menos bibliotecas |
| Monitor v2 | [gpon/SHA256SUMS](gpon/SHA256SUMS) | Base de comparação do driver |
| Monitor v3 | [gpon/v3/SHA256SUMS](gpon/v3/SHA256SUMS) | Diagnóstico com reserva de GPIOs |
| Híbrida | [hybrid/SHA256SUMS](hybrid/SHA256SUMS) | Camada temporária sobre o kernel de fábrica |

Os scripts geram novos arquivos `SHA256SUMS`. Compare-os com a referência publicada usando `git diff HEAD -- 'openwrt/**/SHA256SUMS' openwrt/SHA256SUMS`. Para repetir a compilação da v3 sem substituir os resultados da primeira compilação, use `bash openwrt/gpon/v3/build.sh --recheck`. Investigue qualquer diferença antes de considerar um ensaio físico.

## Camada híbrida e testes completos

A ferramenta MIPS e o arquivo de programas vêm da primeira etapa de compilação. O pacote híbrido tem um processo de geração separado.

```sh
bash openwrt/hybrid/compile.sh receive isolate
bash openwrt/hybrid/ubusd.sh --download
python3 -B openwrt/hybrid/build.py
python3 -B openwrt/hybrid/run.py verify
bash scripts/test.sh --full
```

A simulação de reset roda no PC na suíte básica. Para também compilar o executável de teste para MIPS, use `bash openwrt/gpon/build_reset.sh`. Os arquivos da Ubiquiti usados nas análises históricas são externos. Nenhum backup, firmware de fábrica ou credencial é necessário para compilar ou testar localmente.

Veja as [condições do ensaio em RAM](gpon/v3/README.md) e os [resultados observados](gpon/RESULTADO.md).
