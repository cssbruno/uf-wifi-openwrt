# Resultado de bancada · UF-WIFI 1.0

O pacote final de 881.174 bytes foi transferido pelo CP2102 a 115200 8N1 para uma pasta nova em /var/tmp no UF-WIFI. O carregador conferiu o arquivo completo antes de extrair. O SHA-256 do pacote está em [SHA256SUMS](SHA256SUMS).

| Teste | Resultado |
| --- | --- |
| Kernel e sistema de arquivos | Linux 3.18.24 da Ubiquiti, raiz SquashFS somente para leitura e arquivos adicionais no tmpfs |
| OpenWrt | Programas 25.12.6 MIPS em chroot, UID 65534 |
| Configuração | UCI gravou e releu o valor de teste em RAM |
| Comunicação | ubusd e ucode responderam à chamada local ufiber.status |
| Reinício dos serviços | Testes passaram antes e depois de stop/start. O tempo de atividade do sistema avançou de 1.175 para 1.184 segundos |
| Óptica | europa_drv e omcidrv carregados. Processo omci_app ativo, interface pon0 down, ONU O1 sem fibra |
| Wi-Fi do sistema original | Fedora detectou UFiber-AP no canal 1 com WPA2. Não houve associação de cliente durante a verificação |
| Encerramento da primeira sessão | Consulta aos 1.203 segundos. Serviços em sessão sem terminal de controle, registro de serviço vazio. Sessão administrativa encerrada |
| Nova consulta pela serial | Três amostras sem fibra. ONU em O1, RX `-inf` (sem sinal mensurável), `pon0` inativa e quatro portas físicas sem enlace |
| [Diagnóstico offline](offline.py) | Simulação local executada. Sem enlace na interface do PC, o teste real no PC parou antes da conexão SSH e de qualquer alteração de rede |

Uma tentativa anterior perdeu 51 bytes pela serial. A verificação do arquivo a rejeitou antes da extração. O receptor atualizado passou no teste de rejeição e reenvio de bloco truncado em pseudoterminal. A nova transferência física foi concluída sem retransmissões.

O teste não incluiu cadastro na operadora, registro na OLT, estado O5, tráfego GPON, DHCP ou navegação por uma porta LAN. A camada depende do sistema de fábrica e não persiste após reinicialização. Veja o [guia de operação](README.md).
