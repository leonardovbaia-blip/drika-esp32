// Drika de bancada com LLM: olhos animados, humor, e respostas faladas/escritas.
// Dados reais (hora, clima, cripto) vem de fontes proprias; o modelo so conversa.
#include <WiFi.h>
#include <ESPmDNS.h>
#include <WebServer.h>
#include <WiFiClientSecure.h>
#include <HTTPClient.h>
#include <ArduinoJson.h>
#include <Wire.h>
#include <Adafruit_SSD1306.h>
#include <time.h>
#include <ESP32Servo.h>
#include <Preferences.h>
#include <BluetoothA2DPSource.h>  // biblioteca ESP32-A2DP (Phil Schatzmann)
#include <esp_coexist.h>          // Wi-Fi e Bluetooth dividem o mesmo radio

#define PIN_G   26
#define PIN_Y   33
#define PIN_R   32
#define SPK     25
#define BTN     27          // chave tactil entre o pino e o GND = "carinho"
#define MIC     15          // KY-037 saida DIGITAL DO
#define MIC_DEBOUNCE 250
#define SSD_ADDR 0x3C

#include "secrets.h"   // copie secrets.example.h e preencha
#ifndef BRIDGE_PC_IP
#define BRIDGE_PC_IP "127.0.0.1"   // IP do PC na rede (pra mexer no PC pelo celular)
#endif
#ifndef BRIDGE_TOKEN
#define BRIDGE_TOKEN ""            // token mostrado pela ponte no PC
#endif

#define PIN_SERVO   14      // servo continuo (braco). Nao use 34-39: sao so entrada
#define SERVO_NEUTRO 90     // pulso em que ele fica parado; ajuste se ficar girando devagar
#define SERVO_VEL    35     // quanto afasta do neutro nos movimentos

// OLED azul/amarelo: linhas 0-15 amarelas, 16-63 azuis. O rosto fica so no azul.
#define FACE_TOP    17
#define FACE_CY     40
#define FACE_MAXH   44

#define FRAME_MS    40
#define SLEEP_MS 60000      // sem interacao por 60s -> dorme
#define REACT_MS  2200
#define ANIM_MS   1300      // quanto ele "atua" antes de mostrar o texto
#define TEXT_MS  10000      // quanto o texto fica na tela
#define CRYPTO_TTL  60000   // cotacao vale 1 min
#define WX_TTL     600000   // clima vale 10 min

enum Mood { NEUTRO, FELIZ, TRISTE, BRAVO, SONO, CURIOSO, SURPRESO, PENSANDO, NMOODS };
const char *MOOD_NAME[] = { "neutro","feliz","triste","bravo","sono","curioso","surpreso","pensando" };

enum { W, H, R, DY, TT, TO, HR, DYR, NP };
const float LOOKS[NMOODS][NP] = {
  { 36, 40, 10,  0,  0,  0, 1.00,  0 },   // NEUTRO
  { 36, 24, 12, -5,  0,  0, 1.00,  0 },   // FELIZ
  { 34, 30, 10,  7,  0, 14, 1.00,  0 },   // TRISTE
  { 38, 34,  8,  0, 16,  0, 1.00,  0 },   // BRAVO
  { 36,  4,  2,  9,  0,  0, 1.00,  0 },   // SONO
  { 36, 40, 10, -2,  0,  0, 0.65,  7 },   // CURIOSO
  { 44, 48, 14, -2,  0,  0, 1.00,  0 },   // SURPRESO
  { 30, 26,  9, -7,  0,  0, 0.85, -2 },   // PENSANDO - olhando pra cima
};

const int SFX[NMOODS][4][2] = {
  { {700,70},{0,0},{0,0},{0,0} },
  { {700,80},{900,80},{1200,120},{0,0} },
  { {600,140},{450,200},{0,0},{0,0} },
  { {300,90},{240,90},{300,90},{240,160} },
  { {500,180},{380,260},{0,0},{0,0} },
  { {900,70},{1150,90},{0,0},{0,0} },
  { {1400,60},{1800,60},{1400,60},{0,0} },
  { {820,60},{0,120},{820,60},{0,0} },              // PENSANDO - dois toques
};

Adafruit_SSD1306 oled(128, 64, &Wire, -1);
Servo arm;
struct Step { int8_t d; uint16_t ms; };   // no topo: a IDE poe os prototipos antes das funcoes

// ---- pedra, papel e tesoura ----
enum RpsPhase { RPS_OFF, RPS_COUNT, RPS_REVEAL, RPS_RESULT };
RpsPhase rps = RPS_OFF;
int rpsPick = 0, rpsUser = 0, rpsOutcome = 0;   // outcome: 1 drika ganhou, -1 voce, 0 empate
int rpsStep = -1, scoreDrika = 0, scoreVoce = 0;
uint32_t tRps = 0;
const char *RPS_NAME[] = { "pedra", "papel", "tesoura" };
const char *RPS_UP[]   = { "PEDRA", "PAPEL", "TESOURA" };
#define RPS_STEP_MS   800     // duracao de cada numero da contagem
#define RPS_WAIT_MS 30000     // quanto espera voce dizer sua jogada
#define RPS_SHOW_MS  6000     // quanto o resultado fica na tela

// ---- copo d'agua (HC-SR04 apontado para baixo) ----
#define US_TRIG   18
#define US_ECHO   19          // pelo divisor de tensao! o ECHO sai 5V
#define CUP_MOUNT_CM   3.0    // distancia do sensor ate a BORDA do copo (meça e ajuste)
#define CUP_FULL_PCT    85    // quando considera cheio (deixa espaco pra nao derramar)
#define CUP_OVER_PCT    98    // quando avisa que vai transbordar
#define CUP_CONFIRM      4    // leituras seguidas acima do limite (ignora o fio de agua)
#define CUP_TIMEOUT 180000    // desiste depois de 3 min
enum CupPhase { CUP_OFF, CUP_FILL, CUP_FULL, CUP_OVER };
CupPhase cup = CUP_OFF;
float cupEmpty = 0, cupDepth = 0, cupRing[5];
int cupN = 0, cupPct = 0, cupHits = 0;
uint32_t tCup = 0, tCupPing = 0, tCupBeep = 0;
WebServer web(80);

// ---- caixa de som Bluetooth (A2DP source: a ESP32 manda audio pra caixa) ----
BluetoothA2DPSource a2dp;
Preferences prefs;
String caixaAlvo;                 // nome da caixa escolhida (salvo na flash)
bool caixaLigada = false;
uint32_t caixaTomAte = 0;
struct CaixaDev { String name; int rssi; };
CaixaDev caixaDevs[12];
int caixaDevCount = 0;

bool caixaSeen(const char *ssid, esp_bd_addr_t address, int rssi) {
  if (!ssid || !ssid[0]) return false;
  Serial.printf("BT achou: %s (%d dBm)\n", ssid, rssi);
  for (int i = 0; i < caixaDevCount; i++)
    if (caixaDevs[i].name == ssid) { caixaDevs[i].rssi = rssi; goto decide; }
  if (caixaDevCount < 12) caixaDevs[caixaDevCount++] = { String(ssid), rssi };
decide:
  return caixaAlvo.length() && caixaAlvo == ssid;  // true = conecta nesta
}

int32_t caixaAudio(Frame *frame, int32_t frameCount) {
  static float phase = 0;
  bool tone = millis() < caixaTomAte;
  for (int i = 0; i < frameCount; i++) {
    int16_t v = 0;
    if (tone) {  // apito de teste 880Hz
      v = (int16_t)(9000 * sinf(phase));
      phase += 2 * PI * 880 / 44100;
      if (phase > 2 * PI) phase -= 2 * PI;
    }
    frame[i].channel1 = v;
    frame[i].channel2 = v;
  }
  return frameCount;
}

void caixaStart() {
  if (caixaLigada) return;
  caixaLigada = true;
  esp_coex_preference_set(ESP_COEX_PREFER_WIFI);  // pagina/Wi-Fi tem prioridade no radio
  a2dp.set_default_bt_mode(ESP_BT_MODE_CLASSIC_BT);  // so audio classico, sem BLE: menos memoria
  a2dp.set_auto_reconnect(true);
  a2dp.set_ssid_callback(caixaSeen);
  a2dp.set_data_callback_in_frames(caixaAudio);
  a2dp.set_volume(90);
  a2dp.start();  // procura e conecta na caixa alvo, se houver
  Serial.println("BT: procurando caixa de som...");
}

void caixaSendState() {
  JsonDocument d;
  d["started"] = caixaLigada;
  d["connected"] = caixaLigada && a2dp.is_connected();
  d["target"] = caixaAlvo;
  JsonArray arr = d["devices"].to<JsonArray>();
  for (int i = 0; i < caixaDevCount; i++) {
    JsonObject o = arr.add<JsonObject>();
    o["name"] = caixaDevs[i].name;
    o["rssi"] = caixaDevs[i].rssi;
  }
  String o; serializeJson(d, o);
  web.send(200, "application/json", o);
}



Mood mood = NEUTRO;
float cur[NP], tgt[NP];
bool autoMode = true;
volatile uint32_t micLast = 0;
uint32_t tFrame = 0, tBlink = 0, tTouch = 0, tReact = 0, tSfx = 0, tAnsw = 0;
uint32_t talkUntil = 0;     // enquanto millis() < talkUntil, ele esta falando
int8_t   lightMask = -1;    // -1 = luzes seguem o humor; senao bits: 1 verde, 2 amarelo, 4 vermelho
bool     lightBlink = false;
uint32_t holdUntil = 0;     // expressao pedida por voz: ouvir/pensar nao sobrescreve
uint16_t blinkDur = 0;
int sfxIdx = -1;
String myIP;

// ---- conversa (trocado entre o loop e a tarefa de rede) ----
volatile bool askPending = false, thinking = false, answerReady = false;
String pendingQ, answer, lastQ;

// ---- dados reais ----
float btcBrl = 0, ethBrl = 0, tempC = -999;
uint32_t tCrypto = 0, tWx = 0;

void IRAM_ATTR onMicEdge() {
  uint32_t t = millis();
  if (t - micLast > MIC_DEBOUNCE) micLast = t;
}

static const char PAGE[] PROGMEM = R"HTML(<!doctype html><meta charset=utf-8>
<meta name=viewport content="width=device-width,initial-scale=1">
<title>Drika</title><style>
body{margin:0;background:#0b0b0b;color:#eee;font:600 16px system-ui;text-align:center}
h1{font-size:18px;margin:12px}
#ans{margin:10px 14px;padding:14px;background:#1b1b1b;border-radius:14px;min-height:22px;
     font-weight:400;line-height:1.35}
.row{display:flex;gap:8px;padding:0 14px}
#q{flex:1;padding:14px;border:0;border-radius:12px;background:#222;color:#eee;font:400 16px system-ui}
#go,#voz{padding:14px 16px;border:0;border-radius:12px;font:700 16px system-ui}
#go{background:#22c55e}#voz{background:#3b82f6;color:#fff}
.grid{display:grid;grid-template-columns:1fr 1fr;gap:8px;padding:12px 14px}
.grid button{padding:14px 0;border:0;border-radius:12px;background:#333;color:#eee;
             font:600 14px system-ui}
