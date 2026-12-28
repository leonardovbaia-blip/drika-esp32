# Drika ESP32

Assistente de voz pessoal rodando numa **ESP32 clássica (WROOM-32 DevKit 30 pinos)**, projeto próprio, nascido na bancada e evoluído função por função. A placa é o corpo; a conversa acontece na página dela no navegador do celular/PC, e uma ponte em Python no PC Windows dá a ela acesso ao computador, à TV e aos serviços.

> A Drika da placa é uma IA própria deste projeto, com memória e estado locais salvos na ponte. Ela não compartilha memória com nenhum outro assistente.

## Funcionalidades

### Conversa
- Voz feminina, educada, com gírias leves de quebrada (OpenAI TTS), com voz do navegador como reserva.
- Escuta gratuita pelo reconhecimento de voz do Chrome, em português, sem custo de transcrição.
- Turno simples: ela fala e não escuta; escuta e não fala. Espera 2,5s de silêncio antes de processar, pra não cortar o comando no meio.
- Saudação variada por hora e contexto, retomando o último assunto.
- Cérebro GPT-4o com ferramentas e regras de execução: confirma só depois que a função volta com sucesso, nunca promete pra depois.

### Memória e continuidade
- Memória de longo prazo salva no PC (`memoria_drika.json`): assuntos pesquisados, preferências e fatos que você mandar guardar.
- Estado persistente (`estado_drika.json`): histórico, ações e erros. Desligou e ligou, ela continua de onde pararam, sem repetir pesquisa nem erro.

### Pesquisa e documentos por voz
- Pesquisa sempre abrindo o **Google no Chrome do PC**, pra você acompanhar, e lê o conteúdo das páginas dos resultados, não só o resumo.
- Navega como humano: entra nos sites, lê, rola a página e abre outro resultado se precisar.
- **Documento por voz**: peça pra achar um edital/PDF específico e ela procura, prioriza a fonte oficial e a banca, recusa documento de outro assunto, baixa o PDF pra `Downloads/Drika`, abre no Chrome e guarda o texto inteiro (`documento_atual.json`).
- Depois responde perguntas sobre o documento consultando os trechos e a seção inteira da matéria no anexo.
- Correção de erro de escuta na busca (ex.: "sebraesp" vira Cebraspe; ano antigo em concurso atual é tratado como erro de transcrição).
- Gera PDF de resumos e questões.

### Controle do computador
- Acesso amplo ao PC pela ponte: abrir programas e sites, pesquisar no Google/YouTube, tocar vídeo direto, digitar, atalhos de teclado, volume, mídia, configurações do Windows, bloquear, suspender, reiniciar e desligar (com confirmação).
- **Mouse 100%**: mover, clicar (sempre botão esquerdo; direito só quando pedido), clique duplo, arrastar e rolar a página.
- **Visão por print**: ela enxerga a tela, acha o alvo e clica com calibração em duas passadas (estimativa na tela inteira + zoom no recorte pra acertar o centro exato), conferindo o resultado depois.
- WhatsApp por rascunho: cola a mensagem e só envia com sua confirmação.
- Página escrita por voz, aberta no VS Code/Chrome.

### TV Samsung (Tizen)
- Conexão mantida aberta pela ponte, sem precisar reconectar.
- Ligar/desligar, volume, mudo, canais, canal direto por número, fonte/entrada, menu, guia, info, sair, modo imagem/som.
- Abrir YouTube, Netflix, Prime Video, Disney+, Globoplay, Spotify e Max na TV.
- Timer pra desligar e modo filme.
- Se você disser "na TV", ela usa a TV; "no computador", usa o PC.

### Telegram
- Envia texto, listas, notícias e PDF de resumo pro seu Telegram pelo bot.
- Envia questões de múltipla escolha como quiz, com a resposta certa marcada.
- Descobre seu chat sozinha: mande "oi" pro bot uma vez.

### Google Drive e Planilhas
- Leitura e escrita: buscar arquivo pelo nome, ler documento/PDF/planilha, salvar texto no Drive e ler/escrever células de planilha.
- Escrita em planilha só depois da sua confirmação por voz do valor novo.

### Casa e rede
- Varredura de aparelhos na rede local (achar TV e outros aparelhos pelo IP). SmartThings foi removido.
- Caixa de som Bluetooth direto na ESP32 (A2DP): procurar, salvar, testar som e reconectar ao ligar. A voz ainda sai do navegador.
- Portal de Wi-Fi: sem rede conhecida, ela abre o hotspot `Drika-Config` pra você apontar a rede nova. Página acessível por `http://drika.local` ou pelo IP da placa.

