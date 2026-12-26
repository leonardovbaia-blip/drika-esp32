# Drika ESP32

Assistente de voz pessoal numa ESP32 clássica (WROOM-32), baseada no projeto aberto Cozmo ESP32.

- `cozmo-bt/cozmo.ino` — firmware da placa: página de conversa, voz feminina com gírias, escuta pelo Chrome, Bluetooth A2DP, portal de Wi-Fi, mDNS `drika.local`.
- `cozmo_windows.py` — ponte no PC Windows: controle do computador e mouse, visão por print com calibração, pesquisa no Google, leitura/download de PDF oficial, documento guardado, memória e continuidade, TV Samsung, Telegram, Google Drive/Planilhas.
- `iniciar-cozmo.bat` — abre a ponte.

Segredos ficam fora do repositório: copie `cozmo-bt/secrets.example.h` para `secrets.h` e preencha. Tokens da ponte, Telegram e Google ficam em `ponte_config.json`/`client_secrets.json` locais.