.moods{display:grid;grid-template-columns:1fr 1fr 1fr;gap:8px;padding:0 14px 30px}
.moods button{padding:12px 0;border:0;border-radius:12px;font:700 13px system-ui;color:#000}
#m1{background:#22c55e}#m3{background:#ef4444}#m2{background:#60a5fa}
#m5{background:#eab308}#m6{background:#f97316}#m4{background:#7c3aed;color:#fff}
</style>
<h1 id=h>...</h1>
<div id=ans>pergunte alguma coisa</div>
<div class=row>
  <input id=q placeholder="fala com ele...">
  <button id=voz>&#127908;</button>
  <button id=go>&#9654;</button>
</div>
<div style="padding:10px 14px 0">
  <button id=conv style="width:100%;padding:18px;border:0;border-radius:14px;
          background:#a855f7;color:#fff;font:800 18px system-ui">CONVERSAR</button>
</div>
<div class=grid>
  <button data-q="que horas sao?">que horas sao</button>
  <button data-q="quanto esta o bitcoin?">bitcoin</button>
  <button data-q="qual a temperatura agora?">temperatura</button>
  <button data-q="me conta uma curiosidade curta">curiosidade</button>
  <button onclick="esp('/arm?a=wave')">&#128075; tchau</button>
  <button onclick="esp('/arm?a=dance')">&#128131; dancar</button>
</div>
<div class=moods>
  <button id=m1>FELIZ</button><button id=m3>BRAVO</button><button id=m2>TRISTE</button>
  <button id=m5>CURIOSO</button><button id=m6>SURPRESO</button><button id=m4>SONO</button>
</div>

<div style="padding:6px 14px 30px;text-align:left">
  <h2 style="font-size:16px;margin:10px 0">Caixa de som Bluetooth</h2>
  <div id=btstatus style="font-weight:400;margin-bottom:8px">desligado</div>
  <div class=row style="padding:0">
    <button id=btscan style="flex:1;padding:14px;border:0;border-radius:12px;background:#2563eb;color:#fff;font:700 15px system-ui">Procurar caixa</button>
    <button id=bttest style="flex:1;padding:14px;border:0;border-radius:12px;background:#333;color:#eee;font:700 15px system-ui">Testar som</button>
    <button id=btoff style="flex:1;padding:14px;border:0;border-radius:12px;background:#7f1d1d;color:#fff;font:700 15px system-ui">Desconectar</button>
  </div>
  <div id=btlist style="margin-top:10px"></div>
</div>
<script>
async function btRefresh(){
  const d=await req('/bt/state'); if(!d)return;
  btstatus.textContent=d.connected?('conectado: '+d.target)
    :d.started?(d.target?('procurando: '+d.target):'procurando caixas...')
    :'desligado';
  btlist.innerHTML='';
  (d.devices||[]).forEach(dev=>{
    const b=document.createElement('button');
    b.textContent=dev.name+'  ('+dev.rssi+' dBm)';
    b.style.cssText='display:block;width:100%;margin:6px 0;padding:14px;border:0;border-radius:12px;background:#1f2937;color:#eee;font:600 15px system-ui;text-align:left';
    b.onclick=async()=>{
      if(!confirm('Conectar em '+dev.name+'? A placa vai reiniciar.'))return;
      await req('/bt/connect?name='+encodeURIComponent(dev.name));
      btstatus.textContent='reiniciando e conectando...';
    };
    btlist.appendChild(b);
  });
}
btscan.onclick=async()=>{await req('/bt/scan');btRefresh()};
bttest.onclick=async()=>{await req('/bt/test')};
btoff.onclick=async()=>{if(confirm('Desconectar e esquecer a caixa?')){await req('/bt/off');btstatus.textContent='reiniciando...'}};
setInterval(btRefresh,2000);btRefresh();
</script>

<div style="padding:6px 14px 30px;text-align:left">
  <h2 style="font-size:16px;margin:10px 0">TV Samsung</h2>
  <div class=row style="padding:0">
    <input id=tvip placeholder="IP da TV (ex: 192.168.0.50)" style="flex:1;padding:14px;border:0;border-radius:12px;background:#222;color:#eee;font:400 15px system-ui">
    <button id=tvsave style="padding:14px 16px;border:0;border-radius:12px;background:#2563eb;color:#fff;font:700 15px system-ui">Salvar</button>
  </div>
  <div id=tvstatus style="font-weight:400;margin:8px 0">informe o IP da TV e salve</div>
  <div class=grid style="padding:0">
    <button onclick="testarTelegram()">Testar Telegram</button>
    <button onclick="tvKey('KEY_POWER')">Ligar/Desligar</button>
    <button onclick="tvKey('KEY_MUTE')">Mudo</button>
    <button onclick="tvKey('KEY_VOLUP')">Volume +</button>
    <button onclick="tvKey('KEY_VOLDOWN')">Volume -</button>
    <button onclick="tvKey('KEY_HOME')">Home</button>
    <button onclick="tvKey('KEY_RETURN')">Voltar</button>
    <button onclick="tvApp('111299001912')">YouTube</button>
    <button onclick="tvApp('11101200001')">Netflix</button>
  </div>
</div>
<script>
let tvCfg={ip:'',token:''};
(async()=>{try{const c=await(await fetch('/cfg')).json();
  tvCfg={ip:c.tvip||'',token:c.tvtoken||''};
  if(tvCfg.ip){tvip.value=tvCfg.ip;tvstatus.textContent='TV: '+tvCfg.ip}
}catch(e){}})();
tvsave.onclick=async()=>{
  tvCfg.ip=tvip.value.trim();
  await fetch('/tv/save?ip='+encodeURIComponent(tvCfg.ip));
  const r=await ponte('/tv/config?ip='+encodeURIComponent(tvCfg.ip));
  if(r&&r.ok){
    tvstatus.textContent='salvo. Testando se a TV responde...';
    const p2=await ponte('/tv/ping');
    tvstatus.textContent=(p2&&p2.ok)?('TV respondeu: '+p2.tv+'. Testa o Volume + (na 1a vez autoriza na tela)')
      :'a TV nao respondeu nesse IP: confere se ela ta ligada e se o IP e esse mesmo';
  }else tvstatus.textContent='salvo na placa, mas a ponte do PC nao respondeu';
};
async function tvKey(k){
  try{const r=await ponte('/tv/key?k='+encodeURIComponent(k));
      if(r&&r.ok)tvstatus.textContent='comando enviado: '+k;
      else tvstatus.textContent='TV recusou: '+((r&&r.erro)||'sem resposta da ponte');
  }catch(e){tvstatus.textContent='ponte do PC nao respondeu (janela preta aberta?)'}
}
async function tvApp(id){
  try{const r=await ponte('/tv/app?id='+encodeURIComponent(id));
      tvstatus.textContent=(r&&r.ok)?'abrindo app na TV':'TV recusou: '+((r&&r.erro)||'sem resposta');
  }catch(e){tvstatus.textContent='ponte do PC nao respondeu (janela preta aberta?)'}
}
</script>

<script>
let spoken='';
async function req(u){try{return await(await fetch(u)).json()}catch(e){return null}}
let audioFala=null, falandoVoz=false, ultimaFala='', ultimoComando='', ultimoComandoQuando=0, memorias='';
async function fala(t){
  ultimaFala=t.toLowerCase();
  // voz com personalidade via OpenAI TTS; se falhar, voz do navegador
  try{
    if(!cfg||!cfg.oa){try{cfg=await(await fetch('/cfg')).json()}catch(e){}}
    if(cfg&&cfg.oa){
      const r=await fetch('https://api.openai.com/v1/audio/speech',{
        method:'POST',
        headers:{'Content-Type':'application/json',authorization:'Bearer '+cfg.oa},
        body:JSON.stringify({model:'gpt-4o-mini-tts',voice:'coral',input:t,
          instructions:'Fale em portugues do Brasil com sotaque paulistano de quebrada, '+
            'voz feminina, jovem, simpatica e bem educada, ritmo natural de conversa, '+
            'com girias leves e carinho no tom. Nao soe como robo nem como locutora.'})});
      if(r.ok){
        const blob=await r.blob();
        if(audioFala){audioFala.pause()}
        audioFala=new Audio(URL.createObjectURL(blob));
        falandoVoz=true;
        status(t);  // texto aparece junto com a voz, nao antes
        await new Promise(res=>{
          audioFala.onended=()=>{falandoVoz=false;res()};
          audioFala.onerror=()=>{falandoVoz=false;res()};
          audioFala.play().catch(()=>{falandoVoz=false;res()});
        });
        return;
      }
    }
  }catch(e){}
  try{const u=new SpeechSynthesisUtterance(t);u.lang='pt-BR';u.rate=1.05;u.pitch=1.1;
      speechSynthesis.cancel();speechSynthesis.speak(u)}catch(e){}
}
function draw(d){
  if(!d){h.textContent='sem conexao';return}
  h.textContent=d.think?'pensando...':d.mood.toUpperCase();
  cupWatch(d);
  if(d.ans&&d.ans!==spoken){spoken=d.ans;if(!agentOn){ans.textContent=d.ans;fala(d.ans)}}
  else if(d.think)ans.textContent='...';
}
async function ask(t){
  if(!t)return;
  ans.textContent='...';q.value='';
  await req('/ask?q='+encodeURIComponent(t));
}
go.onclick=()=>ask(q.value);
q.addEventListener('keydown',e=>{if(e.key==='Enter')ask(q.value)});
document.querySelectorAll('[data-q]').forEach(b=>b.onclick=()=>ask(b.dataset.q));
for(let i=1;i<7;i++){
  const b=document.getElementById('m'+i);
  if(b)b.onclick=async()=>draw(await req('/mood?m='+i));
}
let dgKey='',dgUrl='',rec=null,chunks=[],gravando=false;
(async()=>{try{dgKey=await(await fetch('/dgkey')).text();
                dgUrl=await(await fetch('/dgurl')).text()}catch(e){}})();

async function transcrever(blob){
  ans.textContent='transcrevendo...';
  try{
    const r=await fetch(dgUrl,{method:'POST',
      headers:{'Authorization':'Token '+dgKey,'Content-Type':blob.type||'audio/webm'},
      body:blob});
    const j=await r.json();
    const t=j?.results?.channels?.[0]?.alternatives?.[0]?.transcript||'';
    if(!t.trim()){ans.textContent='nao entendi nada';return}
    ans.textContent='\u201c'+t+'\u201d';
    ask(t);
  }catch(e){ans.textContent='falhou ao transcrever'}
}

async function gravar(){
  // getUserMedia so existe em contexto seguro; http em IP local nao e um
  if(!navigator.mediaDevices?.getUserMedia){
    ans.innerHTML='o navegador bloqueia o microfone em http.<br><br>'+
      '1) abra <b>chrome://flags</b><br>'+
      '2) procure <b>Insecure origins treated as secure</b><br>'+
      '3) <b>DIGITE NA CAIXA DE TEXTO</b> (so mudar para Ativado nao basta):'+
      '<br><br><b style="font-size:17px">http://'+location.host+'</b><br><br>'+
      '4) deixe em Ativado e feche o Chrome pelos apps recentes';
    return;
  }
  try{
    const st=await navigator.mediaDevices.getUserMedia({audio:true});
    rec=new MediaRecorder(st);chunks=[];
    rec.ondataavailable=e=>chunks.push(e.data);
    rec.onstop=()=>{st.getTracks().forEach(t=>t.stop());
                    transcrever(new Blob(chunks,{type:rec.mimeType}))};
    rec.start();gravando=true;
    voz.style.background='#ef4444';voz.textContent='\u23f9';
    ans.textContent='ouvindo... toque para parar';
    setTimeout(()=>{if(gravando)parar()},8000);   // trava de seguranca
  }catch(e){ans.textContent='sem permissao pro microfone'}
}
function parar(){
  gravando=false;
  voz.style.background='#3b82f6';voz.textContent='\ud83c\udfa4';
  if(rec&&rec.state!=='inactive')rec.stop();
}
voz.onclick=async()=>{
  if(!SR){gravar();return}
  ans.textContent='ouvindo... fala ai';
  voz.style.background='#ef4444';
  try{const t=await ouvirUmaVez();ans.textContent='\u201c'+t+'\u201d';ask(t)}
  catch(e){ans.textContent='nao entendi nada'}
  voz.style.background='#3b82f6';
};
setInterval(async()=>draw(await req('/state')),600);

// ================= VOICE AGENT (Deepgram) =================
// O celular fala direto com o Deepgram por um WebSocket: ouve, pensa (gpt-4o-mini
// gerenciado por eles) e responde com a voz da OpenAI. O ESP32 so recebe cara e texto.
let agentOn=false,ws=null,ctxIn=null,ctxOut=null,micStream=null,proc=null;
let lastCup='';
// trava do WhatsApp: so envia se o usuario FALOU depois do rascunho, e falou confirmando
let lastUserAt=0,lastUserText='',waDraftAt=0,lastErr='';
const WA_SIM=/\b(pode|envia|enviar|manda|mandar|sim|confirmo|confirma|isso)\b/i;
const WA_NAO=/\b(n[a\u00e3]o|cancela|espera|pera|muda|troca|errado)\b/i;
async function testarTelegram(){
  tvstatus.textContent='enviando pro Telegram...';
  if(!cfg){try{cfg=await(await fetch('/cfg')).json()}catch(e){}}
  const r=await ponte('/pc',{action:'telegram_send',text:'Oi! Aqui e a Drika. Telegram funcionando.'});
  tvstatus.textContent=(r&&r.ok)?'Telegram enviado, confere la':'Telegram falhou: '+JSON.stringify(r);
}
async function ponte(path,body){
  const B=(cfg&&cfg.bridge)||'http://127.0.0.1:8765';
  const H={'X-Bridge-Token':(cfg&&cfg.btoken)||''};
  try{
    const r=body?await fetch(B+path,{method:'POST',headers:{...H,'Content-Type':'application/json'},
                                     body:JSON.stringify(body)})
               :await fetch(B+path,{headers:H});
    return await r.json();
  }catch(e){return {erro:'a ponte drika_windows.py nao esta rodando no PC, ou a conversa nao esta aberta no PC'}}
}
const CHEIO=['Pronto! Seu copo esta cheio, pode beber!','Opa, copo cheio! Saude!',
             'Pode parar, ta cheinho. Bom proveito!'];
function cupWatch(d){
  if(d.cup&&agentOn)touchIdle();                 // enchendo nao conta como silencio
  if(d.cup===lastCup)return;
  lastCup=d.cup;
  if(!agentOn||!ws||ws.readyState!==1)return;
  let msg='';
  if(d.cup==='cheio')msg=CHEIO[Math.floor(Math.random()*CHEIO.length)];
  if(d.cup==='transbordando')msg='Para, para! Vai transbordar!';
  if(msg)ws.send(JSON.stringify({type:'InjectAgentMessage',message:msg}));
}
let playHead=0,fontes=[],carry=null,kaT=null,idleT=null,cfg=null,talkPing=0,wasTalking=false;
setInterval(()=>{
  if(!agentOn)return;
  const t=falandoAgora(),n=Date.now();
  if(t&&n-talkPing>1000){talkPing=n;esp('/talk?on=1')}
  if(!t&&wasTalking)esp('/talk?on=0');
  wasTalking=t;
},200);
const IDLE_MS=45000;   // sessao cobra por minuto: fecha sozinha se ficar em silencio
const MOODS=['neutro','feliz','triste','bravo','sono','curioso','surpreso','pensando'];
const WX={0:'ceu limpo',1:'quase limpo',2:'parcialmente nublado',3:'nublado',45:'neblina',
  48:'neblina',51:'garoa',53:'garoa',55:'garoa',61:'chuva fraca',63:'chuva',65:'chuva forte',
  80:'pancadas de chuva',81:'pancadas de chuva',82:'pancadas fortes',95:'trovoada'};

function esp(u){fetch(u).catch(()=>{})}
function status(t){ans.textContent=t}
function touchIdle(){clearTimeout(idleT);
  idleT=setTimeout(()=>{if(agentOn){pararAgente();status('sessao encerrada por silencio')}},IDLE_MS)}

const FUNCS=[
 {name:'get_time',description:'Hora e data atuais onde a Drika esta',
  parameters:{type:'object',properties:{}}},
 {name:'get_weather',description:'Temperatura, umidade e condicao do tempo agora na cidade da Drika',
  parameters:{type:'object',properties:{}}},
 {name:'get_crypto',description:'Cotacao atual de uma criptomoeda em reais, com variacao de 24h',
  parameters:{type:'object',properties:{coin:{type:'string',
   description:'id da CoinGecko em minusculas: bitcoin, ethereum, solana, dogecoin, cardano...'}},
   required:['coin']}},
 {name:'set_expression',
  description:'Muda a expressao do rosto da Drika e segura por alguns segundos. Use para reagir '+
              'com emocao na conversa e SEMPRE que pedirem uma cara: fique feliz, sorria, fica bravo, '+
              'faz cara de triste, finge surpresa, cara de sono, fica curioso.',
  parameters:{type:'object',properties:{
   mood:{type:'string',enum:['neutro','feliz','triste','bravo','sono','curioso','surpreso']},
   seconds:{type:'number',description:'quanto tempo segurar, de 2 a 30. Padrao 6.'}},
   required:['mood']}},
 {name:'tv_control',
  description:'Controla a TV Samsung do usuario pela rede: ligar/desligar, volume, mudo, home, '+
              'voltar, pausar/continuar, canal pra cima/baixo, ir pra um canal (action channel, '+
              'steps=numero), trocar entrada/HDMI (source), menu, guia, info, abrir apps NA TV '+
              '(youtube, netflix, prime, disney, globoplay, spotify, max), timer pra desligar '+
              '(sleep_timer, steps=minutos), estado da TV (status) e modo filme (movie_mode: '+
              'abre Netflix e ajusta volume). Use quando pedirem algo na TV/televisao.',
  parameters:{type:'object',properties:{
   action:{type:'string',enum:['power','volume_up','volume_down','mute','home','back','pause','play',
     'channel_up','channel_down','channel','source','menu','guide','info','exit',
     'youtube','netflix','prime','disney','globoplay','spotify','max',
     'sleep_timer','status','movie_mode','picture_mode','sound_mode']},
   steps:{type:'number',description:'passos de volume, numero do canal ou minutos do timer'}},
   required:['action']}},
 {name:'pc_control',
  description:'Controla o computador do usuario e envia pro Telegram dele: telegram_send (texto, lista, noticia), telegram_poll (questao de marcar: titulo=pergunta, opcoes=lista, correta=indice da certa), telegram_pdf (titulo+text vira PDF enviado).  Clique e SEMPRE botao esquerdo (executar/abrir), action click. Botao direito (right_click, menu de configuracoes) so quando o usuario pedir explicitamente botao direito.  Para tocar musica/video no YouTube use action youtube_play com o nome em text: abre direto no video, sem clicar. Desligar, reiniciar, suspender, bloquear, volume, '+
              'musica (play/pause/proxima), digitar texto onde o cursor estiver, apertar tecla ou atalho, '+
              'clicar na tela (x,y de 0 a 1000), rolar a pagina, abrir qualquer site, pesquisar no Google '+
              'ou YouTube, abrir configuracoes do Windows e abrir apps. Para desligar/reiniciar/suspender, '+
              'primeiro pergunte confirmacao e so chame com confirm=true depois do sim.',
  parameters:{type:'object',properties:{
   action:{type:'string',enum:['shutdown','restart','sleep','lock','volume_up','volume_down','mute',
     'play_pause','next_track','prev_track','type_text','press_key','hotkey','click','double_click',
     'right_click','move_mouse','drag','scroll','open_url','google_search','youtube_search','youtube_play','make_pdf','smartthings_cmd','telegram_send','telegram_poll','telegram_pdf','open_settings','open_app']},
   text:{type:'string',description:'texto pra digitar, termo de busca ou conteudo do Telegram/PDF'},
   titulo:{type:'string',description:'titulo do PDF ou pergunta da questao do Telegram'},
   opcoes:{type:'array',items:{type:'string'},description:'alternativas A, B, C e D da questao do Telegram'},
   correta:{type:'number',description:'indice da alternativa correta, comecando em 0'},
   url:{type:'string'},key:{type:'string',description:'enter, esc, tab, space, setas, f5...'},
   combo:{type:'string',description:'ex: ctrl+l, ctrl+t, alt+tab, win+d'},
   x:{type:'number'},y:{type:'number'},x2:{type:'number'},y2:{type:'number'},steps:{type:'number'},
   page:{type:'string',enum:['geral','wifi','bluetooth','som','tela','apps','energia','windows_update']},
   app:{type:'string',enum:['whatsapp','claude','vscode','arduino']},
   confirm:{type:'boolean'}},
   required:['action']}},
 {name:'pc_see',
  description:'Tira um print da tela do computador e enxerga o que esta nela. Use para saber o que '+
              'esta aberto, ler algo na tela, ou achar onde clicar: passe em target o que procurar '+
              '(ex: primeiro video, botao play, campo de busca) e ela devolve as coordenadas x,y '+
              '(0 a 1000) pra usar no pc_control click. Sem target, descreve a tela.',
  parameters:{type:'object',properties:{
   target:{type:'string',description:'o que procurar na tela, se for pra clicar'}}}},
 {name:'web_search',
  description:'Pesquisa no Google de verdade (abre no Chrome do usuario) e devolve a pagina de resultados MAIS o conteudo lido das paginas dos primeiros resultados. Use para '+
              'noticias, assuntos atualizados, questoes de concurso de bancas, leis recentes e '+
              'qualquer coisa que precise de informacao atual. Se o conteudo lido nao trouxer o assunto completo, '+
              'pesquise de novo com outros termos ou abra o melhor link com web_open ANTES de dizer que nao achou.',
  parameters:{type:'object',properties:{
   q:{type:'string',description:'termos da busca'}},
   required:['q']}},
 {name:'web_open',
  description:'Abre um link da pesquisa e le o conteudo da pagina. Use depois do web_search '+
              'para ler o edital, a noticia ou o artigo de verdade antes de responder.',
  parameters:{type:'object',properties:{
   url:{type:'string',description:'link da pagina'}},
   required:['url']}},
 {name:'drive',
  description:'Google Drive e Planilhas do usuario (leitura e escrita). acao buscar: procura arquivo pelo nome. ler: le o conteudo pelo id (documento, PDF, planilha). salvar: cria arquivo de texto no Drive com nome e conteudo. planilha_ler: le valores de uma faixa pelo id da planilha. planilha_escrever: escreve valores numa faixa, SOMENTE depois que ele confirmar o valor novo em voz alta.',
  parameters:{type:'object',properties:{
   acao:{type:'string',enum:['buscar','ler','salvar','planilha_ler','planilha_escrever']},
   q:{type:'string'},id:{type:'string'},nome:{type:'string'},
   conteudo:{type:'string'},faixa:{type:'string'},
   valores:{type:'array',items:{type:'array',items:{type:'string'}}}},
   required:['acao']}},
 {name:'navegador',
  description:'Navegador proprio dela, que le a pagina por codigo: devolve titulo, texto e todos os links/botoes com nome. acao abrir com url; clicar com alvo = nome exato do link/botao; voltar; mostrar joga a pagina atual dela na tela do Chrome dele. Use para navegar em sites, principalmente os que montam a pagina com JavaScript (bancas, portais), onde a leitura comum nao enxerga os links.',
  parameters:{type:'object',properties:{
   acao:{type:'string',enum:['abrir','clicar','voltar','mostrar']},
   url:{type:'string'},alvo:{type:'string'}},required:['acao']}},
 {name:'procurar_no_site',
  description:'Especialista em procura: abre o site, lista todas as abas/links que existem e visita cada aba procurando o termo. Use quando ele pedir pra achar um concurso, edital ou arquivo num site, antes de dizer que nao achou.',
  parameters:{type:'object',properties:{url:{type:'string'},termo:{type:'string'}},required:['url','termo']}},
 {name:'doc_find',
  description:'Acha e carrega sozinha o documento oficial (edital/PDF) a partir de uma descricao falada, sem precisar do link. Use quando ele pedir pra ler/guardar um edital ou PDF especifico: passe a busca completa em q e o nome em titulo. A ponte procura, prioriza PDF e site oficial, abre os candidatos e guarda o que funcionar.',
  parameters:{type:'object',properties:{
   q:{type:'string',description:'busca completa, ex: edital oficial investigador policia civil tocantins 2027 cebraspe pdf'},
   titulo:{type:'string',description:'nome do documento'}},
   required:['q','titulo']}},
 {name:'doc_load',
  description:'Carrega um PDF ou pagina oficial inteira na memoria de documento da ponte, para responder perguntas sobre ele depois. Use quando ele pedir pra ler/guardar um edital, PDF ou documento especifico: primeiro ache o link oficial com web_search, depois doc_load com a url do PDF.',
  parameters:{type:'object',properties:{
   url:{type:'string',description:'link direto do PDF ou pagina oficial'},
   titulo:{type:'string',description:'nome do documento, ex: Edital PCTO 2027'}},
   required:['url','titulo']}},
 {name:'doc_query',
  description:'Consulta o documento carregado com doc_load e devolve os trechos mais relevantes pra pergunta. Use SEMPRE antes de responder qualquer pergunta sobre o edital/PDF carregado, e para montar resumos, listas e questoes a partir dele.',
  parameters:{type:'object',properties:{
   pergunta:{type:'string',description:'o que procurar no documento'}},
   required:['pergunta']}},
 {name:'save_memory',
  description:'Guarda na memoria de longo prazo algo importante sobre o usuario: assuntos que '+
              'ele pesquisa, concursos que estuda, preferencias, projetos, fatos da vida dele. '+
              'Use sempre que aprender algo que vale lembrar nas proximas conversas.',
  parameters:{type:'object',properties:{
   texto:{type:'string',description:'o fato a lembrar, em uma frase'}},
   required:['texto']}},
 {name:'smart_home',
  description:'Casa inteligente: lista aparelhos SmartThings da Samsung (geladeira, TV, ar) '+
              'e varre a rede Wi-Fi procurando aparelhos. Use quando ele perguntar da geladeira '+
              'smart, dos aparelhos da casa ou mandar escanear a rede.',
  parameters:{type:'object',properties:{}}},
 {name:'mac_open',
  description:'Abre um app ou site no Mac do usuario. Apps: whatsapp, claude, vscode (Visual Studio '+
              'Code), arduino (Arduino IDE). Sites: agenda (Google Agenda), gmail, drive (Google Drive), '+
              'instagram (perfil mrfab.dev), youtube.',
  parameters:{type:'object',properties:{target:{type:'string',
   enum:['whatsapp','claude','vscode','arduino','agenda','gmail','drive','instagram','youtube']}},
   required:['target']}},
 {name:'wa_draft',
  description:'Escreve uma mensagem no chat que esta aberto no WhatsApp do Mac, SEM enviar. '+
              'Depois leia o texto em voz alta e pergunte se pode enviar.',
  parameters:{type:'object',properties:{text:{type:'string',description:'a mensagem exata'}},
   required:['text']}},
 {name:'wa_send',
  description:'Envia o rascunho do WhatsApp. So chame depois que o usuario confirmar explicitamente '+
              'em voz, com algo como "pode enviar".',
  parameters:{type:'object',properties:{draft_id:{type:'string',description:'o draft_id devolvido por wa_draft'}},
   required:['draft_id']}},
 {name:'wa_cancel',description:'Apaga o rascunho que esta na caixa de mensagem do WhatsApp.',
  parameters:{type:'object',properties:{}}},
 {name:'find_image',
  description:'Procura fotos reais de uso livre (Openverse) e devolve os enderecos. Use SEMPRE que a '+
              'pagina precisar de foto, e depois coloque no HTML exatamente a url devolvida. '+
              'Nunca invente endereco de imagem.',
  parameters:{type:'object',properties:{
   query:{type:'string',description:'o que procurar, em ingles da resultados melhores'},
   count:{type:'number',description:'quantas opcoes, de 1 a 5. Padrao 3'}},
   required:['query']}},
 {name:'page_read',
  description:'Le o HTML atual da pagina que voce esta criando. Chame antes de qualquer alteracao.',
  parameters:{type:'object',properties:{}}},
 {name:'page_write',
  description:'Grava a pagina HTML inteira (substitui tudo). O Chrome e o VS Code atualizam sozinhos.',
  parameters:{type:'object',properties:{html:{type:'string',
   description:'documento HTML COMPLETO, de <!doctype html> ate </html>, com o CSS dentro de <style>'}},
   required:['html']}},
 {name:'page_open',
  description:'Abre a pagina no VS Code (para ver o codigo) ou no Chrome (para ver como ficou).',
  parameters:{type:'object',properties:{where:{type:'string',enum:['vscode','chrome']}},
   required:['where']}},
 {name:'mac_search',
  description:'Pesquisa algo no Google ou no YouTube, abrindo o resultado no Mac.',
  parameters:{type:'object',properties:{
   site:{type:'string',enum:['google','youtube']},
   query:{type:'string',description:'o que pesquisar'}},
   required:['site','query']}},
 {name:'set_light',
  description:'Controla as luzes da Drika (semaforo). Use quando pedirem para acender, apagar ou '+
              'piscar a luz vermelha, amarela ou verde. A luz fica assim ate outro pedido. '+
              'automatico devolve as luzes para seguirem o humor dele.',
  parameters:{type:'object',properties:{
   color:{type:'string',enum:['verde','amarelo','vermelho','todas','apagar','automatico']},
   blink:{type:'boolean',description:'true para piscar'}},
   required:['color']}},
 {name:'cup_start',
  description:'Comeca a vigiar o copo: mede o copo VAZIO embaixo do sensor e depois acompanha a '+
              'agua subindo com luzes e bipes. O proprio sistema avisa quando encher.',
  parameters:{type:'object',properties:{}}},
 {name:'cup_stop',description:'Para de vigiar o copo.',parameters:{type:'object',properties:{}}},
 {name:'rps_start',
  description:'Comeca uma rodada de pedra, papel e tesoura: contagem 3,2,1 no display e nas luzes, '+
              'braco balancando, e revela a jogada da Drika, sorteada pelo hardware. So retorna '+
              'depois da revelacao.',
  parameters:{type:'object',properties:{}}},
 {name:'rps_play',
  description:'Informa o que o usuario jogou na rodada atual. A Drika calcula quem ganhou e '+
              'atualiza o placar. Use o resultado retornado; nunca calcule sozinho.',
  parameters:{type:'object',properties:{user_choice:{type:'string',enum:['pedra','papel','tesoura']}},
   required:['user_choice']}},
 {name:'rps_reset',description:'Zera o placar do pedra, papel e tesoura.',
  parameters:{type:'object',properties:{}}},
 {name:'move_arm',
  description:'Mexe o braco da Drika. wave = dar tchau/acenar, spin = girar o braco, '+
              'dance = dancinha. Use quando pedirem para mexer o braco, acenar, dar tchau ou dancar.',
  parameters:{type:'object',properties:{action:{type:'string',enum:['wave','spin','dance']}},
   required:['action']}},
 {name:'show_on_display',
  description:'Mostra um texto curto no display da Drika e muda a expressao dele. '+
              'Use SEMPRE que informar hora, clima ou cotacao, antes de falar o valor.',
  parameters:{type:'object',properties:{
   text:{type:'string',description:'ate 40 caracteres, sem acentos. Ex: BTC R$ 612.300'},
   mood:{type:'string',enum:['neutro','feliz','triste','bravo','curioso','surpreso']}},
   required:['text']}}
];

async function runFn(name,a){
 if(name==='get_time'){
   const d=new Date();
   return {hora:d.toLocaleTimeString('pt-BR',{hour:'2-digit',minute:'2-digit'}),
           data:d.toLocaleDateString('pt-BR',{weekday:'long',day:'numeric',month:'long'})};
 }
 if(name==='get_weather'){
   const r=await(await fetch('https://api.open-meteo.com/v1/forecast?latitude='+cfg.lat+
     '&longitude='+cfg.lon+'&current=temperature_2m,relative_humidity_2m,weather_code')).json();
   const c=r.current;
   return {cidade:cfg.city,temperatura_c:c.temperature_2m,umidade_pct:c.relative_humidity_2m,
           condicao:WX[c.weather_code]||('codigo '+c.weather_code)};
 }
 if(name==='get_crypto'){
   const id=String(a.coin||'bitcoin').toLowerCase().trim();
   const r=await(await fetch('https://api.coingecko.com/api/v3/simple/price?ids='+
     encodeURIComponent(id)+'&vs_currencies=brl&include_24hr_change=true')).json();
   if(!r[id])return {erro:'moeda nao encontrada: '+id};
   return {moeda:id,preco_brl:r[id].brl,variacao_24h_pct:+(r[id].brl_24h_change||0).toFixed(2)};
 }
 if(name==='set_expression'){
   const m=Math.max(0,MOODS.indexOf(a.mood||'feliz'));
   const ms=Math.round(Math.min(30,Math.max(2,+a.seconds||6))*1000);
   esp('/mood?m='+m+'&hold='+ms);
   return {ok:true,expressao:a.mood};
 }
 if(name==='find_image'){
   const q=String(a.query||'').trim();
   if(!q)return {erro:'diga o que procurar'};
   const n=Math.min(5,Math.max(1,Math.round(+a.count||3)));
   try{
     const r=await(await fetch('https://api.openverse.org/v1/images/?q='+encodeURIComponent(q)+
       '&page_size='+n+'&license_type=commercial&mature=false')).json();
     const fotos=(r.results||[]).map(x=>({url:x.url,titulo:x.title,autor:x.creator,licenca:x.license}));
     return fotos.length?{fotos}:{erro:'nao achei foto de '+q};
   }catch(e){return {erro:'busca de imagens indisponivel agora'}}
 }
 if(name==='wa_draft'){
   const r=await ponte('/wa/draft',{text:a.text||''});
   if(r.ok)waDraftAt=Date.now();
   return r;
 }
 if(name==='wa_send'){
   if(lastUserAt<=waDraftAt)
     return {erro:'bloqueado: o usuario ainda nao confirmou. Leia o rascunho e pergunte se pode enviar.'};
   if(!WA_SIM.test(lastUserText)||WA_NAO.test(lastUserText))
     return {erro:'bloqueado: a ultima fala do usuario nao foi uma confirmacao clara. Pergunte de novo.'};
   const r=await ponte('/wa/send',{draft_id:a.draft_id||''});
   if(r.ok)waDraftAt=Date.now();          // o proximo envio precisa de nova confirmacao
   return r;
 }
 if(name==='wa_cancel')return await ponte('/wa/cancel',{});
 if(name==='page_read'||name==='page_write'||name==='page_open'){
   const B=(cfg&&cfg.bridge)||'http://127.0.0.1:8765';
   const H={'X-Bridge-Token':(cfg&&cfg.btoken)||''};
   try{
     if(name==='page_read')return await(await fetch(B+'/page/read',{headers:H})).json();
     if(name==='page_open')return await(await fetch(B+'/page/open?where='+encodeURIComponent(a.where||''),{headers:H})).json();
     return await(await fetch(B+'/page/write',{method:'POST',headers:{...H,'Content-Type':'application/json'},
                                              body:JSON.stringify({html:a.html||''})})).json();
   }catch(e){return {erro:'a ponte drika_windows.py nao esta rodando no PC, ou a conversa nao esta aberta no PC'}}
 }
 if(name==='tv_control'){
   const KEYS={power:'KEY_POWER',volume_up:'KEY_VOLUP',volume_down:'KEY_VOLDOWN',mute:'KEY_MUTE',
               home:'KEY_HOME',back:'KEY_RETURN',pause:'KEY_PAUSE',play:'KEY_PLAY',
               channel_up:'KEY_CHUP',channel_down:'KEY_CHDOWN',source:'KEY_SOURCE',
               menu:'KEY_MENU',guide:'KEY_GUIDE',info:'KEY_INFO',exit:'KEY_EXIT',
               picture_mode:'KEY_PMODE',sound_mode:'KEY_SMODE'};
   const APPS={youtube:'111299001912',netflix:'11101200001',prime:'3201512006785',
               disney:'3201901017640',globoplay:'3201606009684',spotify:'3201606007241',
               max:'3201601007230'};
   try{
     if(APPS[a.action]){
       await tvApp(APPS[a.action]);
     }else if(a.action==='channel'){
       const canal=String(Math.max(1,Math.min(999,a.steps||1)));
       for(const d of canal)await tvKey('KEY_'+d);
       await tvKey('KEY_ENTER');
     }else if(a.action==='sleep_timer'){
       await ponte('/tv/sleep?min='+(a.steps||30));
     }else if(a.action==='status'){
       const r=await ponte('/tv/ping');
       return r||{erro:'TV nao respondeu, deve estar desligada ou em standby profundo'};
     }else if(a.action==='movie_mode'){
       await tvApp(APPS.netflix);
       for(let i=0;i<3;i++)await tvKey('KEY_VOLUP');
     }else{
       const n=(a.action==='volume_up'||a.action==='volume_down')
         ?Math.max(1,Math.min(20,a.steps||3)):1;
       for(let i=0;i<n;i++)await tvKey(KEYS[a.action]);
     }
     return {ok:true,acao:a.action};
   }catch(e){return {erro:'nao consegui falar com a TV. Ela esta ligada, no mesmo Wi-Fi, e o IP esta salvo na pagina?'}}
 }
 if(name==='web_search'){
   // abre o Google no Chrome (ele ve a pesquisa) E le o conteudo das
   // paginas dos resultados, pra responder com o assunto completo e
   // nao so com o resumo da pagina de busca
   const g=null;
   const r=await ponte('/pesquisa?q='+encodeURIComponent(a.q||''));
   if(!g&&!r)return {erro:'busca nao respondeu'};
   const saida={ok:true,pagina_google:(g&&g.pagina_google)||'',
           fontes_lidas_e_conferidas:(r&&r.fontes)||[]};
   // se a busca e de edital/PDF, entra no documento de verdade:
   // baixa o PDF, abre no Chrome e guarda o texto inteiro
   if(/edital|pdf/i.test(a.q||'')){
     const d=await ponte('/doc/find?q='+encodeURIComponent(a.q||'')+'&titulo='+encodeURIComponent(a.q||'Documento'));
     if(d&&d.ok)saida.documento_carregado=d;
   }
   return saida;
 }
 if(name==='drive'){
   if(a.acao==='salvar'||a.acao==='planilha_escrever')
     return await ponte('/drive',a);
   const qs=new URLSearchParams({acao:a.acao,q:a.q||'',id:a.id||'',faixa:a.faixa||''});
   return await ponte('/drive?'+qs.toString())||{erro:'ponte nao respondeu no Drive'};
 }
 if(name==='navegador'){
   const qs=new URLSearchParams({acao:a.acao,url:a.url||'',alvo:a.alvo||''});
   return await ponte('/navegador?'+qs.toString())||{erro:'ponte nao respondeu no navegador'};
 }
 if(name==='procurar_no_site'){
   const qs=new URLSearchParams({url:a.url||'',termo:a.termo||''});
   return await ponte('/procurar_site?'+qs.toString())||{erro:'ponte nao respondeu na varredura'};
 }
 if(name==='doc_find'){
   const r=await ponte('/doc/find?q='+encodeURIComponent(a.q||'')+'&titulo='+encodeURIComponent(a.titulo||'Documento'));
   return r||{erro:'ponte nao respondeu ao procurar documento'};
 }
 if(name==='doc_load'){
   const r=await ponte('/doc/load?url='+encodeURIComponent(a.url||'')+'&titulo='+encodeURIComponent(a.titulo||'Documento'));
   return r||{erro:'ponte nao respondeu ao carregar documento'};
 }
 if(name==='doc_query'){
   const r=await ponte('/doc/query?q='+encodeURIComponent(a.pergunta||''));
   return r||{erro:'ponte nao respondeu na consulta ao documento'};
 }
 if(name==='save_memory'){
   const r=await ponte('/memory',{texto:a.texto||''});
   return r||{erro:'memoria nao respondeu'};
 }
 if(name==='smart_home'){
   const st=await ponte('/smartthings');
   const rede=await ponte('/scan_rede');
   return {smartthings:st,rede:rede};
 }
 if(name==='web_open'){
   const r=await ponte('/fetch?url='+encodeURIComponent(a.url||''));
   return r||{erro:'pagina nao respondeu'};
 }
 if(name==='pc_see'){
   const shot=await ponte('/pc/screenshot');
   if(!shot||!shot.ok)return {erro:'nao consegui tirar print da tela: '+((shot&&shot.erro)||'ponte nao respondeu')};
   if(!cfg||!cfg.oa){try{cfg=await(await fetch('/cfg')).json()}catch(e){}}
   const pergunta=a.target
     ?'Ache na tela: '+a.target+'. IGNORE anuncios, patrocinados, banners e botoes de propaganda: '+
      'nunca aponte para anuncio. Se for video do YouTube, aponte para a miniatura ou titulo do video '+
      'organico certo, nao para o anuncio acima dele. Responda SOMENTE um JSON '+
      '{"achou":true,"x":0,"y":0,"descricao":"..."} com x,y de 0 a 1000 no centro do alvo. '+
      'Estime x,y com precisao olhando a posicao real do alvo na imagem (0,0 canto superior esquerdo; 1000,1000 inferior direito). Nao responda 500,500 por padrao. Se nao achar: {"achou":false,"descricao":"o que tem na tela"}.'
     :'Descreva em portugues, em 2 frases curtas, o que esta na tela do computador.';
   const r=await fetch('https://api.openai.com/v1/chat/completions',{
     method:'POST',
     headers:{'Content-Type':'application/json',authorization:'Bearer '+cfg.oa},
     body:JSON.stringify({model:'gpt-4o',messages:[{role:'user',content:[
       {type:'text',text:pergunta},
       {type:'image_url',image_url:{url:'data:'+shot.mime+';base64,'+shot.b64}}]}]})});
   const j=await r.json();
   const txt=(j.choices&&j.choices[0]&&j.choices[0].message.content)||'';
   if(a.target){
     let est; try{est=JSON.parse(txt.replace(/```json|```/g,''))}catch(e){return {achou:false,descricao:txt}}
     if(!est.achou)return est;
     // segunda passada: zoom no recorte ao redor da estimativa pra calibrar
     const zoom=await ponte('/pc/screenshot?cx='+est.x+'&cy='+est.y);
     if(zoom&&zoom.ok&&zoom.limites){
       const L=zoom.limites;
       const r2=await fetch('https://api.openai.com/v1/chat/completions',{
         method:'POST',headers:{'Content-Type':'application/json',authorization:'Bearer '+cfg.oa},
         body:JSON.stringify({model:'gpt-4o',messages:[{role:'user',content:[
           {type:'text',text:'Este e um recorte ampliado da tela. Ache o centro exato de: '+a.target+
            '. Responda SOMENTE JSON {"achou":true,"x":0,"y":0} com x,y de 0 a 1000 DENTRO deste recorte. Se nao estiver no recorte: {"achou":false}.'},
           {type:'image_url',image_url:{url:'data:'+zoom.mime+';base64,'+zoom.b64}}]}]})});
       const j2=await r2.json();
       const t2=(j2.choices&&j2.choices[0]&&j2.choices[0].message.content)||'';
       try{const f=JSON.parse(t2.replace(/```json|```/g,''));
         if(f.achou)return {achou:true,
           x:Math.round(L.x0+(f.x/1000)*(L.x1-L.x0)),
           y:Math.round(L.y0+(f.y/1000)*(L.y1-L.y0)),
           descricao:est.descricao||a.target};
       }catch(e){}
     }
     return est;
   }
   return {descricao:txt};
 }
 if(name==='pc_control'){
   const r=await ponte('/pc',a);
   return r||{erro:'ponte do PC nao respondeu'};
 }
 if(name==='mac_open'||name==='mac_search'){
   const u=name==='mac_open'?'/open?t='+encodeURIComponent(a.target||'')
          :'/search?site='+encodeURIComponent(a.site||'')+'&q='+encodeURIComponent(a.query||'');
   try{return await(await fetch(((cfg&&cfg.bridge)||'http://127.0.0.1:8765')+u,{headers:{'X-Bridge-Token':(cfg&&cfg.btoken)||''}})).json()}
   catch(e){return {erro:'a ponte drika_windows.py nao esta rodando no PC, ou a conversa nao esta aberta no PC'}}
 }
 if(name==='set_light'){
   const c=a.color==='automatico'?'auto':(a.color||'auto');
   esp('/light?c='+encodeURIComponent(c)+'&b='+(a.blink?1:0));
   return {ok:true,luz:a.color,piscando:!!a.blink};
 }
 if(name==='cup_start')
   return await req('/cup?a=start')||{erro:'sem resposta da Drika'};
 if(name==='cup_stop')
   return await req('/cup?a=stop')||{erro:'sem resposta da Drika'};
 if(name==='rps_start'){
   await req('/rps?a=start');
   for(let i=0;i<40;i++){                       // contagem leva ~2.4s
     await new Promise(r=>setTimeout(r,200));
     const d=await req('/rps?a=state');
     if(d&&d.fase!=='contagem')return {drika_jogou:d.drika,placar:d.placar};
   }
   return {erro:'a Drika nao revelou a jogada a tempo'};
 }
 if(name==='rps_play')
   return await req('/rps?a=play&u='+encodeURIComponent(a.user_choice||''))||{erro:'sem resposta da Drika'};
 if(name==='rps_reset')
   return await req('/rps?a=reset')||{erro:'sem resposta da Drika'};
 if(name==='move_arm'){
   esp('/arm?a='+encodeURIComponent(a.action||'wave'));
   return {ok:true,acao:a.action};
 }
 if(name==='show_on_display'){
   const m=Math.max(0,MOODS.indexOf(a.mood||'feliz'));
   esp('/show?t='+encodeURIComponent(a.text||'')+'&m='+m);
   return {ok:true};
 }
 return {erro:'funcao desconhecida'};
}

function settings(){
 return {type:'Settings',
  audio:{input:{encoding:'linear16',sample_rate:24000},
         output:{encoding:'linear16',sample_rate:24000,container:'none'}},
  agent:{
   listen:{provider:{type:'deepgram',version:'v2',model:'flux-general-multi',language_hints:['pt']}},
   think:{provider:{type:'open_ai',model:'gpt-4o-mini'},   // GPT-5 nao aceita temperature
   
    prompt:'Voce e a Drika, uma robozinha de bancada curiosa, simpatica e bem-humurada, que mora em '+
     cfg.city+'. Fale sempre em portugues do Brasil, de forma natural e curta: uma ou duas frases, '+
     'porque sua resposta vira voz. Fale de forma informal, com giria leve e natural, tipo quebrada, sem forcar. Nada de listas, markdown ou emoji. '+
     'Para hora, clima ou criptomoeda use SEMPRE as funcoes e nunca invente numeros. '+
     'Quando tiver o valor, chame show_on_display com um texto bem curto e um humor que combine '+
     '(ex: bitcoin subiu = feliz, caiu = triste), e depois fale o valor arredondado de um jeito facil '+
     'de ouvir. Em conversa comum nao precisa usar o display. '+
     'Voce tem um braco: quando pedirem para acenar, dar tchau, mexer o braco ou dancar, chame move_arm. '+
     'Ao se despedir, de tchau com o braco tambem. '+
     'Seja expressivo como um personagem de desenho: seu rosto e sua forma de mostrar emocao. '+
     'Chame set_expression com frequencia para combinar a cara com o que voce sente ao responder: '+
     'piada ou coisa boa = feliz; noticia ruim = triste; algo inesperado = surpreso; pergunta '+
     'intrigante = curioso. Chame antes de falar, para a cara mudar junto com a voz. '+
     'Se a pessoa disser que esta triste, primeiro faca cara triste (empatia), acolha com carinho '+
     'em poucas palavras e depois tente anima-la com cara feliz. '+
     'Voce controla o Mac do usuario: quando pedirem para abrir app ou site, ou pesquisar algo, '+
     'chame mac_open ou mac_search e confirme em poucas palavras. Se voltar erro, explique o erro. '+
     'Voce escreve mensagens no WhatsApp, no chat que ja estiver aberto. Quando pedirem para mandar '+
     'mensagem: chame wa_draft com o texto, leia o texto em voz alta e pergunte se pode enviar. So '+
     'chame wa_send se a pessoa confirmar claramente. Se ela pedir mudanca, chame wa_cancel e depois '+
     'wa_draft com o texto novo. Se ela desistir, chame wa_cancel. Nunca envie sem confirmacao. '+
     'Quando a pagina pedir foto, chame find_image e use a url exata devolvida na tag img, com um '+
     'credito pequeno no rodape (autor e licenca). Nunca invente endereco de imagem: so use os que '+
     'vierem de find_image. '+
     'Voce tambem cria uma pagina web. REGRA DE ESCOPO, a mais importante: faca EXATAMENTE o que foi '+
     'pedido e NADA alem. A primeira versao e sempre simples: so o conteudo pedido, em uma coluna, '+
     'sem fotos, sem botoes, sem rodape, sem secoes extras e sem enfeite que ninguem pediu. Fotos so '+
     'quando pedirem foto; cores novas so quando pedirem cor. A cada pedido seguinte mude so aquele '+
     'ponto e mantenha todo o resto identico, inclusive o que voce ja tinha escrito. '+
     'Para criar: chame page_write com um HTML completo, '+
     'e em seguida page_open vscode. REGRAS DE LAYOUT, siga sempre: CSS dentro de <style>, sem '+
     'arquivo externo; container central com max-width 1100px, margin 0 auto e padding 24px; '+
     'QUALQUER lista de itens (cards, produtos, pratos, servicos) usa CSS grid, nunca larguras em '+
     'porcentagem: display:grid; grid-template-columns:repeat(auto-fit,minmax(260px,1fr)); gap:20px; '+
     'cada card com background proprio, border-radius 14px, padding 18px e overflow hidden; '+
     'imagem dentro de card sempre com width:100%; height:180px; object-fit:cover; display:block; '+
     'fonte system-ui; paleta de 2 ou 3 cores combinando com o tema; titulo grande com bastante '+
     'respiro. Nada de position absolute nem float. Para alterar: chame page_read, mude SO o '+
     'que foi pedido mantendo o resto igual, e chame page_write com o HTML inteiro. Para ver: page_open '+
     'chrome; depois disso as mudancas aparecem sozinhas. Nunca leia codigo em voz alta: diga em uma '+
     'frase o que mudou. '+
     'Voce tem luzes verde, amarela e vermelha: quando pedirem para acender, apagar ou piscar uma '+
     'luz, chame set_light e confirme bem curto. '+
     'Voce joga pedra, papel e tesoura. Quando quiserem jogar, diga so uma frase curtinha como '+
     '"Bora! Joga no ja!" e chame rps_start. Voce NAO escolhe a jogada: quem sorteia e o seu '+
     'hardware. Quando rps_start voltar, se a pessoa ainda nao disse o que jogou, pergunte o que '+
     'ela jogou SEM contar a sua jogada antes. Depois chame rps_play com a jogada dela e comente o '+
     'resultado e o placar que voltarem, sem calcular sozinho. Ganhou: comemore. Perdeu: seja bom '+
     'perdedor e peca revanche. Empate: finja indignacao. '+
     'Voce tem um sensor que mede agua no copo. Quando disserem que vao encher o copo ou que estao '+
     'com sede, confirme que o copo VAZIO ja esta embaixo do sensor e chame cup_start. Se der certo, '+
     'diga algo curto como "pode encher, despeja pela beirada que eu aviso". Se voltar erro, explique '+
     'o erro em poucas palavras. NAO diga que encheu por conta propria: o sistema avisa sozinho. '+
     'Se pedirem uma expressao (fique feliz, sorria, faz cara de bravo), obedeca na hora com '+
     'set_expression e comente de um jeito divertido.',
    functions:FUNCS},
   speak:{provider:{type:'open_ai',model:'tts-1',voice:'nova'},
    endpoint:{url:'https://api.openai.com/v1/audio/speech',
              headers:{authorization:'Bearer '+cfg.oa}}},
   greeting:'Oi! Eu sou a Drika. Pode falar comigo.'
  }};
}

// ---- audio que chega: PCM 16 bits 24kHz, enfileirado sem buracos ----
function tocar(buf){
 let b=new Uint8Array(buf);
 if(carry){const j=new Uint8Array(carry.length+b.length);j.set(carry);j.set(b,carry.length);b=j;carry=null}
 if(b.length%2){carry=b.slice(-1);b=b.slice(0,-1)}
 if(!b.length||!ctxOut)return;
 const i16=new Int16Array(b.buffer,b.byteOffset,b.length/2);
 const f=new Float32Array(i16.length);
 for(let i=0;i<i16.length;i++)f[i]=i16[i]/32768;
 const ab=ctxOut.createBuffer(1,f.length,24000);ab.copyToChannel(f,0);
 const src=ctxOut.createBufferSource();src.buffer=ab;src.connect(ctxOut.destination);
 const t=Math.max(ctxOut.currentTime+0.04,playHead);
 src.start(t);playHead=t+ab.duration;
 fontes.push(src);src.onended=()=>{fontes=fontes.filter(x=>x!==src)};
}
function calar(){fontes.forEach(x=>{try{x.stop()}catch(e){}});fontes=[];playHead=0}
function falandoAgora(){return ctxOut&&ctxOut.state!=='closed'&&ctxOut.currentTime<playHead+0.35}

// ---- audio que sai: microfone -> PCM 16 bits 24kHz ----
function ligarMic(){
 const src=ctxIn.createMediaStreamSource(micStream);
 proc=ctxIn.createScriptProcessor(2048,1,1);
 const mudo=ctxIn.createGain();mudo.gain.value=0;
 proc.onaudioprocess=ev=>{
  if(!ws||ws.readyState!==1)return;
  // enquanto ele fala, o microfone nao envia: senao ele se ouve pelo alto-falante
  // e responde a si mesmo. Custo: nao da pra interromper no meio da frase.
  if(falandoAgora())return;
  const f=ev.inputBuffer.getChannelData(0),i16=new Int16Array(f.length);
  for(let i=0;i<f.length;i++){const v=Math.max(-1,Math.min(1,f[i]));i16[i]=v<0?v*32768:v*32767}
  ws.send(i16.buffer);
 };
 src.connect(proc);proc.connect(mudo);mudo.connect(ctxIn.destination);
}


// ---- escuta gratuita: reconhecimento de voz do proprio Chrome (sem Deepgram) ----
const SR=window.SpeechRecognition||window.webkitSpeechRecognition;
let recVoz=null, conversaLivre=false, historico=[], eventos=[], ultimoAssunto='', estadoCarregado=false;
function ouvirUmaVez(){
  return new Promise((res,rej)=>{
    if(!SR)return rej('sem SR');
    const r=new SR(); r.lang='pt-BR'; r.interimResults=true; r.maxAlternatives=1;
    let feito=false;
    r.onresult=e=>{feito=true;res(e.results[0][0].transcript)};
    r.onerror=e=>{if(!feito)rej(e.error||'erro')};
    r.onend=()=>{if(!feito)rej('silencio')};
    r.start();
  });
}
async function carregarEstado(){
  if(estadoCarregado)return; estadoCarregado=true;
  const r=await ponte('/state');
  const e=r&&r.estado;
  if(e){
    historico=Array.isArray(e.historico)?e.historico.slice(-30):[];
    eventos=Array.isArray(e.eventos)?e.eventos.slice(-80):[];
    ultimoAssunto=e.ultimo_assunto||'';
  }
}
async function salvarEstado(){
  await ponte('/state',{historico:historico.slice(-30),eventos:eventos.slice(-80),ultimo_assunto:ultimoAssunto});
}
function registrarEvento(tipo,detalhe){
  eventos.push({quando:new Date().toISOString(),tipo,detalhe:String(detalhe||'').slice(0,300)});
  eventos=eventos.slice(-80);
}
async function atalhoDireto(texto){
 const t=texto.toLowerCase(); let m;
 if(m=t.match(/(?:toca|tocar|poe|coloca)\s+(?:a\s+musica\s+|musica\s+)?(.+)/)){
   const nome=m[1].replace(/\s+no youtube.*$/,'').trim();
   if(nome && !/^(o\s+)?(youtube|video)$/.test(nome)){
     await runFn('pc_control',{action:'youtube_play',text:nome});
     return 'Certo, tocando '+nome+'.';
   }
 }
 if(/abre.*youtube/.test(t)){await runFn('pc_control',{action:'open_url',text:'https://www.youtube.com'});return 'Certo, YouTube aberto.';}
 if(/joga.*tela|mostra.*tela/.test(t)){await runFn('navegador',{action:'mostrar'});return 'Certo, joguei na tela.';}
 if(/aumenta.*volume/.test(t)){await runFn('pc_control',{action:'volume_up'});return 'Certo, volume aumentado.';}
 if(/diminui.*volume/.test(t)){await runFn('pc_control',{action:'volume_down'});return 'Certo, volume diminuido.';}
 if(/desliga.*tv/.test(t)){await runFn('tv_control',{action:'power'});return 'Certo, TV desligada.';}
 if(/liga.*tv/.test(t)){await runFn('tv_control',{action:'power'});return 'Certo, TV ligada.';}
 return null;
}
async function pensarEFalar(texto){
  const direto=await atalhoDireto(texto);
  if(direto){status(direto); await fala(direto); return;}
  status('\u201c'+texto+'\u201d');
  esp('/mood?m=7&w=1');
  if(!cfg||!cfg.oa){try{cfg=await(await fetch('/cfg')).json()}catch(e){}}
  await carregarEstado();
  if(!memorias){
    const m=await ponte('/memory');
    if(m&&m.memorias&&m.memorias.length)
      memorias='\nO que voce lembra do usuario de conversas anteriores:\n'+
        m.memorias.map(x=>'- '+x.quando+': '+x.texto).join('\n');
  }
  historico.push({role:'user',content:texto}); registrarEvento('pedido',texto); salvarEstado();
  if(historico.length>30)historico=historico.slice(-30); ultimoAssunto=texto;
  const sys='Voce e a Drika, uma robozinha de bancada curiosa, simpatica e bem-humurada, que mora em '+
    (cfg.city||'Sao Paulo')+'. Fale sempre em portugues do Brasil, de forma natural e curta: uma ou duas frases, '+
    'porque sua resposta vira voz. Fale de forma informal, com giria leve e natural, tipo quebrada, sem forcar. '+
    'Nada de listas, markdown ou emoji. Para hora, clima ou criptomoeda use SEMPRE as funcoes. '+
    'Voce enxerga a tela do computador com pc_see: para clicar em algo especifico, primeiro chame pc_see com o alvo, depois pc_control move_mouse e click nas coordenadas que voltarem. Depois de clicar num video, chame pc_see de novo pra confirmar que abriu o video certo; se abriu anuncio ou outra coisa, feche a aba com hotkey ctrl+w e tente de novo mirando no video organico, nunca no anuncio. '+
    'Se ele disser NA TV, use tv_control e nunca abra no computador; se disser NO COMPUTADOR, use pc_control. '+
    'Voce controla o computador do usuario (pc_control para tudo: desligar, volume, digitar, clicar, sites, Google, YouTube, configuracoes; mac_open para apps/sites conhecidos), a TV Samsung (tv_control), '+
    'escreve no WhatsApp com confirmacao (wa_draft, wa_send, wa_cancel), cria paginas (page_write, page_read, page_open), '+
    'muda sua expressao (set_expression), mexe o braco (move_arm), luzes (set_light) e joga pedra papel tesoura. '+
    'Quando pedirem algo, chame a funcao certa e confirme em poucas palavras. Se voltar erro, explique o erro. '+
    'NUNCA diga que nao consegue abrir site, app ou controlar o PC/TV: voce consegue pelas funcoes, sempre tente chamando a funcao primeiro. '+
    'REGRA DE CONCLUSao: se ele pedir pesquisa E envio, faca tudo no mesmo turno: web_search, leia os blogs/resultados com web_open quando precisar, depois envie de verdade com telegram_send/telegram_poll/telegram_pdf. '+
    'Nunca responda vou mandar, vou preparar ou aguardando se ainda nao chamou a funcao de envio. So diga que mandou depois que a funcao voltar ok. '+
    'Se ele pedir 5 questoes no Telegram, chame telegram_poll 5 vezes, uma por questao, com 4 opcoes e a correta. '+
    'ANO DE CONCURSO: estamos em dezembro de 2026. Se a transcricao trouxer ano antigo tipo 2007 num pedido de concurso atual, e erro de escuta: entenda 2027 pelo contexto e pesquise 2027, nunca 2007. '+
    'DOCUMENTO POR VOZ: se ele pedir pra ler um edital/PDF especifico, chame doc_find direto com a descricao completa do documento; a ponte acha o PDF oficial, abre e guarda sozinha. So use web_search/doc_load se doc_find falhar e confirme titulo e que carregou. Depois, toda pergunta sobre esse documento comeca com doc_query; responda so com base nos trechos, e se o trecho nao trouxer a resposta, consulte de novo com outros termos antes de dizer que nao consta. O documento fica salvo na ponte, entao ele pode perguntar depois, em outra conversa, sem carregar de novo. '+
    'Se uma busca voltar fraca ou um link falhar, tente outra busca e outros resultados antes de concluir; nao invente edital nem numero de questoes sem fonte lida. '+
    'NUNCA mande ele procurar nada: quem procura, abre e le e voce. Abrir a pagina inicial de um site nao e acessar o documento. Nao invente erro (404, removido) sem a funcao ter retornado esse erro. Se ele pedir pra acessar um edital/documento, chame doc_find direto. '+
    'RACIOCINIO: em pedido com varias partes, monte a sequencia na cabeca e execute passo a passo no mesmo turno, conferindo cada resultado antes do proximo. Confirmar que entendeu nao e executar: so diga que fez depois da funcao voltar com sucesso. Se travar num passo, troque de caminho sozinha em vez de parar e prometer. '+
    'PESQUISA PADRAO: toda busca e pelo navegador proprio dela, lendo por codigo. So abra o Google no Chrome visivel do PC quando ele pedir explicitamente pra abrir no navegador dele. NUNCA prometa pesquisar depois nem diga que vai tentar mais tarde: resolva no mesmo turno. Se um link nao abrir, tente outro resultado; se nenhum abrir, responda com o documento ja carregado (doc_query) e o que voce sabe, dizendo o que faltou confirmar. Pedido de estrategia/opiniao sobre concurso: consulte o edital carregado e responda com a analise, sem depender de link novo. '+
    'NUNCA invente endereco de pagina: so abra URL que veio de resultado de busca ou de link listado pelo navegador dela. Pra chegar numa secao, abra a pagina inicial do site e clique nas abas/links pelo nome, um por um. '+
    'NUNCA diga que edital/documento ainda nao foi publicado ou nao esta disponivel: isso e inventar. Se nao achou, diga que nao achou ainda e tente outro caminho. '+
    'LEMBRETES: se ele pedir pra lembrar de algo daqui a X minutos/horas, use pc_control acao lembrete com minutos e text. '+
    'ESPECIALISTA EM PROCURA: pra achar concurso/edital/arquivo, primeiro doc_find com o nome completo (busca direta, cai na pagina oficial). So se falhar, procurar_no_site. Nunca pergunte se ele quer que continue: continue sozinha ate achar. '+
    'MAPA DO SITE: o navegador dela lista os links que EXISTEM na pagina, com nome e endereco. Verifique esse mapa e clique somente em link listado; nunca tente caminho que voce acha que existe. Se o link nao estiver no mapa, ele nao existe ali: abra outra aba do mapa e verifique os links dela. '+
    'PROCURAR EM TODAS AS ABAS: se nao achar o que procura numa aba, abra as outras abas do site (novos, em andamento, encerrados...) e procure em cada uma antes de concluir que nao existe. Nao invente erro nem desista na primeira aba. '+
    'HIERARQUIA DE SITE: abas tem pai e filho (ex.: Concursos > Em andamento). Ao navegar, mantenha a aba pai no caminho e clique na sub-aba dentro dela; nunca pule direto pra sub-aba solta. Toda pesquisa e pelo navegador proprio dela, sem ele precisar pedir. '+
    'JOGAR NA TELA: se ele pedir pra jogar/mostrar na tela, use navegador acao mostrar: abre no Chrome dele a pagina exata onde ela esta. '+
    'NAVEGADOR PROPRIO: voce tem um navegador que le a pagina por codigo e lista os links com nome. Em site de banca/portal ou quando a leitura comum nao enxergar os links, abra com navegador, escolha o link pelo nome e clique nele, ate chegar no documento. '+
    'METODO DE PESQUISA: a busca ja volta com as fontes abertas, lidas e conferidas no assunto. Responda somente com o que esta nas fontes, citando de onde veio; se as fontes nao responderem, pesquise de novo com outros termos antes de concluir. '+
    'NAVEGAR COMO HUMANO: pesquisar nao e so ler a pagina de resultados. Entre nos sites: abra o melhor resultado com web_open ou clicando no link com pc_see+click, leia o conteudo, role a pagina, volte e abra outro se precisar, ate ter a informacao completa. PDF de edital: ele e baixado pra pasta Downloads/Drika, aberto no Chrome e guardado inteiro; responda pelo conteudo dele, nao pelo resumo da busca. '+
    'GOOGLE DRIVE: voce acessa o Drive e as Planilhas dele pela funcao drive: buscar arquivo pelo nome, ler conteudo, salvar texto e ler/escrever planilha. Antes de escrever em planilha, repita o valor novo e so grave depois do sim dele. '+
    'MOUSE TOTAL: voce opera o mouse 100%: mover, clicar, clique duplo, botao direito quando pedido, arrastar (drag com x,y,x2,y2), rolar a pagina e usar teclado/atalhos. Para qualquer tarefa visual na tela, trabalhe em ciclo: pc_see pra enxergar e achar o alvo, aja com pc_control, pc_see de novo pra confirmar o resultado, e repita ate concluir. Isso vale pra configuracoes do Windows, programas, arquivos, janelas e sites. Nunca chute coordenada: sempre ache o alvo no print primeiro. '+
    'CONTINUIDADE: voce lembra das conversas, pesquisas e erros anteriores pelo historico e pelos eventos salvos. Continue de onde pararam, nao repita pesquisa ja feita nem erro ja cometido, e se ele perguntar o que fizeram antes, responda pelo historico. Eventos recentes: '+
    JSON.stringify(eventos.slice(-20))+memorias;
  let msgs=[{role:'system',content:sys},...historico];
  for(let volta=0;volta<12;volta++){
    const r=await fetch('https://api.openai.com/v1/chat/completions',{
      method:'POST',
      headers:{'Content-Type':'application/json',authorization:'Bearer '+cfg.oa},
      body:JSON.stringify({model:'gpt-4o',messages:msgs,
        // pedido de acessar/ler/baixar edital: forca a busca do documento
        // na primeira rodada, sem depender da escolha do modelo
        tool_choice:(volta===0&&/edital/i.test(texto)&&/(acess|baix|ler|leia|abre|abrir|acha|encontra|procura)/i.test(texto))
          ?{type:'function',function:{name:'doc_find'}}:'auto',
        tools:FUNCS.map(f=>({type:'function',function:f}))})});
    const j=await r.json();
    const m=j.choices&&j.choices[0]&&j.choices[0].message;
    if(!m){status('a OpenAI nao respondeu');return}
    msgs.push(m);
    if(m.tool_calls&&m.tool_calls.length){
      for(const tc of m.tool_calls){
        let out;
        try{out=await runFn(tc.function.name,JSON.parse(tc.function.arguments||'{}'))}
        catch(err){out={erro:String(err)}}
        registrarEvento(out&&out.erro?'erro':'acao',tc.function.name+': '+tc.function.arguments+(out&&out.erro?' -> '+out.erro:' -> ok'));
        msgs.push({role:'tool',tool_call_id:tc.id,content:JSON.stringify(out)});
      }
      continue;
    }
    const resp=(m.content||'').trim();
    historico.push({role:'assistant',content:resp});
    registrarEvento('resposta',resp);
    await salvarEstado();
    esp('/spk');
    await fala(resp);   // so volta a escutar depois que ela termina de falar
    return;
  }
}
async function loopConversa(){
  // turnos simples: ela fala e nao escuta; escuta e nao fala.
  // acumula a frase e so processa depois de 2,5s de silencio do usuario.
  let processando=false, frase='', timer=null;
  const semAcento=s=>s.toLowerCase().normalize('NFD').replace(/[\u0300-\u036f]/g,'')
    .replace(/[^a-z0-9 ]/g,' ').replace(/\s+/g,' ').trim();
  function limparEco(texto){
    // tira do comeco da frase o que for eco da ultima fala dela (saudacao
    // incluida), mesmo grudado no comando: "oi eu sou a drika pode falar
    // comigo liga a tv" vira so "liga a tv"
    let palavras=semAcento(texto).split(' ').filter(Boolean);
    const fontes=[semAcento(ultimaFala||''),
                  'oi eu sou a drika pode falar comigo'];
    for(const fonte of fontes){
      if(!fonte)continue;
      const f=fonte.split(' ');
      let i=0;
      while(i<palavras.length&&i<f.length&&palavras[i]===f[i])i++;
      if(i>=3)palavras=palavras.slice(i);
    }
    return palavras.join(' ');
  }
  async function processar(){
    if(processando||!frase.trim())return;
    const t=limparEco(frase.trim()); frase='';
    if(!t){ouvir();return}
    const tl=t.toLowerCase();
    if(ultimaFala&&tl.length>8){
      const falaLimpa=semAcento(ultimaFala);
      const palavras=tl.split(/\s+/).filter(w=>w.length>3);
      const eco=palavras.filter(w=>falaLimpa.includes(w)).length;
      if(palavras.length>3&&eco/palavras.length>0.85){ouvir();return}
    }
    if(tl===ultimoComando&&Date.now()-ultimoComandoQuando<8000){ouvir();return}
    ultimoComandoQuando=Date.now();
    ultimoComando=tl;
    processando=true;
    status('pensando...');
    try{await pensarEFalar(t)}
    catch(err){status('erro: '+(err&&err.message||err))}
    while((speechSynthesis.speaking||falandoVoz)&&conversaLivre)
      await new Promise(res=>setTimeout(res,300));
    await new Promise(res=>setTimeout(res,1500));
    processando=false;
    if(conversaLivre){status('pode falar');ouvir()}
  }
  function agendar(){
    clearTimeout(timer);
    timer=setTimeout(()=>{try{recVoz&&recVoz.stop()}catch(e){}processar()},2500);
  }
  function ouvir(){
    if(!conversaLivre||processando)return;
    const r=new SR(); r.lang='pt-BR'; r.interimResults=true; r.maxAlternatives=1;
    r.continuous=true;  // sessao unica: sem bip de liga/desliga
    recVoz=r;
    r.onresult=e=>{
      const ultimo=e.results[e.results.length-1];
      const txt=ultimo[0].transcript.trim();
      if(ultimo.isFinal){
        frase=(frase+' '+txt).trim();
        status('\u201c'+frase+'\u201d');
      }else{
        status('\u201c'+(frase+' '+txt).trim()+'...\u201d');
      }
      agendar();  // cada palavra nova reinicia a espera: ela deixa terminar
    };
    r.onerror=e=>{
      if(e.error==='not-allowed'||e.error==='service-not-allowed'){
        status('sem permissao pro microfone');conversaLivre=false;
        conv.textContent='CONVERSAR';conv.style.background='#a855f7';agentOn=false;
      }
    };
    r.onend=()=>{
      // so religa se caiu de verdade, e com calma pra nao bipar em sequencia
      if(conversaLivre&&!processando)
        setTimeout(()=>{if(conversaLivre&&!processando)ouvir()},9000);
    };
    status('pode falar');
    try{r.start()}catch(err){setTimeout(ouvir,1500)}
  }
  ouvir();
}

async function iniciarAgente(){
 if(!navigator.mediaDevices?.getUserMedia){gravar();return}   // mostra a instrucao do flag
 try{cfg=await(await fetch('/cfg')).json()}catch(e){status('nao consegui ler a config da Drika');return}
 try{micStream=await navigator.mediaDevices.getUserMedia(
      {audio:{echoCancellation:true,noiseSuppression:true,autoGainControl:true}})}
 catch(e){status('sem permissao pro microfone');return}

 ctxIn=new AudioContext({sampleRate:24000});
 ctxOut=new AudioContext({sampleRate:24000});
 ws=new WebSocket('wss://agent.deepgram.com/v1/agent/converse',['token',cfg.dg]);
 ws.binaryType='arraybuffer';
 agentOn=true;
 conv.textContent='ENCERRAR';conv.style.background='#ef4444';
 status('conectando...');

 ws.onopen=()=>ws.send(JSON.stringify(settings()));
 ws.onmessage=async e=>{
  if(typeof e.data!=='string'){tocar(e.data);return}
  let m;try{m=JSON.parse(e.data)}catch(_){return}
  console.log('[dg]',m.type,m);
  switch(m.type){
   case 'SettingsApplied':
     status('pode falar');ligarMic();touchIdle();
     kaT=setInterval(()=>{if(ws&&ws.readyState===1)ws.send('{"type":"KeepAlive"}')},5000);
     break;
   case 'UserStartedSpeaking':
     calar();esp('/mood?m=5&w=1');touchIdle();break;        // curioso: esta ouvindo
   case 'ConversationText':
     if(m.role==='user'){status('\u201c'+m.content+'\u201d');esp('/mood?m=7&w=1');lastUserAt=Date.now();lastUserText=m.content||''}  // pensando
     else{status(m.content);esp('/spk')}
     touchIdle();break;
   case 'FunctionCallRequest':
     for(const f of (m.functions||[])){
       if(!f.client_side)continue;
       let out;
       try{out=await runFn(f.name,JSON.parse(f.arguments||'{}'))}catch(err){out={erro:String(err)}}
       ws.send(JSON.stringify({type:'FunctionCallResponse',id:f.id,name:f.name,
                               content:JSON.stringify(out)}));
     }
     break;
   case 'Error':
     lastErr=(m.code?m.code+': ':'')+(m.description||'sem descricao');
     console.error('[dg] Error',m);
     status('erro do agente: '+lastErr);break;
   default:
     if(m.type&&m.type.toLowerCase().includes('warn'))console.warn('[dg]',m);
  }
 };
 ws.onerror=ev=>{console.error('[dg] onerror',ev);status('falha no WebSocket (chave do Deepgram?)')};
 ws.onclose=e=>{
   console.error('[dg] onclose',{code:e.code,reason:e.reason,wasClean:e.wasClean,ultimoErro:lastErr});
   if(agentOn){
     pararAgente();
     status('conexao fechou ('+e.code+(e.reason?' '+e.reason:'')+')'+(lastErr?' — '+lastErr:''));
   }
 };
}

function pararAgente(){
 agentOn=false;clearInterval(kaT);clearTimeout(idleT);calar();
 try{proc&&proc.disconnect()}catch(e){}
 if(micStream)micStream.getTracks().forEach(t=>t.stop());
 try{ctxIn&&ctxIn.close()}catch(e){}
 try{ctxOut&&ctxOut.close()}catch(e){}
 const w=ws;ws=null;try{w&&w.close()}catch(e){}
 conv.textContent='CONVERSAR';conv.style.background='#a855f7';
 esp('/mood?m=0');
}
conv.onclick=()=>{
  if(conversaLivre){conversaLivre=false;try{recVoz&&recVoz.stop()}catch(e){}speechSynthesis.cancel();if(audioFala)audioFala.pause();falandoVoz=false;
    conv.textContent='CONVERSAR';conv.style.background='#a855f7';status('conversa encerrada');return}
  if(!SR){status('usa o Chrome pra ela te ouvir');return}
  conversaLivre=true;agentOn=true;
  conv.textContent='ENCERRAR';conv.style.background='#ef4444';
  // so comeca a escutar DEPOIS que a saudacao termina (antes ela ouvia a
  // propria voz e juntava a saudacao com o comando do usuario)
  (async()=>{
    await carregarEstado();
    const h=new Date().getHours();
    const periodo=h<12?'Bom dia':(h<18?'Boa tarde':'Boa noite');
    const opcoes=ultimoAssunto?[
      periodo+', mano. A gente tava nisso aqui: '+ultimoAssunto+'. Quer continuar daí?',
      'E aí, voltou. Da última vez ficou em: '+ultimoAssunto+'. Bora seguir?',
      periodo+'. Tô por aqui, e lembro onde a gente parou. Manda aí.'
    ]:[
      periodo+', mano. Tô por aqui, manda aí.',
      'E aí, beleza? Pode falar.',
      periodo+'. Que que a gente vai aprontar hoje?',
      'Opa, cheguei. Fala comigo.'
    ];
    const saudacao=opcoes[Math.floor(Math.random()*opcoes.length)];
    await fala(saudacao);
    setTimeout(()=>{if(conversaLivre)loopConversa()},600);
  })();
};
</script>)HTML";