### Estudos para concurso
- Pesquisa editais e o estilo/formato de qualquer banca na hora, sem banca embutida no código.
- Resume conteúdo programático a partir do edital carregado e cria questões fiéis ao estilo da banca e ao nível do cargo.

## Arquitetura

| Parte | Arquivo | Papel |
|---|---|---|
| Firmware ESP32 | `drika/drika.ino` | Página de conversa, voz, ferramentas, Bluetooth, portal Wi-Fi, mDNS |
| Ponte Windows | `drika_windows.py` | PC, mouse, print, pesquisa, documentos, memória, TV, Telegram, Drive |
| Lançador | `iniciar-drika.bat` | Abre a ponte no Windows |

A ponte escuta na rede local (porta 8765), travada por origem da página da placa e token. Segredos nunca vão pro repositório.

## Instalação passo a passo

### 1. O que você precisa
- ESP32 clássica WROOM-32 DevKit (30 pinos) e cabo USB de dados.
- PC Windows com Chrome e Python 3.
- Chave da OpenAI com créditos.
- Celular ou PC na mesma rede Wi-Fi 2,4 GHz.
- Opcional: TV Samsung smart, bot no Telegram, conta Google.

### 2. Gravar a placa
1. Instale a **Arduino IDE 2** e o pacote **ESP32 da Espressif** (Boards Manager).
2. Instale as bibliotecas: `Adafruit SSD1306`, `Adafruit GFX Library`, `ArduinoJson`, `ESP32Servo` (Kevin Harrington).
3. Baixe os ZIPs de [ESP32-A2DP](https://github.com/pschatzmann/ESP32-A2DP) e [arduino-audio-tools](https://github.com/pschatzmann/arduino-audio-tools) e adicione em **Sketch → Include Library → Add .ZIP Library**.
4. Copie `drika/secrets.example.h` para `drika/secrets.h` e preencha Wi-Fi 2,4 GHz, chave OpenAI, cidade/coordenadas e, depois do passo 3, o IP e o token da ponte.
5. Configure: **Board: ESP32 Dev Module**, porta COM da placa, **Partition Scheme: Huge APP (3MB No OTA/1MB SPIFFS)**.
6. Clique em **Upload** (segure BOOT se travar em "Connecting..."). Mantenha só um `drika.ino` na pasta, junto do `secrets.h`.

### 3. Rodar a ponte no PC
1. Instale o Python marcando **"Add python.exe to PATH"**.
2. Coloque `drika_windows.py` e `iniciar-drika.bat` na mesma pasta e abra o `.bat`.
3. A janela mostra o **IP do PC** e o **token da ponte**: cole os dois no `secrets.h` (`BRIDGE_PC_IP` e `BRIDGE_TOKEN`), salve e grave a placa de novo.
4. Deixe a janela da ponte aberta. O token fica salvo em `ponte_config.json` — não apague esse arquivo.
5. Abra a página dela no Chrome: `http://drika.local` ou o IP da placa. Se o microfone for bloqueado em página http, libere em `chrome://flags` → **Insecure origins treated as secure** → adicione o endereço dela → Enabled → reinicie o Chrome.
6. Clique em **CONVERSAR** e fale. Teste: "abre o YouTube", "pesquisa o edital que eu pedir e baixa o PDF".

### 4. TV Samsung (opcional)
1. Na página dela, seção **TV Samsung**, digite o IP da TV e salve.
2. Na primeira conexão, aceite o pedido de autorização na tela da TV com o controle.
3. A ponte mantém a conexão aberta e reconecta sozinha.

### 5. Telegram (opcional)
1. Crie um bot com o **@BotFather** e guarde o token (nunca cole em foto ou conversa pública).
2. No `ponte_config.json`, ao lado da ponte, acrescente `"telegram_token": "seu-token"`.
3. Reinicie a ponte, mande "oi" pro bot no Telegram e peça: "manda 5 questões de informática no Telegram".

### 6. Google Drive e Planilhas (opcional)
1. Em [console.cloud.google.com](https://console.cloud.google.com), crie um projeto e ative **Google Drive API** e **Google Sheets API**.
2. Em **Credenciais**, crie um **ID do cliente OAuth** do tipo **Aplicativo para computador** e baixe o JSON.
3. Renomeie para `client_secrets.json` e coloque ao lado do `drika_windows.py`. Não compartilhe esse arquivo.
4. Na **Tela de permissão OAuth**, adicione seu e-mail em **Usuários de teste**.
5. Com a ponte rodando, abra `http://127.0.0.1:8765/google/conectar` no Chrome do PC e autorize (aviso de app não verificado é normal: **Avançado → Acessar**).
6. Teste por voz: "procura minha tabela de preços no Drive".

### 7. Usar fora de casa
- Sem rede conhecida, ela abre o hotspot **`Drika-Config`** (senha `12345678`): conecte o celular, abra `192.168.4.1/wifi`, escolha a rede 2,4 GHz e salve.
- Controle de PC/TV, memória e documento dependem da ponte no PC de casa; na rua ela conversa e responde.

## Segurança
- Nunca envie foto de `secrets.h`, `ponte_config.json` ou `client_secrets.json`: eles contêm chaves e tokens. Se expuser, revogue e gere novos.
- O print da tela usado na visão vai para a OpenAI; não peça clique com senha ou conversa privada aberta.
- A ponte só aceita comandos da página da placa com o token certo.


## Buscador próprio (SearXNG)

A ponte pergunta primeiro para um SearXNG local (buscador que junta dezenas de fontes, sem captcha e sem chave), e somente ele (Google/Bing/DuckDuckGo/Ecosia foram removidos: so ruido e captcha).

1. Instale o Docker Desktop (no Windows, rode `wsl --install` como administrador e reinicie se pedir).
2. Na pasta do projeto: `docker compose -f docker-compose-searxng.yml up -d`
3. Abra `http://127.0.0.1:8888` para conferir. O `searxng/settings.yml` já vem com o formato JSON ligado, que é o que a ponte lê.
4. Para subir sozinho ao ligar o PC: no Docker Desktop, engrenagem > General > "Start Docker Desktop when you sign in"; e uma vez no terminal: `docker update --restart unless-stopped drika-searxng`.

## Tela OLED e bateria

![Pinagem ESP32](docs/esp32-pinagem.png)

| Modulo | Pino do modulo | Vai para a ESP32 |
|---|---|---|
| Tela OLED | GND | GND |
| Tela OLED | VCC | 3V3 |
| Tela OLED | SCL | D22 |
| Tela OLED | SDA | D21 |
| Microfone INMP441 | VDD | 3V3 |
| Microfone INMP441 | GND | GND |
| Microfone INMP441 | SD | D32 |
| Microfone INMP441 | WS | D25 |
| Microfone INMP441 | SCK | D26 |
| Amplificador MAX98357A | VIN | VIN (5V) |
| Amplificador MAX98357A | GND | GND |
| Amplificador MAX98357A | LRC | D25 |
| Amplificador MAX98357A | BCLK | D26 |
| Amplificador MAX98357A | DIN | D27 |
| Amplificador MAX98357A | SD_MODE / GAIN | sem ligacao |
| Alto-falante | + / - | OUT+ / OUT- do amplificador |
| Bateria | + (~4-5V) | VIN |
| Bateria | - | GND |

- OLED 0,96" I2C: GND->GND, VCC->3V3, SCL->D22, SDA->D21 (placa desligada ao soldar).
- Bateria no VIN aceita 5-12V; modulo reaproveitado com saida ~4V tambem funciona.
  Nunca USB e bateria/boost ao mesmo tempo no VIN.

## Estado em 27/12/2026
- OLED 0,96" I2C soldado (GND, VCC→3V3, SCL→D22, SDA→D21): rostinho aceso.
- Alimentacao por bateria via modulo reaproveitado, saida ~4V no VIN.
- Lembretes por voz (Telegram), busca somente SearXNG + doc_find,
  documento ja encontrado e lembrado e aberto direto.
- Wake word: somente com modelo proprio "Drika" (drika.onnx); sem substituto.


## Varredura 28/12/2026
- Removidos arquivos temporarios de geracao de imagem.
- Busca ativa: somente SearXNG + doc_find (funcoes antigas de outros
  buscadores permanecem no codigo, sem uso, para referencia).
- SmartThings: codigo legado presente, sem uso; nao reativar sem decisao.
- Wake word: somente modelo proprio drika.onnx.