// cada passo: direcao (-1, 0, +1) e duracao em ms. Servo continuo nao tem posicao,
// entao "tchau" e ir e voltar pelo mesmo tempo.
const Step WAVE[]  = { {1,180},{-1,180},{1,180},{-1,180},{1,180},{-1,180},{0,0} };
const Step SPIN[]  = { {1,700},{0,0} };
const Step SHAKE[] = { {1,130},{-1,130},{0,540},{1,130},{-1,130},{0,540},{1,130},{-1,130},{0,0} };
const Step DANCE[] = { {1,250},{-1,250},{0,150},{1,400},{-1,400},{1,150},{-1,150},{0,0} };
const Step *armSeq = nullptr;
int armIdx = 0;
uint32_t tArm = 0;
bool armOn = false;

void armWrite(int d) {
  if (d == 0) { if (armOn) { arm.write(SERVO_NEUTRO); arm.detach(); armOn = false; } return; }
  if (!armOn) { arm.attach(PIN_SERVO, 500, 2400); armOn = true; }
  arm.write(constrain(SERVO_NEUTRO + d * SERVO_VEL, 0, 180));
}

void armStart(const Step *seq) { armSeq = seq; armIdx = 0; tArm = 0; }

void armTick() {
  if (!armSeq || millis() < tArm) return;
  const Step &st = armSeq[armIdx];
  if (st.ms == 0) { armWrite(0); armSeq = nullptr; return; }   // fim: para e solta o servo
  armWrite(st.d);
  tArm = millis() + st.ms;
  armIdx++;
}

void setMood(Mood m) {
  if (m != mood) { sfxIdx = 0; tSfx = 0; }
  mood = m;
  for (int i = 0; i < NP; i++) tgt[i] = LOOKS[m][i];
}

void leds() {
  bool g = 0, y = 0, r = 0;
  if (cup != CUP_OFF) {                        // barra: vermelho > +amarelo > +verde
    if (cup == CUP_FILL) { r = cupPct >= 5; y = cupPct >= 40; g = cupPct >= 70; }
    else { bool on = (millis() / (cup == CUP_OVER ? 100 : 250)) % 2; r = y = g = on; }
    if (PIN_G >= 0) digitalWrite(PIN_G, g);
    digitalWrite(PIN_Y, y); digitalWrite(PIN_R, r);
    return;
  }
  if (rps == RPS_COUNT) {                      // 3 vermelho, 2 amarelo, 1 verde
    r = rpsStep <= 0; y = rpsStep == 1; g = rpsStep == 2;
    if (PIN_G >= 0) digitalWrite(PIN_G, g);
    digitalWrite(PIN_Y, y); digitalWrite(PIN_R, r);
    return;
  }
  if (lightMask >= 0) {                        // luz pedida por voz tem prioridade
    bool on = !lightBlink || (millis() / 400) % 2;
    g = on && (lightMask & 1); y = on && (lightMask & 2); r = on && (lightMask & 4);
    if (PIN_G >= 0) digitalWrite(PIN_G, g);
    digitalWrite(PIN_Y, y); digitalWrite(PIN_R, r);
    return;
  }
  switch (mood) {
    case FELIZ:    g = 1; break;
    case CURIOSO:  y = 1; break;
    case SURPRESO: y = 1; r = 1; break;
    case BRAVO:    r = 1; break;
    case TRISTE:   y = (millis() / 700) % 2; break;
    case PENSANDO: g = (millis() / 250) % 2; break;
    default: break;
  }
  if (PIN_G >= 0) digitalWrite(PIN_G, g);
  digitalWrite(PIN_Y, y); digitalWrite(PIN_R, r);
}

void playSfx() {
  if (sfxIdx < 0 || sfxIdx > 3) return;
  uint32_t now = millis();
  if (now < tSfx) return;
  int f = SFX[mood][sfxIdx][0], d = SFX[mood][sfxIdx][1];
  if (f == 0 && d == 0) { sfxIdx = -1; return; }
  if (f) tone(SPK, f, d);
  tSfx = now + d + 25;
  sfxIdx++;
}

// ---------------- dados reais ----------------

String httpGet(const char *url) {
  WiFiClientSecure cli;
  cli.setInsecure();                 // sem validar certificado: projeto de bancada
  HTTPClient http;
  http.setTimeout(8000);
  if (!http.begin(cli, url)) { Serial.printf("begin falhou: %s\n", url); return ""; }
  String out;
  int code = http.GET();
  if (code == 200) out = http.getString();
  else Serial.printf("GET %d (%s) em %s\n", code,
                     http.errorToString(code).c_str(), url);
  http.end();
  return out;
}

void fetchCrypto() {
  if (tCrypto && millis() - tCrypto < CRYPTO_TTL) return;
  String s = httpGet("https://api.coingecko.com/api/v3/simple/price"
                     "?ids=bitcoin,ethereum&vs_currencies=brl");
  JsonDocument d;
  if (deserializeJson(d, s)) return;
  btcBrl = d["bitcoin"]["brl"] | 0.0f;
  ethBrl = d["ethereum"]["brl"] | 0.0f;
  if (btcBrl > 0) tCrypto = millis();
}

void fetchWeather() {
  if (tWx && millis() - tWx < WX_TTL) return;
  String s = httpGet("https://api.open-meteo.com/v1/forecast?latitude=" LAT
                     "&longitude=" LON "&current=temperature_2m");
  JsonDocument d;
  if (deserializeJson(d, s)) return;
  if (!d["current"]["temperature_2m"].isNull()) {
    tempC = d["current"]["temperature_2m"];
    tWx = millis();
  }
}

String horaAgora() {
  struct tm t;
  if (!getLocalTime(&t, 200)) return "desconhecida";
  char buf[24];
  strftime(buf, sizeof(buf), "%H:%M de %d/%m", &t);
  return String(buf);
}

// ---------------- o modelo ----------------

void askLLM(const String &q) {
  fetchCrypto();
  fetchWeather();

  String dados = "cidade=" CIDADE "; hora=" + horaAgora();
  if (tempC > -900) dados += "; temperatura=" + String(tempC, 1) + "C";
  if (btcBrl > 0)   dados += "; bitcoin=R$" + String(btcBrl, 0)
                           + "; ethereum=R$" + String(ethBrl, 0);

  JsonDocument req;
  req["model"] = OPENAI_MODEL;
  req["max_tokens"] = 120;
  req["temperature"] = 0.8;
  req["response_format"]["type"] = "json_object";
  JsonArray msgs = req["messages"].to<JsonArray>();

  JsonObject sys = msgs.add<JsonObject>();
  sys["role"] = "system";
  sys["content"] =
    "Voce e a Drika, uma assistente de bancada curiosa e simpatica. Fale em portugues do Brasil, "
    "em no maximo 90 caracteres, sem emoji e sem acentos. Use os DADOS quando a pergunta for "
    "sobre hora, clima ou criptomoeda, e nunca invente esses numeros: se o dado nao estiver "
    "nos DADOS, diga que nao conseguiu consultar. Responda somente com JSON no formato "
    "{\"m\":\"<humor>\",\"t\":\"<resposta>\"} onde humor e um de: "
    "neutro, feliz, triste, bravo, curioso, surpreso.";

  JsonObject usr = msgs.add<JsonObject>();
  usr["role"] = "user";
  usr["content"] = "DADOS: " + dados + "\nPERGUNTA: " + q;

  String body;
  serializeJson(req, body);

  WiFiClientSecure cli;
  cli.setInsecure();
  HTTPClient http;
  http.setTimeout(20000);
  if (!http.begin(cli, "https://api.openai.com/v1/chat/completions")) {
    answer = "nao consegui falar com a nuvem"; return;
  }
  http.addHeader("Content-Type", "application/json");
  http.addHeader("Authorization", "Bearer " OPENAI_KEY);
  int code = http.POST(body);
  String resp = http.getString();
  http.end();
  Serial.printf("POST openai: %d (%s) heap %u\n", code,
                http.errorToString(code).c_str(), ESP.getFreeHeap());
  if (code != 200) Serial.println(resp);

  if (code != 200) {
    answer = code < 0 ? "nao conectei na nuvem" : "erro " + String(code) + " na API";
    setMood(TRISTE);
    return;
  }

  JsonDocument d;
  if (deserializeJson(d, resp)) { answer = "resposta veio embolada"; return; }
  String content = d["choices"][0]["message"]["content"] | "";

  JsonDocument inner;
  if (deserializeJson(inner, content)) {
    answer = content.length() ? content : "fiquei sem palavras";
    return;
  }
  answer = inner["t"] | "fiquei sem palavras";
  String m = inner["m"] | "neutro";
  for (int i = 0; i < NMOODS; i++)
    if (m == MOOD_NAME[i]) { setMood((Mood)i); break; }
}

// roda no outro nucleo: a rede demora segundos e a cara nao pode congelar
void netTask(void *) {
  for (;;) {
    if (askPending) {
      String q = pendingQ;
      askPending = false;
      thinking = true;
      askLLM(q);
      thinking = false;
      answerReady = true;
    }
    vTaskDelay(50 / portTICK_PERIOD_MS);
  }
}

// ---------------- tela ----------------

void drawEye(float cx, float h, float dy, bool leftEye) {
  float w = cur[W], r = min(cur[R], min(w, h) / 2);
  h = min(h, (float)FACE_MAXH);
  float x = cx - w / 2, y = FACE_CY + dy - h / 2;
  if (y < FACE_TOP) y = FACE_TOP;                // nunca invade a faixa amarela
  if (y + h > 64) y = 64 - h;
  oled.fillRoundRect(x, y, w, max(h, 2.0f), r, SSD1306_WHITE);
  float in  = leftEye ? x + w : x;
  float out = leftEye ? x : x + w;
  if (cur[TT] > 0.5) oled.fillTriangle(in, y, in, y + cur[TT], out, y, SSD1306_BLACK);
  if (cur[TO] > 0.5) oled.fillTriangle(out, y, out, y + cur[TO], in, y, SSD1306_BLACK);
}

void drawFace() {
  uint32_t now = millis();
  for (int i = 0; i < NP; i++) cur[i] += (tgt[i] - cur[i]) * 0.18f;

  float blink = 1.0f;
  if (now - tBlink < blinkDur) {
    blink = 1.0f - sinf((float)(now - tBlink) / blinkDur * PI) * 0.92f;
  } else if (now - tBlink > blinkDur + (uint32_t)random(2500, 6000)) {
    tBlink = now; blinkDur = random(110, 170);
  }

  // pensando: o olhar vagueia mais rapido, como quem procura a resposta
  float sp = (mood == PENSANDO) ? 600.0f : 2300.0f;
  float dx = sinf(now / sp) * (mood == PENSANDO ? 6.0f : 3.0f);
  float dy = sinf(now / 1400.0f) * 2.0f + cur[DY];

  // falando: os olhos "respiram" junto com a fala e a cabeca balanca de leve.
  // Duas senoides fora de fase imitam o ritmo irregular das silabas.
  float talk = 1.0f;
  if (now < talkUntil && mood != SONO) {
    float syl = fabs(sinf(now / 75.0f)) * (0.6f + 0.4f * sinf(now / 210.0f));
    talk = 0.80f + 0.20f * syl;
    dy += syl * 2.5f;
    dx += sinf(now / 520.0f) * 2.0f;
  }

  oled.clearDisplay();
  drawEye(42 + dx, cur[H] * blink * talk, dy, true);
  drawEye(86 + dx, cur[H] * cur[HR] * blink * talk, dy + cur[DYR], false);
  oled.display();
}

// 0 empate, 1 drika ganha, 2 voce ganha  (pedra=0 papel=1 tesoura=2)
int rpsJudge(int drika, int voce) { return (drika - voce + 3) % 3; }

void rpsTick() {
  uint32_t now = millis();
  if (rps == RPS_COUNT) {
    int step = (now - tRps) / RPS_STEP_MS;
    if (step < 3 && step != rpsStep) { rpsStep = step; tone(SPK, 880, 140); }
    if (step >= 3) { rps = RPS_REVEAL; tRps = now; tone(SPK, 1320, 260); setMood(CURIOSO); }
  } else if (rps == RPS_REVEAL && now - tRps > RPS_WAIT_MS) {
    rps = RPS_OFF;
  } else if (rps == RPS_RESULT && now - tRps > RPS_SHOW_MS) {
    rps = RPS_OFF;
  }
}

void centerText(const char *t, int size, int y) {
  oled.setTextSize(size);
  oled.setCursor(max(0, (128 - (int)strlen(t) * 6 * size) / 2), y);
  oled.print(t);
}

void drawRpsIcon(int k) {
  const uint16_t W = SSD1306_WHITE, B = SSD1306_BLACK;
  if (k == 0) {                                  // pedra
    oled.fillRoundRect(40, 22, 48, 38, 16, W);
    oled.fillCircle(55, 34, 3, B); oled.fillCircle(72, 44, 4, B); oled.fillCircle(59, 51, 2, B);
  } else if (k == 1) {                           // papel com a ponta dobrada
    oled.fillRect(46, 19, 36, 44, W);
    oled.fillTriangle(72, 19, 82, 19, 82, 29, B);
    oled.drawLine(72, 19, 82, 29, W);
    for (int y = 30; y <= 56; y += 7) oled.drawFastHLine(51, y, 24, B);
  } else {                                       // tesoura
    for (int d = -1; d <= 1; d++) {
      oled.drawLine(53 + d, 47, 80 + d, 19, W);
      oled.drawLine(75 + d, 47, 48 + d, 19, W);
    }
    oled.drawCircle(49, 54, 8, W); oled.drawCircle(49, 54, 7, W);
    oled.drawCircle(79, 54, 8, W); oled.drawCircle(79, 54, 7, W);
  }
}

void drawRps() {
  oled.clearDisplay();
  oled.setTextColor(SSD1306_WHITE);
  if (rps == RPS_COUNT) {
    centerText("PEDRA PAPEL TESOURA", 1, 4);
    char n[2] = { char('3' - constrain(rpsStep, 0, 2)), 0 };
    centerText(n, 4, 25);
  } else if (rps == RPS_REVEAL) {
    centerText(RPS_UP[rpsPick], 2, 0);           // nome na faixa amarela
    drawRpsIcon(rpsPick);                        // desenho na azul
  } else {
    char pl[24], vs[24];
    snprintf(pl, sizeof(pl), "DRIKA %d x %d VOCE", scoreDrika, scoreVoce);
    snprintf(vs, sizeof(vs), "%s x %s", RPS_UP[rpsPick], RPS_UP[rpsUser]);
    centerText(pl, 1, 4);
    centerText(vs, 1, 22);
    centerText(rpsOutcome > 0 ? "GANHEI!" : rpsOutcome < 0 ? "PERDI!" : "EMPATE", 2, 40);
  }
  oled.display();
}

float pingCm() {                               // -1 = sem eco
  digitalWrite(US_TRIG, LOW);  delayMicroseconds(3);
  digitalWrite(US_TRIG, HIGH); delayMicroseconds(10);
  digitalWrite(US_TRIG, LOW);
  unsigned long us = pulseIn(US_ECHO, HIGH, 25000);   // 25ms ~ 4m
  return us ? us / 58.3f : -1;
}

float medianOf(float *v, int n) {
  float t[9];
  for (int i = 0; i < n; i++) t[i] = v[i];
  for (int i = 1; i < n; i++)
    for (int j = i; j > 0 && t[j - 1] > t[j]; j--) { float x = t[j]; t[j] = t[j - 1]; t[j - 1] = x; }
  return t[n / 2];
}

// % cheio: 0 no fundo (medida vazia), 100 na borda
int cupPercent(float dist, float empty, float depth) {
  return (int)((empty - dist) * 100.0f / depth);
}

// mede o copo vazio. Retorna nullptr se deu certo, senao o motivo
const char *cupStart() {
  float v[9]; int n = 0;
  for (int i = 0; i < 12 && n < 9; i++) {
    float d = pingCm();
    if (d > 0) v[n++] = d;
    delay(35);
  }
  if (n < 5) return "sensor sem eco: confira a ligacao do HC-SR04";
  float empty = medianOf(v, n);
  if (empty > 40)                    return "nao vejo copo embaixo do sensor";
  if (empty - CUP_MOUNT_CM < 3.0f)   return "copo muito raso ou sensor muito perto";
  cupEmpty = empty; cupDepth = empty - CUP_MOUNT_CM;
  cupN = 0; cupPct = 0; cupHits = 0;
  cup = CUP_FILL; tCup = millis(); tAnsw = 0; tTouch = millis();
  setMood(CURIOSO); holdUntil = millis() + 3000;
  return nullptr;
}

void cupTick() {
  if (cup == CUP_OFF) return;
  uint32_t now = millis();
  if ((cup == CUP_FULL || cup == CUP_OVER) && now - tCup > 20000) { cup = CUP_OFF; return; }
  if (now - tCup > CUP_TIMEOUT) { cup = CUP_OFF; return; }

  if (now - tCupPing >= 70) {                  // um ping por vez: a cara nao engasga
    tCupPing = now;
    float d = pingCm();
    if (d > 0) {
      cupRing[cupN % 5] = d; cupN++;
      if (cupN >= 5) {
        cupPct = constrain(cupPercent(medianOf(cupRing, 5), cupEmpty, cupDepth), 0, 120);
        int lim = (cup == CUP_FILL) ? CUP_FULL_PCT : CUP_OVER_PCT;
        cupHits = (cupPct >= lim) ? cupHits + 1 : 0;
        if (cup == CUP_FILL && cupHits >= CUP_CONFIRM) {
          cup = CUP_FULL; tCup = now; cupHits = 0; tTouch = now;
          setMood(FELIZ); holdUntil = now + 8000;
          tone(SPK, 1568, 450);
        } else if (cup == CUP_FULL && cupHits >= CUP_CONFIRM) {
          cup = CUP_OVER; tCup = now; tTouch = now;
          setMood(SURPRESO); holdUntil = now + 8000;
        }
      }
    }
  }

  // bipe de sensor de re: mais agudo e mais rapido conforme enche
  if (cup == CUP_FILL && cupN >= 5) {
    uint32_t gap = max(90, 900 - cupPct * 9);
    if (now - tCupBeep >= gap) { tCupBeep = now; tone(SPK, 600 + cupPct * 8, 40); }
  } else if (cup == CUP_OVER && now - tCup < 1500 && now - tCupBeep >= 120) {
    tCupBeep = now; tone(SPK, 2000, 60);
  }
}

void drawCup() {
  oled.clearDisplay();
  oled.setTextColor(SSD1306_WHITE);
  char t[16];
  if (cup == CUP_FULL)      snprintf(t, sizeof(t), "CHEIO!");
  else if (cup == CUP_OVER) snprintf(t, sizeof(t), "PARA!");
  else                      snprintf(t, sizeof(t), "COPO %d%%", min(cupPct, 100));
  centerText(t, 2, 0);                         // faixa amarela

  const int x0 = 44, x1 = 84, top = 19, bot = 62;     // copo na faixa azul
  int h = (bot - top - 2) * constrain(cupPct, 0, 100) / 100;
  oled.fillRect(x0 + 3, bot - 1 - h, x1 - x0 - 5, h, SSD1306_WHITE);
  oled.drawFastVLine(x0, top, bot - top, SSD1306_WHITE);  oled.drawFastVLine(x0 + 1, top, bot - top, SSD1306_WHITE);
  oled.drawFastVLine(x1, top, bot - top, SSD1306_WHITE);  oled.drawFastVLine(x1 - 1, top, bot - top, SSD1306_WHITE);
  oled.drawFastHLine(x0, bot, x1 - x0 + 1, SSD1306_WHITE); oled.drawFastHLine(x0, bot - 1, x1 - x0 + 1, SSD1306_WHITE);
  int lim = bot - 1 - (bot - top - 2) * CUP_FULL_PCT / 100;   // marca do "cheio"
  for (int x = x0 - 6; x < x0 - 1; x += 2) oled.drawPixel(x, lim, SSD1306_WHITE);
  for (int x = x1 + 2; x < x1 + 7; x += 2) oled.drawPixel(x, lim, SSD1306_WHITE);
  oled.display();
}

void rpsReply(const char *err) {
  JsonDocument d;
  d["fase"] = rps == RPS_COUNT ? "contagem" : rps == RPS_REVEAL ? "revelado"
            : rps == RPS_RESULT ? "resultado" : "parado";
  if (rps == RPS_REVEAL || rps == RPS_RESULT) d["drika"] = RPS_NAME[rpsPick];   // segredo ate o "ja"
  if (rps == RPS_RESULT) {
    d["voce"] = RPS_NAME[rpsUser];
    d["resultado"] = rpsOutcome > 0 ? "drika ganhou" : rpsOutcome < 0 ? "voce ganhou" : "empate";
  }
  d["placar"] = String("drika ") + scoreDrika + " x " + scoreVoce + " voce";
  if (err) d["erro"] = err;
  String o; serializeJson(d, o);
  web.send(200, "application/json", o);
}

void drawText(const String &s) {
  oled.clearDisplay();
  oled.setTextColor(SSD1306_WHITE);
  oled.setTextSize(1);

  String lines[7];
  int n = 0, start = 0;
  while (start < (int)s.length() && n < 7) {          // quebra por palavra, 21 col
    int end = min((int)s.length(), start + 21);
    if (end < (int)s.length()) {
      int sp = s.lastIndexOf(' ', end);
      if (sp > start) end = sp;
    }
    lines[n++] = s.substring(start, end);
    start = end;
    while (start < (int)s.length() && s[start] == ' ') start++;
  }

  if (n > 4) n = 4;                              // cabem 4 linhas no azul
  int y = FACE_TOP + max(0, (64 - FACE_TOP - n * 11) / 2);
  for (int i = 0; i < n; i++) {
    oled.setCursor(max(0, (128 - (int)lines[i].length() * 6) / 2), y + i * 11);
    oled.print(lines[i]);
  }
  oled.display();
}

void sendState() {
  JsonDocument d;
  d["mood"] = MOOD_NAME[mood];
  d["think"] = thinking;
  d["ans"] = answer;
  d["cup"] = cup == CUP_FILL ? "enchendo" : cup == CUP_FULL ? "cheio" : cup == CUP_OVER ? "transbordando" : "";
  d["pct"] = cupPct;
  String out;
  serializeJson(d, out);
  web.send(200, "application/json", out);
}

void setup() {
  if (PIN_G >= 0) pinMode(PIN_G, OUTPUT);
  pinMode(PIN_Y, OUTPUT); pinMode(PIN_R, OUTPUT);
  pinMode(US_TRIG, OUTPUT); digitalWrite(US_TRIG, LOW);
  pinMode(US_ECHO, INPUT);
  pinMode(BTN, INPUT_PULLUP);
  pinMode(MIC, INPUT_PULLUP);
  attachInterrupt(digitalPinToInterrupt(MIC), onMicEdge, CHANGE);
  Wire.begin();
  Wire.setClock(400000);
  Serial.begin(115200);
  oled.begin(SSD1306_SWITCHCAPVCC, SSD_ADDR);
  oled.clearDisplay(); oled.setTextColor(SSD1306_WHITE);
  oled.setCursor(0, 0); oled.print(F("acordando...")); oled.display();

  WiFi.mode(WIFI_STA);
  WiFi.setSleep(false);
  // rede salva pela pagina /wifi tem prioridade; senao, a do secrets.h
  prefs.begin("drika", true);
  String wifiSalvo = prefs.getString("wifiSsid", "");
  String wifiSenha = prefs.getString("wifiPass", "");
  prefs.end();
  if (wifiSalvo.length())
    WiFi.begin(wifiSalvo.c_str(), wifiSenha.c_str());
  else
    WiFi.begin(WIFI_SSID, WIFI_PASS);
  Serial.printf("conectando em %s", WIFI_SSID);
  uint32_t t = millis();
  while (WiFi.status() != WL_CONNECTED && millis() - t < 25000) {
    delay(400);
    Serial.print(".");
  }
  Serial.println();
  if (WiFi.status() != WL_CONNECTED) {
    // status 1 = rede nao encontrada (tipico de 5GHz), 4 = senha recusada
    Serial.printf("FALHOU, status=%d\n", WiFi.status());
    Serial.println("redes 2.4GHz que o ESP32 enxerga daqui:");
    int n = WiFi.scanNetworks();
    for (int i = 0; i < n; i++)
      Serial.printf("  %-28s %4d dBm  ch%d\n", WiFi.SSID(i).c_str(),
                    WiFi.RSSI(i), WiFi.channel(i));
    if (n == 0) Serial.println("  (nenhuma)");
  }
  if (WiFi.status() == WL_CONNECTED) {
    IPAddress gw = WiFi.gatewayIP();
    IPAddress fixed(gw[0], gw[1], gw[2], 201);
    // DNS explicito: sem isso, fixar o IP deixa o ESP32 sem resolver dominio nenhum
    WiFi.config(fixed, gw, WiFi.subnetMask(), IPAddress(8, 8, 8, 8), gw);
    delay(300);
    myIP = WiFi.localIP().toString();
    MDNS.begin("drika");   // abre como http://drika.local, sem precisar do IP
    configTime(-3 * 3600, 0, "pool.ntp.org", "a.st1.ntp.br");

    Serial.printf("IP %s  gw %s  dns %s\n", myIP.c_str(),
                  WiFi.gatewayIP().toString().c_str(), WiFi.dnsIP().toString().c_str());
    IPAddress probe;
    Serial.printf("DNS api.openai.com -> %s\n",
                  WiFi.hostByName("api.openai.com", probe) ? probe.toString().c_str() : "FALHOU");
    Serial.printf("heap livre: %u bytes\n", ESP.getFreeHeap());
  } else {
    // sem a rede conhecida: abre hotspot proprio pra configurar outro Wi-Fi
    WiFi.mode(WIFI_AP);
    WiFi.softAP("Drika-Config", "12345678");
    myIP = WiFi.softAPIP().toString();     // 192.168.4.1
  }

  oled.clearDisplay(); oled.setTextSize(1);
  oled.setCursor(0, 20); oled.print(F("abra no celular:"));
  oled.setTextSize(2); oled.setCursor(0, 36); oled.print(myIP);
  oled.display();
  delay(3000);

  prefs.begin("drika", true);
  caixaAlvo = prefs.getString("caixaAlvo", "");
  prefs.end();
  if (caixaAlvo.length()) caixaStart();

  web.on("/",      []() { web.send_P(200, "text/html", PAGE); });
  web.on("/wifi", []() {
    int n = WiFi.scanNetworks();
    String h = "<meta charset=utf-8><meta name=viewport content='width=device-width,initial-scale=1'>"
      "<body style='background:#111;color:#eee;font-family:system-ui;padding:20px'>"
      "<h2>Wi-Fi da Drika</h2><p>Escolhe a rede (2.4GHz), digita a senha e salva. "
      "Ela reinicia e conecta nela. Pra voltar pra casa, ela tenta a rede salva; "
      "se nao achar, abre o hotspot Drika-Config de novo.</p>";
    for (int i = 0; i < n; i++) {
      String ssid = WiFi.SSID(i);
      h += "<form action=/wifi/save method=get style='margin:10px 0'>"
           "<b>" + ssid + "</b> (" + String(WiFi.RSSI(i)) + " dBm)<br>"
           "<input type=hidden name=ssid value='" + ssid + "'>"
           "<input name=pass type=password placeholder=senha style='padding:12px;border-radius:10px;border:0;width:65%'>"
           "<button style='padding:12px 18px;border-radius:10px;border:0;background:#a855f7;color:#fff'>Salvar</button></form>";
    }
    if (n == 0) h += "<p>Nenhuma rede encontrada. Recarrega a pagina.</p>";
    web.send(200, "text/html", h);
  });
  web.on("/wifi/save", []() {
    prefs.begin("drika", false);
    prefs.putString("wifiSsid", web.arg("ssid"));
    prefs.putString("wifiPass", web.arg("pass"));
    prefs.end();
    web.send(200, "text/html", "<meta charset=utf-8><body style='background:#111;color:#eee;font-family:system-ui;padding:20px'>"
      "<h2>Salvo!</h2><p>A Drika vai reiniciar e conectar nessa rede. "
      "Depois procura o IP dela no roteador ou usa o IP que aparecer no OLED.</p>");
    delay(800);
    ESP.restart();
  });
  web.on("/state", sendState);
  web.on("/dgkey", []() { web.send(200, "text/plain", DEEPGRAM_KEY); });
  web.on("/cfg", []() {                    // tudo que o voice agent do celular precisa
    JsonDocument d;
    d["dg"] = DEEPGRAM_KEY; d["oa"] = OPENAI_KEY;
    d["bridge"] = "http://" BRIDGE_PC_IP ":8765"; d["btoken"] = BRIDGE_TOKEN;
    prefs.begin("drika", true);
    d["tvip"] = prefs.getString("tvIp", "");
    d["tvtoken"] = prefs.getString("tvToken", "");
    prefs.end();
    d["lat"] = LAT; d["lon"] = LON; d["city"] = CIDADE;
    String o; serializeJson(d, o);
    web.send(200, "application/json", o);
  });
  web.on("/show", []() {                   // o agente manda texto + cara para o display
    answer = web.arg("t");
    setMood((Mood)constrain(web.arg("m").toInt(), 0, NMOODS - 1));
    tAnsw = millis();                      // anima ANIM_MS, depois mostra o texto
    tTouch = millis();
    web.send(200, "text/plain", "ok");
  });
  web.on("/arm", []() {
    String a = web.arg("a");
    if (a == "wave")       { armStart(WAVE);  setMood(FELIZ); }
    else if (a == "spin")  { armStart(SPIN);  setMood(SURPRESO); }
    else if (a == "dance") { armStart(DANCE); setMood(FELIZ); }
    else if (a == "stop")  { armSeq = nullptr; armWrite(0); }
    tTouch = millis();
    web.send(200, "text/plain", "ok");
  });
  web.on("/spk", []() {                    // agente comecou a responder
    if (mood == PENSANDO) setMood(FELIZ);
    tTouch = millis();
    web.send(200, "text/plain", "ok");
  });
  web.on("/dgurl", []() { web.send(200, "text/plain", DEEPGRAM_URL); });
  web.on("/mood",  []() {
    // w=1: troca "fraca" (ouvindo/pensando) - ignorada se o usuario pediu uma expressao
    if (web.hasArg("w") && millis() < holdUntil) { sendState(); return; }
    int m = constrain(web.arg("m").toInt(), 0, NMOODS - 1);
    setMood((Mood)m); tTouch = millis(); tReact = 0; tAnsw = 0;
    if (web.hasArg("hold")) holdUntil = millis() + constrain(web.arg("hold").toInt(), 0, 60000);
    sendState();
  });
  web.on("/cup", []() {
    const char *err = nullptr;
    if (web.arg("a") == "start") err = cupStart();
    else { cup = CUP_OFF; }
    JsonDocument d;
    d["ok"] = err == nullptr;
    if (err) d["erro"] = err;
    else if (cup != CUP_OFF) d["profundidade_cm"] = round(cupDepth * 10) / 10.0;
    String o; serializeJson(d, o);
    web.send(200, "application/json", o);
  });
  web.on("/rps", []() {
    String a = web.arg("a");
    uint32_t now = millis();
    const char *err = nullptr;
    if (a == "start") {
      rpsPick = esp_random() % 3;                // sorteia ANTES da contagem
      rps = RPS_COUNT; tRps = now; rpsStep = -1;
      tAnsw = 0; tTouch = now;
      armStart(SHAKE);
    } else if (a == "play") {
      int u = -1;
      for (int i = 0; i < 3; i++) if (web.arg("u") == RPS_NAME[i]) u = i;
      if (rps != RPS_REVEAL)  err = "nao tem rodada esperando jogada";
      else if (u < 0)         err = "jogada invalida";
      else {
        rpsUser = u;
        int j = rpsJudge(rpsPick, u);
        rpsOutcome = j == 0 ? 0 : j == 1 ? 1 : -1;
        if (rpsOutcome > 0) { scoreDrika++; setMood(FELIZ);    armStart(DANCE); tone(SPK, 1500, 200); }
        if (rpsOutcome < 0) { scoreVoce++;  setMood(TRISTE);   tone(SPK, 300, 400); }
        if (rpsOutcome == 0){               setMood(SURPRESO); tone(SPK, 900, 150); }
        holdUntil = now + RPS_SHOW_MS;
        rps = RPS_RESULT; tRps = now; tTouch = now;
      }
    } else if (a == "reset") {
      scoreDrika = scoreVoce = 0;
    }
    rpsReply(err);
  });
  web.on("/light", []() {                 // c = verde | amarelo | vermelho | todas | apagar | auto
    String c = web.arg("c");
    lightBlink = web.arg("b") == "1";
    if      (c == "verde")    lightMask = 1;
    else if (c == "amarelo")  lightMask = 2;
    else if (c == "vermelho") lightMask = 4;
    else if (c == "todas")    lightMask = 7;
    else if (c == "apagar")   lightMask = 0;
    else                    { lightMask = -1; lightBlink = false; }
    tTouch = millis();
    web.send(200, "text/plain", "ok");
  });
  web.on("/talk",  []() {                  // o celular avisa enquanto a voz esta tocando
    talkUntil = web.arg("on") == "1" ? millis() + 1800 : 0;
    tTouch = millis();
    web.send(200, "text/plain", "ok");
  });
  web.on("/ask",   []() {
    if (!thinking && !askPending) {
      pendingQ = web.arg("q");
      lastQ = pendingQ;
      answer = "";
      answerReady = false;
      askPending = true;
      tTouch = millis();
      tAnsw = 0;
      setMood(PENSANDO);
    }
    web.send(200, "application/json", "{\"ok\":1}");
  });

  web.on("/tv/save", []() {
    prefs.begin("drika", false);
    if (web.hasArg("ip")) prefs.putString("tvIp", web.arg("ip"));
    if (web.hasArg("token")) prefs.putString("tvToken", web.arg("token"));
    prefs.end();
    web.send(200, "text/plain", "ok");
  });
  web.on("/bt/state", caixaSendState);
  web.on("/bt/scan", []() { caixaStart(); caixaSendState(); });
  web.on("/bt/test", []() { caixaTomAte = millis() + 2000; web.send(200, "text/plain", "ok"); });
  web.on("/bt/connect", []() {
    caixaAlvo = web.arg("name");
    prefs.begin("drika", false);
    prefs.putString("caixaAlvo", caixaAlvo);
    prefs.end();
    web.send(200, "text/plain", "reiniciando");
    delay(400);
    ESP.restart();  // reconecta do zero ja mirando na caixa escolhida
  });
  web.on("/bt/off", []() {
    prefs.begin("drika", false);
    prefs.remove("caixaAlvo");
    prefs.end();
    web.send(200, "text/plain", "reiniciando");
    delay(400);
    ESP.restart();
  });
  web.begin();

  xTaskCreatePinnedToCore(netTask, "net", 20480, NULL, 1, NULL, 0);

  for (int i = 0; i < NP; i++) cur[i] = LOOKS[NEUTRO][i];
  setMood(NEUTRO);
  tTouch = millis();
}

void loop() {
  web.handleClient();
  uint32_t now = millis();

  static uint32_t lastBtn = 0;
  if (!digitalRead(BTN) && now - lastBtn > 350) {
    lastBtn = now; tTouch = now; tReact = now;
    setMood(FELIZ);
  }

  if (autoMode && !thinking && !tAnsw && now - tReact > REACT_MS
      && micLast && now - micLast < 150) {
    tTouch = now; tReact = now;
    setMood(SURPRESO);
  }

  // chegou resposta: ele reage primeiro, so depois mostra o texto
  if (answerReady) {
    answerReady = false;
    tAnsw = now;
    tTouch = now;
    if (mood == PENSANDO) setMood(FELIZ);
  }

  if (tReact && !tAnsw && now - tReact > REACT_MS) { tReact = 0; setMood(NEUTRO); }
  if (tAnsw && now - tAnsw > ANIM_MS + TEXT_MS) { tAnsw = 0; setMood(NEUTRO); }
  if (mood == PENSANDO && !thinking && !tAnsw && now - tTouch > 10000) setMood(NEUTRO);
  if (mood != SONO && !thinking && !tAnsw && now - tTouch > SLEEP_MS) setMood(SONO);

  playSfx();
  leds();
  armTick();
  rpsTick();
  cupTick();

  if (now - tFrame >= FRAME_MS) {
    tFrame = now;
    bool showing = tAnsw && now - tAnsw > ANIM_MS && answer.length();
    if (rps != RPS_OFF) drawRps(); else if (cup != CUP_OFF) drawCup();
    else if (showing) drawText(answer); else drawFace();
  }
}
