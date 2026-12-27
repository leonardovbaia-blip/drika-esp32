#!/usr/bin/env python3
"""Ponte Drika -> Windows. So executa acoes de uma lista fixa; nunca roda comando livre.

Uso:  py drika_windows.py
Adaptado da ponte do Mac (fabriciowth/drika-esp32, MIT).
"""
import ctypes
import hmac
import json
import base64
import socket
import ssl
import struct
import ctypes.wintypes
import threading
import zlib
import os
import secrets
import subprocess
import time
import webbrowser
from pathlib import Path
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from urllib.parse import parse_qs, quote_plus, urlparse

PORT = 8765
# Dados dela ficam numa pasta fixa, fora da pasta do codigo: atualizar
# a ponte ou o sketch nunca apaga memoria, estado, documento nem config.
DADOS = Path.home() / "Documents" / "Drika"
DADOS.mkdir(parents=True, exist_ok=True)
for _nome in ("ponte_config.json", "memoria_drika.json",
              "estado_drika.json", "documento_atual.json"):
    _velho = Path(__file__).resolve().parent / _nome
    if _velho.exists() and not (DADOS / _nome).exists():
        try:
            (DADOS / _nome).write_bytes(_velho.read_bytes())
        except Exception:
            pass
CONFIG = DADOS / "ponte_config.json"


def load_token():
    if CONFIG.exists():
        try:
            tok = json.loads(CONFIG.read_text(encoding="utf-8")).get("token", "")
            if tok:
                return tok
        except Exception:
            pass
    tok = secrets.token_hex(16)
    try:
        atual = json.loads(CONFIG.read_text(encoding="utf-8"))
    except Exception:
        atual = {}
    atual["token"] = tok
    CONFIG.write_text(json.dumps(atual, ensure_ascii=False, indent=1), encoding="utf-8")
    return tok


TOKEN = load_token()


def load_cfg():
    try:
        return json.loads(CONFIG.read_text(encoding="utf-8"))
    except Exception:
        return {"token": TOKEN}


def save_cfg():
    CFG["token"] = TOKEN
    CONFIG.write_text(json.dumps(CFG, ensure_ascii=False, indent=1), encoding="utf-8")


CFG = load_cfg()
DRIKA_ORIGIN = "http://192.168.0.201"   # so a pagina da Drika pode pedir acoes

APPS = {
    "whatsapp": "WhatsApp",
    "claude": "Claude",
    "vscode": "Visual Studio Code",
    "arduino": "Arduino IDE",
}
SITES = {
    "agenda": "https://calendar.google.com",
    "gmail": "https://mail.google.com",
    "drive": "https://drive.google.com",
    "instagram": "https://www.instagram.com/leon_baia/",
    "youtube": "https://www.youtube.com",
}
# A pagina que o Drika escreve: um arquivo so, sempre o mesmo
PAGE = Path(__file__).resolve().parent / "pagina" / "index.html"
PAGE_URL = f"http://127.0.0.1:{PORT}/pagina"
MAX_HTML = 200_000
version = 0          # muda a cada gravacao; o Chrome recarrega quando muda

RELOAD = (b"<script>setInterval(async()=>{try{const v=await(await fetch('/pagina/v')).text();"
          b"if(window._v&&v!==window._v)location.reload();window._v=v}catch(e){}},700)</script>")

EMPTY = "<!doctype html>\n<html lang=\"pt-BR\">\n<head><meta charset=\"utf-8\"><title>Pagina</title></head>\n<body></body>\n</html>\n"


def page_write(html):
    global version
    if not isinstance(html, str) or not html.strip():
        raise ValueError("html vazio")
    if len(html) > MAX_HTML:
        raise ValueError("html grande demais")
    PAGE.parent.mkdir(exist_ok=True)
    PAGE.write_text(html, encoding="utf-8")
    version += 1


def page_read():
    return PAGE.read_text(encoding="utf-8") if PAGE.exists() else EMPTY


# ---- WhatsApp: escreve no chat aberto. Envio so com rascunho valido. ----
WA_MAX = 1000
WA_TTL = 120                      # rascunho vale 2 min
draft = {"id": None, "at": 0.0}

# o texto nunca vira comando: vai pela area de transferencia (sem injecao, aceita acento)
CF_UNICODETEXT = 13
GMEM_MOVEABLE = 0x0002
VK_CONTROL, VK_V, VK_A, VK_RETURN, VK_BACK = 0x11, 0x56, 0x41, 0x0D, 0x08
KEYEVENTF_KEYUP = 0x0002


def _clip_signatures(u32, k32):
    # Python 64 bits: sem isso os ponteiros sao truncados e da access violation
    u32.GetClipboardData.restype = ctypes.c_void_p
    u32.SetClipboardData.argtypes = [ctypes.c_uint, ctypes.c_void_p]
    k32.GlobalAlloc.restype = ctypes.c_void_p
    k32.GlobalLock.restype = ctypes.c_void_p
    k32.GlobalLock.argtypes = [ctypes.c_void_p]
    k32.GlobalUnlock.argtypes = [ctypes.c_void_p]


def clip_get():
    u32, k32 = ctypes.windll.user32, ctypes.windll.kernel32
    _clip_signatures(u32, k32)
    if not u32.OpenClipboard(None):
        return ""
    try:
        h = u32.GetClipboardData(CF_UNICODETEXT)
        if not h:
            return ""
        ptr = k32.GlobalLock(h)
        try:
            return ctypes.wstring_at(ptr)
        finally:
            k32.GlobalUnlock(h)
    finally:
        u32.CloseClipboard()


def clip_set(text):
    u32, k32 = ctypes.windll.user32, ctypes.windll.kernel32
    _clip_signatures(u32, k32)
    data = text.encode("utf-16-le") + b"\x00\x00"
    h = k32.GlobalAlloc(GMEM_MOVEABLE, len(data))
    ptr = k32.GlobalLock(h)
    ctypes.memmove(ptr, data, len(data))
    k32.GlobalUnlock(h)
    if not u32.OpenClipboard(None):
        raise RuntimeError("nao consegui abrir a area de transferencia")
    try:
        u32.EmptyClipboard()
        u32.SetClipboardData(CF_UNICODETEXT, h)
    finally:
        u32.CloseClipboard()


def focus_window(needle):
    u32 = ctypes.windll.user32
    found = []

    @ctypes.WINFUNCTYPE(ctypes.c_bool, ctypes.c_void_p, ctypes.c_void_p)
    def cb(hwnd, _):
        if u32.IsWindowVisible(hwnd):
            n = u32.GetWindowTextLengthW(hwnd)
            if n:
                buf = ctypes.create_unicode_buffer(n + 1)
                u32.GetWindowTextW(hwnd, buf, n + 1)
                if needle in buf.value.lower():
                    found.append(hwnd)
                    return False
        return True

    u32.EnumWindows(cb, None)
    if not found:
        return False
    # so restaura se estiver minimizada; senao so traz pra frente
    # (restaurar janela maximizada faz ela encolher na tela)
    if u32.IsIconic(found[0]):
        u32.ShowWindow(found[0], 9)
    else:
        u32.ShowWindow(found[0], 5)
    u32.SetForegroundWindow(found[0])
    return True


def navigate_current(url):
    """Navega na aba atual do Chrome em vez de abrir aba nova."""
    if focus_window("chrome"):
        time.sleep(0.4)
        try:
            old = clip_get()
        except Exception:
            old = ""
        clip_set(url)
        try:
            key(0x11, 0x4C)  # Ctrl+L
            time.sleep(0.25)
            key(0x11, 0x56)  # Ctrl+V
            time.sleep(0.15)
            key(0x0D)        # Enter
        finally:
            time.sleep(0.3)
            clip_set(old)
        return True
    # forca o Chrome (o padrao do Windows costuma ser o Edge)
    for chrome in (r"C:\Program Files\Google\Chrome\Application\chrome.exe",
                   r"C:\Program Files (x86)\Google\Chrome\Application\chrome.exe",
                   str(Path.home() / "AppData/Local/Google/Chrome/Application/chrome.exe")):
        if Path(chrome).exists():
            subprocess.Popen([chrome, url])
            return True
    webbrowser.open(url)
    return False


def focus_whatsapp():
    """Traz a janela do WhatsApp pra frente. Retorna True se achou."""
    u32 = ctypes.windll.user32
    found = []

    @ctypes.WINFUNCTYPE(ctypes.c_bool, ctypes.c_void_p, ctypes.c_void_p)
    def cb(hwnd, _):
        if u32.IsWindowVisible(hwnd):
            n = u32.GetWindowTextLengthW(hwnd)
            if n:
                buf = ctypes.create_unicode_buffer(n + 1)
                u32.GetWindowTextW(hwnd, buf, n + 1)
                if "whatsapp" in buf.value.lower():
                    found.append(hwnd)
                    return False
        return True

    u32.EnumWindows(cb, None)
    if not found:
        return False
    u32.ShowWindow(found[0], 9)  # SW_RESTORE
    u32.SetForegroundWindow(found[0])
    return True


def key(*vks):
    u32 = ctypes.windll.user32
    for vk in vks:
        u32.keybd_event(vk, 0, 0, 0)
    for vk in reversed(vks):
        u32.keybd_event(vk, 0, KEYEVENTF_KEYUP, 0)


def wa_focus_or_open():
    if not focus_whatsapp():
        os.startfile("whatsapp://")
        time.sleep(2.5)
        focus_whatsapp()
    time.sleep(0.7)


def wa_draft(text):
    if not isinstance(text, str) or not text.strip():
        raise ValueError("mensagem vazia")
    if len(text) > WA_MAX:
        raise ValueError("mensagem longa demais")
    old = clip_get()
    clip_set(text)
    try:
        wa_focus_or_open()
        key(VK_CONTROL, VK_V)
    finally:
        time.sleep(0.3)
        clip_set(old)             # devolve o que voce tinha copiado
    draft["id"], draft["at"] = secrets.token_hex(4), time.time()
    return draft["id"]


def wa_send(draft_id):
    if not draft["id"] or draft_id != draft["id"]:
        raise ValueError("nao ha rascunho com esse id: escreva o rascunho antes")
    if time.time() - draft["at"] > WA_TTL:
        draft["id"] = None
        raise ValueError("rascunho expirou: escreva de novo")
    draft["id"] = None            # um rascunho envia uma vez so
    wa_focus_or_open()
    key(VK_RETURN)


def wa_cancel():
    draft["id"] = None
    wa_focus_or_open()
    key(VK_CONTROL, VK_A)
    time.sleep(0.2)
    key(VK_BACK)


SEARCH = {
    "google": "https://www.google.com/search?q=",
    "youtube": "https://www.youtube.com/results?search_query=",
}


APP_OPEN = {
    "whatsapp": lambda: os.startfile("whatsapp://"),
    "claude": lambda: os.startfile("claude://"),
    "vscode": lambda: subprocess.Popen(["cmd", "/c", "start", "", "code"], shell=False),
    "arduino": lambda: subprocess.Popen(["cmd", "/c", "start", "", "Arduino IDE"], shell=False),
}


def plan(path, qs):
    """Traduz o pedido numa acao da lista fixa. Retorna (funcao, descricao)."""
    if path == "/open":
        t = qs.get("t", [""])[0]
        if t in APP_OPEN:
            return APP_OPEN[t], f"app {APPS[t]}"
        if t in SITES:
            url = SITES[t]
            return (lambda u=url: webbrowser.open(u)), f"site {t}"
        raise ValueError(f"alvo desconhecido: {t}")
    if path == "/page/open":
        where = qs.get("where", [""])[0]
        if not PAGE.exists():
            page_write(EMPTY)
        if where == "vscode":
            return (lambda: subprocess.Popen(["cmd", "/c", "start", "", "code", str(PAGE)], shell=False)), "pagina no VS Code"
        if where == "chrome":
            return (lambda: webbrowser.open(PAGE_URL)), "pagina no Chrome"
        raise ValueError(f"onde abrir? {where}")
    if path == "/search":
        site, q = qs.get("site", [""])[0], qs.get("q", [""])[0].strip()
        if site not in SEARCH:
            raise ValueError(f"busca desconhecida: {site}")
        if not q or len(q) > 200:
            raise ValueError("busca vazia ou longa demais")
        url = SEARCH[site] + quote_plus(q)
        return (lambda u=url: webbrowser.open(u)), f"busca {site}: {q}"
    raise ValueError("rota desconhecida")


# ---- TV Samsung (Tizen): controle pela rede via WebSocket seguro (porta 8002) ----
def cfg_load():
    try:
        return json.loads(CONFIG.read_text(encoding="utf-8"))
    except Exception:
        return {}


def cfg_save(**kw):
    d = cfg_load()
    d.update(kw)
    CONFIG.write_text(json.dumps(d), encoding="utf-8")
    return d


def _ws_recv(sock):
    def recvn(n):
        buf = b""
        while len(buf) < n:
            chunk = sock.recv(n - len(buf))
            if not chunk:
                raise ConnectionError("TV fechou a conexao")
            buf += chunk
        return buf
    head = recvn(2)
    ln = head[1] & 0x7F
    if ln == 126:
        ln = struct.unpack(">H", recvn(2))[0]
    elif ln == 127:
        ln = struct.unpack(">Q", recvn(8))[0]
    if head[1] & 0x80:
        mask = recvn(4)
        data = bytes(b ^ mask[i % 4] for i, b in enumerate(recvn(ln)))
    else:
        data = recvn(ln)
    return head[0] & 0x0F, data


def _ws_send(sock, text):
    data = text.encode()
    mask = os.urandom(4)
    ln = len(data)
    if ln < 126:
        head = bytes([0x81, 0x80 | ln])
    elif ln < 65536:
        head = bytes([0x81, 0xFE]) + struct.pack(">H", ln)
    else:
        head = bytes([0x81, 0xFF]) + struct.pack(">Q", ln)
    masked = bytes(b ^ mask[i % 4] for i, b in enumerate(data))
    sock.sendall(head + mask + masked)


TV_KEYS = {"KEY_POWER", "KEY_MUTE", "KEY_VOLUP", "KEY_VOLDOWN", "KEY_HOME",
           "KEY_RETURN", "KEY_PAUSE", "KEY_PLAY", "KEY_ENTER", "KEY_UP",
           "KEY_DOWN", "KEY_LEFT", "KEY_RIGHT", "KEY_CHUP", "KEY_CHDOWN",
           "KEY_SOURCE", "KEY_MENU", "KEY_EXIT", "KEY_INFO", "KEY_GUIDE",
           "KEY_0", "KEY_1", "KEY_2", "KEY_3", "KEY_4", "KEY_5", "KEY_6",
           "KEY_7", "KEY_8", "KEY_9", "KEY_HDMI", "KEY_TV", "KEY_PMODE",
           "KEY_SMODE", "KEY_REWIND", "KEY_FF", "KEY_STOP", "KEY_REC"}
# YouTube, Netflix, Prime Video, Disney+, Globoplay, Spotify, HBO Max
TV_APPS = {"111299001912", "11101200001", "3201512006785", "3201901017640",
           "3201606009684", "3201606007241", "3201601007230"}



_tv_sock = None
_tv_lock = threading.Lock()
_tv_ready = threading.Event()


def _tv_connect():
    """Abre o WebSocket com a TV e mantem aberto. Retorna o socket pronto."""
    global _tv_sock
    cfg = cfg_load()
    ip = cfg.get("tv_ip", "")
    if not ip:
        raise ValueError("IP da TV nao salvo")
    name = base64.b64encode(b"Drika").decode()
    path = f"/api/v2/channels/samsung.remote.control?name={name}"
    if cfg.get("tv_token"):
        path += f"&token={cfg['tv_token']}"
    ctx = ssl._create_unverified_context()
    raw = socket.create_connection((ip, 8002), timeout=8)
    sock = ctx.wrap_socket(raw, server_hostname=ip)
    wskey = base64.b64encode(os.urandom(16)).decode()
    sock.sendall((f"GET {path} HTTP/1.1\r\nHost: {ip}:8002\r\n"
                  "Upgrade: websocket\r\nConnection: Upgrade\r\n"
                  f"Sec-WebSocket-Key: {wskey}\r\nSec-WebSocket-Version: 13\r\n\r\n").encode())
    resp = b""
    while b"\r\n\r\n" not in resp:
        chunk = sock.recv(4096)
        if not chunk:
            break
        resp += chunk
    if b"101" not in resp.split(b"\r\n")[0]:
        sock.close()
        raise ConnectionError("TV recusou a conexao")
    sock.settimeout(25)  # tempo pra autorizar na tela na primeira vez
    while True:
        opcode, data = _ws_recv(sock)
        if opcode == 8:
            sock.close()
            raise ConnectionError("TV encerrou (autorizacao negada?)")
        if opcode != 1:
            continue
        msg = json.loads(data.decode(errors="ignore") or "{}")
        if msg.get("event") == "ms.channel.connect":
            tok = (msg.get("data") or {}).get("token")
            if tok:
                cfg_save(tv_token=tok)
            break
        if msg.get("event") == "ms.channel.unauthorized":
            sock.close()
            raise ConnectionError("autorizacao negada na TV")
    sock.settimeout(None)
    _tv_sock = sock
    _tv_ready.set()
    print("-> TV conectada (conexao mantida aberta)")
    threading.Thread(target=_tv_reader, args=(sock,), daemon=True).start()
    return sock


def _tv_reader(sock):
    """Le eventos da TV e mantem a conexao viva; reconecta se cair."""
    global _tv_sock
    try:
        while True:
            opcode, data = _ws_recv(sock)
            if opcode == 8:
                break
            if opcode == 9:  # ping -> pong
                _ws_send(sock, "")
    except Exception:
        pass
    if _tv_sock is sock:
        _tv_sock = None
        _tv_ready.clear()
        print("-> TV desconectou; vou reconectar quando pedirem")


def tv_ensure():
    if _tv_sock is not None and _tv_ready.is_set():
        return _tv_sock
    with _tv_lock:
        if _tv_sock is not None and _tv_ready.is_set():
            return _tv_sock
        return _tv_connect()


def tv_key(key):
    if key not in TV_KEYS:
        raise ValueError("tecla nao permitida")
    msg = json.dumps({"method": "ms.remote.control", "params": {
        "Cmd": "Click", "DataOfCmd": key, "Option": "false",
        "TypeOfRemote": "SendRemoteKey"}})
    for tentativa in (1, 2):
        try:
            sock = tv_ensure()
            with _tv_lock:
                _ws_send(sock, msg)
            return
        except Exception:
            global _tv_sock
            _tv_sock = None
            _tv_ready.clear()
            if tentativa == 2:
                raise
            time.sleep(1)


def tv_app(app_id):
    if app_id not in TV_APPS:
        raise ValueError("app nao permitido")
    cfg = cfg_load()
    ip = cfg.get("tv_ip", "")
    if not ip:
        raise ValueError("IP da TV nao salvo")
    import urllib.request
    req = urllib.request.Request(f"http://{ip}:8001/api/v2/applications/{app_id}",
                                 data=b"", method="POST")
    with urllib.request.urlopen(req, timeout=8) as r:
        return r.status


def _tv_try():
    try:
        tv_ensure()
    except Exception as e:
        print("-> TV ainda nao conectou:", e)


# ---- controle amplo do PC (acoes nomeadas; nada de comando livre) ----
VK = {"enter": 0x0D, "esc": 0x1B, "tab": 0x09, "space": 0x20, "backspace": 0x08,
      "delete": 0x2E, "up": 0x26, "down": 0x28, "left": 0x25, "right": 0x27,
      "home": 0x24, "end": 0x23, "pageup": 0x21, "pagedown": 0x22,
      "f5": 0x74, "f11": 0x7A, "ctrl": 0x11, "alt": 0x12, "shift": 0x10,
      "win": 0x5B, "l": 0x4C, "t": 0x54, "w": 0x57, "r": 0x52, "d": 0x44,
      "e": 0x45, "a": 0x41, "c": 0x43, "v": 0x56, "x": 0x58, "z": 0x5A,
      "s": 0x53, "f": 0x46, "p": 0x50, "n": 0x4E,
      "volup": 0xAF, "voldown": 0xAE, "mute": 0xAD,
      "playpause": 0xB3, "next": 0xB0, "prev": 0xB1, "stop": 0xB2}
SETTINGS = {"geral": "ms-settings:", "wifi": "ms-settings:network-wifi",
            "bluetooth": "ms-settings:bluetooth", "som": "ms-settings:sound",
            "tela": "ms-settings:display", "apps": "ms-settings:appsfeatures",
            "energia": "ms-settings:powersleep", "windows_update": "ms-settings:windowsupdate"}


def pc_action(body):
    action = body.get("action", "")
    text = (body.get("text") or "").strip()
    if action in ("shutdown", "restart", "sleep"):
        if body.get("confirm") is not True:
            raise ValueError("precisa confirmar antes")
        if action == "shutdown":
            subprocess.Popen(["shutdown", "/s", "/t", "5"])
        elif action == "restart":
            subprocess.Popen(["shutdown", "/r", "/t", "5"])
        else:
            ctypes.windll.powrprof.SetSuspendState(False, True, False)
        return action
    if action == "lock":
        ctypes.windll.user32.LockWorkStation()
        return action
    if action in ("volume_up", "volume_down"):
        n = max(1, min(20, int(body.get("steps") or 3)))
        for _ in range(n):
            key(VK["volup"] if action == "volume_up" else VK["voldown"])
            time.sleep(0.05)
        return action
    if action in ("mute", "play_pause", "next_track", "prev_track"):
        key(VK[{"mute": "mute", "play_pause": "playpause",
                "next_track": "next", "prev_track": "prev"}[action]])
        return action
    if action == "type_text":
        if not text or len(text) > 2000:
            raise ValueError("texto vazio ou longo demais")
        try:
            old = clip_get()
        except Exception:
            old = ""
        clip_set(text)
        try:
            time.sleep(0.15)
            key(VK["ctrl"], VK["v"])
        finally:
            time.sleep(0.3)
            clip_set(old)
        return "digitado"
    if action == "press_key":
        k = (body.get("key") or "").lower()
        if k not in VK:
            raise ValueError("tecla desconhecida")
        key(VK[k])
        return k
    if action == "hotkey":
        combo = [c.strip().lower() for c in (body.get("combo") or "").split("+")]
        if not combo or any(c not in VK for c in combo) or len(combo) > 3:
            raise ValueError("combinacao desconhecida")
        key(*[VK[c] for c in combo])
        return "+".join(combo)
    if action == "move_mouse":
        u32 = ctypes.windll.user32
        sw, sh = u32.GetSystemMetrics(0), u32.GetSystemMetrics(1)
        if body.get("x") is None or body.get("y") is None:
            raise ValueError("sem coordenadas: chame pc_see antes pra achar o alvo")
        x = int(max(0, min(1000, float(body["x"]))) / 1000 * sw)
        y = int(max(0, min(1000, float(body["y"]))) / 1000 * sh)
        # move em passos pra parecer mao humana e disparar hover dos sites
        cx, cy = u32.GetCursorPos(ctypes.byref(ctypes.wintypes.POINT())) if False else (0, 0)
        pt = ctypes.wintypes.POINT()
        u32.GetCursorPos(ctypes.byref(pt))
        for i in range(1, 21):
            u32.SetCursorPos(int(pt.x + (x - pt.x) * i / 20),
                             int(pt.y + (y - pt.y) * i / 20))
            time.sleep(0.02)
        return action
    if action in ("click", "double_click", "right_click"):
        u32 = ctypes.windll.user32
        sw, sh = u32.GetSystemMetrics(0), u32.GetSystemMetrics(1)
        if body.get("x") is None or body.get("y") is None:
            raise ValueError("sem coordenadas: chame pc_see antes pra achar o alvo")
        x = int(max(0, min(1000, float(body["x"]))) / 1000 * sw)
        y = int(max(0, min(1000, float(body["y"]))) / 1000 * sh)
        try:
            u32.SetProcessDPIAware()
        except Exception:
            pass
        pt = ctypes.wintypes.POINT()
        u32.GetCursorPos(ctypes.byref(pt))
        for i in range(1, 26):
            u32.SetCursorPos(int(pt.x + (x - pt.x) * i / 25),
                             int(pt.y + (y - pt.y) * i / 25))
            time.sleep(0.016)
        u32.mouse_event(0x8001, int(x * 65535 / max(sw-1,1)), int(y * 65535 / max(sh-1,1)), 0, 0)
        print(f"-> PC: {action} em {x},{y} (tela {sw}x{sh})")
        time.sleep(0.25)
        down, up = (0x0008, 0x0010) if action == "right_click" else (0x0002, 0x0004)
        for _ in range(2 if action == "double_click" else 1):
            u32.mouse_event(down, 0, 0, 0, 0)
            u32.mouse_event(up, 0, 0, 0, 0)
            time.sleep(0.12)
        return action
    if action == "drag":
        u32 = ctypes.windll.user32
        sw, sh = u32.GetSystemMetrics(0), u32.GetSystemMetrics(1)
        if any(body.get(k) is None for k in ("x", "y", "x2", "y2")):
            raise ValueError("arrastar precisa x,y de origem e x2,y2 de destino")
        def conv(v, total): return int(max(0, min(1000, float(v))) / 1000 * total)
        x, y = conv(body["x"], sw), conv(body["y"], sh)
        x2, y2 = conv(body["x2"], sw), conv(body["y2"], sh)
        u32.SetCursorPos(x, y); time.sleep(0.3)
        u32.mouse_event(0x0002, 0, 0, 0, 0)  # aperta esquerdo
        for i in range(1, 31):
            u32.SetCursorPos(int(x + (x2 - x) * i / 30), int(y + (y2 - y) * i / 30))
            time.sleep(0.03)
        time.sleep(0.3)
        u32.mouse_event(0x0004, 0, 0, 0, 0)  # solta
        print(f"-> PC: drag {x},{y} -> {x2},{y2}")
        return action
    if action == "scroll":
        # steps positivo = rolar pra BAIXO; negativo = pra cima
        n = max(-10, min(10, int(body.get("steps") or 3)))
        u32 = ctypes.windll.user32
        sw, sh = u32.GetSystemMetrics(0), u32.GetSystemMetrics(1)
        u32.SetCursorPos(sw // 2, sh // 2)
        time.sleep(0.2)
        for _ in range(abs(n)):
            u32.mouse_event(0x0800, 0, 0, -120 if n > 0 else 120, 0)
            time.sleep(0.12)
        print(f"-> PC: scroll {n}")
        return action
    if action == "open_url":
        url = (body.get("url") or "").strip()
        if not (url.startswith("https://") or url.startswith("http://")) or len(url) > 500:
            raise ValueError("url invalida")
        navigate_current(url)
        return url
    if action == "google_search":
        if not text:
            raise ValueError("busca vazia")
        navigate_current("https://www.google.com/search?q=" + quote_plus(text))
        return text
    if action == "youtube_search":
        if not text:
            raise ValueError("busca vazia")
        navigate_current("https://www.youtube.com/results?search_query=" + quote_plus(text))
        return text
    if action == "youtube_play":
        if not text:
            raise ValueError("busca vazia")
        import re
        import urllib.request
        url = "https://www.youtube.com/results?search_query=" + quote_plus(text)
        req = urllib.request.Request(url, headers={"User-Agent": "Mozilla/5.0"})
        html = urllib.request.urlopen(req, timeout=10).read().decode(errors="ignore")
        ids = []
        for vid in re.findall(r'"videoId":"([\w-]{11})"', html):
            if vid not in ids:
                ids.append(vid)
        destino = url if not ids else f"https://www.youtube.com/watch?v={ids[0]}&autoplay=1"
        for chrome in (r"C:\Program Files\Google\Chrome\Application\chrome.exe",
                       r"C:\Program Files (x86)\Google\Chrome\Application\chrome.exe",
                       str(Path.home() / "AppData/Local/Google/Chrome/Application/chrome.exe")):
            if Path(chrome).exists():
                subprocess.Popen([chrome, destino])
                break
        else:
            webbrowser.open(destino)
        return f"tocando: {text}"
    if action == "lembrete":
        return agendar_lembrete(int(body.get("minutos") or 0),
                                str(body.get("text") or "lembrete"))
    if action in ("telegram_send", "telegram_poll", "telegram_pdf"):
        token = CFG.get("telegram_token", "")
        chat = str(CFG.get("telegram_chat", ""))
        if not token:
            raise ValueError("falta telegram_token no ponte_config.json")
        if not chat:
            # descobre sozinho: pega o chat da ultima mensagem recebida pelo bot
            import urllib.request as _ur
            dados = json.loads(_ur.urlopen(
                f"https://api.telegram.org/bot{token}/getUpdates", timeout=10).read())
            for upd in reversed(dados.get("result", [])):
                msg = upd.get("message") or {}
                if msg.get("chat", {}).get("id"):
                    chat = str(msg["chat"]["id"])
                    CFG["telegram_chat"] = chat
                    save_cfg()
                    print(f"-> Telegram chat_id descoberto e salvo: {chat}")
                    break
            if not chat:
                raise ValueError("manda um oi pro bot no Telegram primeiro")
        import urllib.request
        def tg(metodo, corpo):
            req = urllib.request.Request(
                f"https://api.telegram.org/bot{token}/{metodo}",
                data=json.dumps(corpo).encode(), method="POST",
                headers={"Content-Type": "application/json"})
            return json.loads(urllib.request.urlopen(req, timeout=15).read())
        if action == "telegram_send":
            tg("sendMessage", {"chat_id": chat, "text": str(body.get("text") or "")[:4000]})
            return "enviado pro Telegram"
        if action == "telegram_poll":
            opcoes = body.get("opcoes") or []
            tg("sendPoll", {"chat_id": chat,
                            "question": str(body.get("titulo") or "Questao")[:300],
                            "options": [str(o)[:100] for o in opcoes[:10]],
                            "type": "quiz",
                            "correct_option_id": int(body.get("correta") or 0),
                            "is_anonymous": False})
            return "questao enviada pro Telegram"
        # telegram_pdf: gera o PDF e envia como documento
        caminho = pc_action({"action": "make_pdf", "titulo": body.get("titulo"),
                             "text": body.get("text")})
        arq = caminho.split(": ", 1)[-1]
        dados = Path(arq).read_bytes()
        limite = "----drika" + str(len(dados))
        corpo = (f"--{limite}\r\nContent-Disposition: form-data; name=\"chat_id\"\r\n\r\n{chat}\r\n"
                 f"--{limite}\r\nContent-Disposition: form-data; name=\"document\"; "
                 f"filename=\"{Path(arq).name}\"\r\nContent-Type: application/pdf\r\n\r\n").encode()                 + dados + f"\r\n--{limite}--\r\n".encode()
        req = urllib.request.Request(
            f"https://api.telegram.org/bot{token}/sendDocument",
            data=corpo, method="POST",
            headers={"Content-Type": f"multipart/form-data; boundary={limite}"})
        urllib.request.urlopen(req, timeout=30).read()
        return "PDF enviado pro Telegram"
    if action == "smartthings_cmd":
        token = CFG.get("smartthings_token", "")
        device = str(body.get("device") or "")
        comando = str(body.get("text") or "")
        if not token or not device or not comando:
            raise ValueError("falta token, aparelho ou comando SmartThings")
        import urllib.request
        partes = comando.split(":")
        cap = partes[0]
        cmd = partes[1] if len(partes) > 1 else "on"
        corpo = json.dumps({"commands": [{"component": "main", "capability": cap,
                                          "command": cmd}]}).encode()
        req = urllib.request.Request(
            f"https://api.smartthings.com/v1/devices/{device}/commands",
            data=corpo, method="POST",
            headers={"Authorization": f"Bearer {token}",
                     "Content-Type": "application/json"})
        urllib.request.urlopen(req, timeout=10).read()
        return f"SmartThings: {cap} {cmd} enviado"
    if action == "make_pdf":
        titulo = str(body.get("titulo") or "Resumo")[:120]
        texto = str(body.get("text") or "")
        if not texto:
            raise ValueError("sem texto pro PDF")
        pasta = Path.home() / "Documents" / "Drika"
        pasta.mkdir(parents=True, exist_ok=True)
        nome = "".join(c if c.isalnum() or c in " -" else "_" for c in titulo).strip() or "resumo"
        caminho = pasta / (nome + ".pdf")
        # PDF simples gerado na mao (Helvetica, quebra de linha automatica)
        def esc(s):
            return s.replace("\\", "\\\\").replace("(", "\\(").replace(")", "\\)")
        linhas = []
        for paragrafo in (titulo + "\n\n" + texto).split("\n"):
            atual = ""
            for palavra in paragrafo.split():
                if len(atual) + len(palavra) + 1 > 95:
                    linhas.append(atual); atual = palavra
                else:
                    atual = (atual + " " + palavra).strip()
            linhas.append(atual)
        paginas, atual = [], []
        for linha in linhas:
            atual.append(linha)
            if len(atual) >= 45:
                paginas.append(atual); atual = []
        if atual:
            paginas.append(atual)
        objetos = []
        def obj(conteudo):
            objetos.append(conteudo if isinstance(conteudo, bytes) else conteudo.encode("latin-1", "replace"))
            return len(objetos)
        fonte = obj("<< /Type /Font /Subtype /Type1 /BaseFont /Helvetica /Encoding /WinAnsiEncoding >>")
        ids_paginas = []
        for pagina in paginas:
            fluxo = ["BT /F1 12 Tf 50 800 Td 15 TL"]
            for linha in pagina:
                fluxo.append(f"({esc(linha)}) Tj T*")
            fluxo.append("ET")
            dados = "\n".join(fluxo).encode("latin-1", "replace")
            conteudo = obj(b"<< /Length " + str(len(dados)).encode() + b" >>\nstream\n" + dados + b"\nendstream")
            ids_paginas.append((conteudo, None))
        kids = []
        for conteudo, _ in ids_paginas:
            pid = obj(f"<< /Type /Page /Parent PAGINAS /MediaBox [0 0 595 842] "
                      f"/Resources << /Font << /F1 {fonte} 0 R >> >> /Contents {conteudo} 0 R >>")
            kids.append(pid)
        paginas_id = obj("<< /Type /Pages /Kids [" + " ".join(f"{k} 0 R" for k in kids) +
                         f"] /Count {len(kids)} >>")
        objetos = [o.replace(b"PAGINAS", f"{paginas_id} 0 R".encode()) for o in objetos]
        catalogo = obj(f"<< /Type /Catalog /Pages {paginas_id} 0 R >>")
        saida = bytearray(b"%PDF-1.4\n")
        offsets = []
        for i, o in enumerate(objetos, 1):
            offsets.append(len(saida))
            saida += f"{i} 0 obj\n".encode() + o + b"\nendobj\n"
        xref = len(saida)
        saida += f"xref\n0 {len(objetos) + 1}\n0000000000 65535 f \n".encode()
        for off in offsets:
            saida += f"{off:010d} 00000 n \n".encode()
        saida += (f"trailer\n<< /Size {len(objetos) + 1} /Root {catalogo} 0 R >>\n"
                  f"startxref\n{xref}\n%%EOF").encode()
        caminho.write_bytes(bytes(saida))
        os.startfile(caminho)
        return f"PDF criado e aberto: {caminho}"
    if action == "open_settings":
        page = (body.get("page") or "geral").lower()
        if page not in SETTINGS:
            raise ValueError("configuracao desconhecida")
        os.startfile(SETTINGS[page])
        return page
    if action == "open_app":
        app = (body.get("app") or "").lower()
        if app not in APP_OPEN:
            raise ValueError("app desconhecido")
        APP_OPEN[app]()
        return app
    raise ValueError("acao desconhecida")


def pc_screenshot(cx=None, cy=None, raio=180):
    """Print da tela via GDI (sem PowerShell nem Pillow), BMP reduzido."""
    u32, g32 = ctypes.windll.user32, ctypes.windll.gdi32
    sw, sh = u32.GetSystemMetrics(0), u32.GetSystemMetrics(1)
    hdc = u32.GetDC(0)
    mem = g32.CreateCompatibleDC(hdc)
    bmp = g32.CreateCompatibleBitmap(hdc, sw, sh)
    g32.SelectObject(mem, bmp)
    g32.BitBlt(mem, 0, 0, sw, sh, hdc, 0, 0, 0x00CC0020)
    # BITMAPINFOHEADER 32bpp top-down
    class BMIH(ctypes.Structure):
        _fields_ = [("size", ctypes.c_uint32), ("w", ctypes.c_int32), ("h", ctypes.c_int32),
                    ("planes", ctypes.c_uint16), ("bpp", ctypes.c_uint16),
                    ("comp", ctypes.c_uint32), ("img", ctypes.c_uint32),
                    ("xppm", ctypes.c_int32), ("yppm", ctypes.c_int32),
                    ("used", ctypes.c_uint32), ("important", ctypes.c_uint32)]
    bmi = BMIH(40, sw, -sh, 1, 32, 0, sw * sh * 4, 0, 0, 0, 0)
    buf = ctypes.create_string_buffer(sw * sh * 4)
    if not g32.GetDIBits(mem, bmp, 0, sh, buf, ctypes.byref(bmi), 0):
        raise OSError("GetDIBits falhou")
    g32.DeleteObject(bmp)
    g32.DeleteDC(mem)
    u32.ReleaseDC(0, hdc)
    raw = buf.raw
    # recorte com zoom ao redor de cx,cy (0-1000) ou tela inteira
    if cx is not None and cy is not None:
        rx, ry = int(raio / 1000 * sw), int(raio / 1000 * sh)
        x0 = max(0, min(sw - 2 * rx, int(cx / 1000 * sw) - rx))
        y0 = max(0, min(sh - 2 * ry, int(cy / 1000 * sh) - ry))
        cw, ch = 2 * rx, 2 * ry
    else:
        x0 = y0 = 0; cw, ch = sw, sh
    passo = max(1, cw // 1280)
    ow, oh = cw // passo, ch // passo
    linhas = []
    for y in range(oh):
        base = ((y0 + y * passo) * sw + x0) * 4
        linha = bytearray(b"\x00")
        for x in range(ow):
            i = base + (x * passo) * 4
            linha += bytes((raw[i + 2], raw[i + 1], raw[i]))
        linhas.append(bytes(linha))
    limites = {"x0": x0 / sw * 1000, "y0": y0 / sh * 1000,
               "x1": (x0 + cw) / sw * 1000, "y1": (y0 + ch) / sh * 1000}
    def chunk(tipo, dados):
        c = tipo + dados
        return struct.pack(">I", len(dados)) + c + struct.pack(">I", zlib.crc32(c) & 0xFFFFFFFF)
    png = (b"\x89PNG\r\n\x1a\n"
           + chunk(b"IHDR", struct.pack(">IIBBBBB", ow, oh, 8, 2, 0, 0, 0))
           + chunk(b"IDAT", zlib.compress(b"".join(linhas), 6))
           + chunk(b"IEND", b""))
    return "image/png", base64.b64encode(png).decode(), limites


def unwrap_link(link):
    """Desembrulha redirecionamento do Bing (ck/a?u=a1...) pro link real."""
    import base64
    from urllib.parse import parse_qs as _pq, urlparse as _up
    try:
        qs = _pq(_up(link).query)
        u = (qs.get("u") or [""])[0]
        if u.startswith("a1"):
            raw = u[2:]
            raw += "=" * (-len(raw) % 4)
            return base64.urlsafe_b64decode(raw).decode(errors="ignore")
    except Exception:
        pass
    return link


def pdf_texto(dados, limite=12000):
    import re
    try:
        import io
        from pypdf import PdfReader
        leitor = PdfReader(io.BytesIO(dados))
        return "\n".join((pg.extract_text() or "") for pg in leitor.pages)[:limite]
    except Exception:
        pass
    textos = []
    for m in re.finditer(rb"stream\r?\n(.*?)\r?\nendstream", dados, re.S):
        try:
            bruto = zlib.decompress(m.group(1))
        except Exception:
            continue
        for s in re.findall(rb"\((?:\\.|[^\\()])*\)", bruto):
            textos.append(s[1:-1].decode("latin-1", "replace"))
    return " ".join(textos)[:limite]


def fetch_texto(alvo, limite=12000):
    """Baixa uma pagina ou PDF e devolve o texto legivel."""
    import re
    import urllib.request
    from html import unescape
    alvo = unwrap_link(alvo)
    req = urllib.request.Request(alvo, headers={
        "User-Agent": "Mozilla/5.0 (Windows NT 10.0; Win64; x64) AppleWebKit/537.36 Chrome/120 Safari/537.36",
        "Accept-Language": "pt-BR,pt;q=0.9"})
    resp = urllib.request.urlopen(req, timeout=15)
    dados = resp.read()
    tipo = resp.headers.get("Content-Type", "")
    if "pdf" in tipo or alvo.lower().split("?")[0].endswith(".pdf"):
        try:
            import io
            from pypdf import PdfReader
            leitor = PdfReader(io.BytesIO(dados))
            return "\n".join((pg.extract_text() or "") for pg in leitor.pages)[:limite]
        except Exception:
            pass
        # extrator simples: descomprime os fluxos e pega os textos entre parenteses
        textos = []
        for m in re.finditer(rb"stream\r?\n(.*?)\r?\nendstream", dados, re.S):
            try:
                bruto = zlib.decompress(m.group(1))
            except Exception:
                continue
            for s in re.findall(rb"\((?:\\.|[^\\()])*\)", bruto):
                textos.append(s[1:-1].decode("latin-1", "replace"))
        return " ".join(textos)[:limite]
    html = dados.decode(errors="ignore")
    html = re.sub(r"<(script|style|nav|footer|header)[^>]*>.*?</\1>", " ", html, flags=re.S | re.I)
    return re.sub(r"\s+", " ", unescape(re.sub(r"<[^>]+>", " ", html))).strip()[:min(limite,8000) if limite<=12000 else limite]


def corrige_escuta(termo):
    import re as _re
    return _re.sub(r"sebrae?sp", "cebraspe", termo, flags=_re.I)


def buscar_google(termo, limite=10):
    """Google de verdade pelo navegador dela (Playwright), lendo os resultados."""
    try:
        from playwright.sync_api import sync_playwright
    except Exception:
        return []
    res = []
    try:
        with sync_playwright() as pw:
            perfil = str(DADOS / "navegador_dela")
            ctx = pw.chromium.launch_persistent_context(
                perfil, headless=True, locale="pt-BR",
                user_agent="Mozilla/5.0 (Windows NT 10.0; Win64; x64) "
                           "AppleWebKit/537.36 (KHTML, like Gecko) Chrome/131.0 Safari/537.36",
                args=["--disable-blink-features=AutomationControlled"])
            nav = ctx
            pag = ctx.new_page()
            pag.goto("https://www.google.com/search?q=" + quote_plus(termo) + "&hl=pt-BR",
                     timeout=20000, wait_until="domcontentloaded")
            pag.wait_for_timeout(1500)
            if "sorry" in pag.url or "captcha" in pag.content().lower()[:5000]:
                print("-> Google pediu captcha, caindo pro Bing/DuckDuckGo")
                nav.close(); return []
            links = pag.evaluate("""() => Array.from(document.querySelectorAll('a'))
              .filter(a => a.querySelector('h3') && a.href.startsWith('http'))
              .map(a => ({titulo: a.querySelector('h3').innerText, link: a.href}))""")
            nav.close()
        vistos = set()
        for l in links:
            if l["link"] in vistos or "google." in l["link"]:
                continue
            vistos.add(l["link"])
            res.append({"titulo": l["titulo"], "link": l["link"], "resumo": ""})
            if len(res) >= limite:
                break
        print(f"-> Google dela: {len(res)} resultados pra {termo[:50]}")
    except Exception as e:
        print("-> Google dela falhou:", e)
    return res

def buscar_brave(termo, limite=10):
    chave = CFG.get("brave_key", "")
    if not chave:
        return []
    try:
        import urllib.request
        url = ("https://api.search.brave.com/res/v1/web/search?q=" +
               quote_plus(termo) + f"&count={limite}&country=BR&search_lang=pt")
        req = urllib.request.Request(url, headers={
            "Accept": "application/json", "X-Subscription-Token": chave})
        dados = json.loads(urllib.request.urlopen(req, timeout=10).read())
        res = [{"titulo": r.get("title", ""), "link": r.get("url", ""),
                "resumo": r.get("description", "")}
               for r in dados.get("web", {}).get("results", []) if r.get("url")]
        print(f"-> Brave: {len(res)} resultados pra {termo[:50]}")
        return res
    except Exception as e:
        print("-> Brave falhou:", e)
        return []

def buscar_mojeek(termo, limite=10):
    try:
        import re, urllib.request
        from html import unescape
        from playwright.sync_api import sync_playwright
        with sync_playwright() as pw:
            nav = pw.chromium.launch(headless=True)
            pag = nav.new_page(user_agent="Mozilla/5.0 (Windows NT 10.0; Win64; x64) "
                                          "AppleWebKit/537.36 Chrome/131.0 Safari/537.36")
            pag.goto("https://www.ecosia.org/search?q=" + quote_plus(termo),
                     timeout=20000, wait_until="domcontentloaded")
            pag.wait_for_timeout(1200)
            html = pag.content()
            nav.close()
        res = []
        for m in re.finditer(r'<a[^>]+href="(https?://[^"]+)"[^>]*>(.*?)</a>', html, re.S):
            link, titulo = unescape(m.group(1)), re.sub("<[^>]+>", "", unescape(m.group(2))).strip()
            if titulo and "ecosia.org" not in link and all(r["link"] != link for r in res):
                res.append({"titulo": titulo, "link": link, "resumo": ""})
            if len(res) >= limite:
                break
        print(f"-> Ecosia: {len(res)} resultados pra {termo[:50]}")
        return res
    except Exception as e:
        print("-> Ecosia falhou:", e)
        return []


def escuta_wakeword():
    """Fica ouvindo o microfone do PC esperando a wake word.
    Modelo pronto 'hey_jarvis' por enquanto; troca pra drika.onnx
    quando o modelo treinado existir na pasta."""
    import os
    try:
        import sounddevice as sd
        import numpy as np
        from openwakeword.model import Model
        import openwakeword
        openwakeword.utils.download_models()
        modelo_local = os.path.join(os.path.dirname(os.path.abspath(__file__)), "drika.onnx")
        if not os.path.exists(modelo_local):
            print("-> wake word desligada (sem drika.onnx; hey_jarvis removido a pedido)")
            return
        oww = Model(wakeword_models=[modelo_local])
        nome = "drika"
        print(f"-> wake word ativa: fala '{nome}' que a Drika acorda")
        def callback(indata, frames, time_info, status):
            audio = (indata[:, 0] * 32767).astype(np.int16)
            pred = oww.predict(audio)
            for chave, score in pred.items():
                if score > 0.5:
                    print(f"-> wake word detectada ({chave} {score:.2f}), acordando a Drika")
                    import webbrowser
                    webbrowser.open("http://192.168.0.201")
                    oww.reset()
        with sd.InputStream(samplerate=16000, channels=1, dtype="float32",
                            blocksize=1280, callback=callback):
            import time as _t
            while True:
                _t.sleep(1)
    except Exception as e:
        print("-> wake word nao ligou:", e)
        print("   instala: pip install sounddevice")

LEMBRETES = []
def agendar_lembrete(minutos, texto):
    import threading, time as _t
    def dispara():
        _t.sleep(max(1, minutos) * 60)
        try:
            import urllib.request
            token = CFG.get("telegram_token", "")
            chat = str(CFG.get("telegram_chat", ""))
            req = urllib.request.Request(
                f"https://api.telegram.org/bot{token}/sendMessage",
                data=json.dumps({"chat_id": chat,
                                 "text": "Lembrete da Drika: " + texto}).encode(),
                method="POST", headers={"Content-Type": "application/json"})
            urllib.request.urlopen(req, timeout=15).read()
            print("-> lembrete disparado:", texto)
        except Exception as e:
            print("-> lembrete falhou:", e)
    threading.Thread(target=dispara, daemon=True).start()
    LEMBRETES.append((minutos, texto))
    print(f"-> lembrete agendado em {minutos} min: {texto}")
    return {"ok": True, "minutos": minutos, "texto": texto}

def buscar_searxng(termo, limite=10):
    """Buscador proprio dela (SearXNG local): junta dezenas de fontes."""
    try:
        import urllib.request
        url = ("http://127.0.0.1:8888/search?q=" + quote_plus(termo) +
               "&format=json&language=pt-BR")
        req = urllib.request.Request(url, headers={"User-Agent": "Mozilla/5.0"})
        dados = json.loads(urllib.request.urlopen(req, timeout=15).read())
        res = [{"titulo": r.get("title", ""), "link": r.get("url", ""),
                "resumo": r.get("content", "")}
               for r in dados.get("results", [])[:limite] if r.get("url")]
        print(f"-> SearXNG dela: {len(res)} resultados pra {termo[:50]}")
        return res
    except Exception as e:
        print("-> SearXNG nao respondeu (Docker ligado?):", e)
        return []

def buscar_resultados(termo, limite=10):
    termo = corrige_escuta(termo)
    import re
    import urllib.request
    from html import unescape
    res = buscar_searxng(termo, limite)  # so o buscador dela; Ecosia/Google/Bing fora
    try:
        url = "https://www.bing.com/search?q=" + quote_plus(termo) + "&setlang=pt-BR"
        req = urllib.request.Request(url, headers={
            "User-Agent": "Mozilla/5.0 (Windows NT 10.0; Win64; x64) AppleWebKit/537.36 Chrome/120 Safari/537.36",
            "Accept-Language": "pt-BR,pt;q=0.9"})
        html = urllib.request.urlopen(req, timeout=10).read().decode(errors="ignore")
        for m in re.finditer(r'<li class="b_algo".*?<h2[^>]*><a[^>]+href="([^"]+)"[^>]*>(.*?)</a>.*?<p[^>]*>(.*?)</p>', html, re.S):
            res.append({"titulo": re.sub("<[^>]+>", "", unescape(m.group(2))),
                        "link": unwrap_link(unescape(m.group(1))),
                        "resumo": re.sub("<[^>]+>", "", unescape(m.group(3)))})
            if len(res) >= limite:
                break
    except Exception:
        pass
    try:
        import urllib.request as _ur2
        from html import unescape as _un2
        from urllib.parse import unquote as _uq
        url2 = "https://html.duckduckgo.com/html/?q=" + quote_plus(termo)
        req2 = _ur2.Request(url2, headers={"User-Agent": "Mozilla/5.0"})
        html2 = _ur2.urlopen(req2, timeout=10).read().decode(errors="ignore")
        for m in re.finditer(r'class="result__a" href="([^"]+)"[^>]*>(.*?)</a>', html2, re.S):
            link2 = _un2(m.group(1))
            if "uddg=" in link2:
                link2 = _uq(link2.split("uddg=")[1].split("&")[0])
            if link2.startswith("http") and all(r["link"] != link2 for r in res):
                res.append({"titulo": re.sub("<[^>]+>", "", _un2(m.group(2))),
                            "link": link2, "resumo": ""})
    except Exception:
        pass
    def prioridade(item):
        link = item.get("link", "").lower(); titulo = item.get("titulo", "").lower(); pontos = 0
        if link.split("?")[0].endswith(".pdf"): pontos += 5
        if any(d in link for d in ("cebraspe.org.br", "fgv.br", "fcc.org.br", "vunesp.com.br")): pontos += 6
        elif ".gov.br" in link: pontos += 2
        if "edital" in titulo or "edital" in link: pontos += 2
        for palavra in termo.lower().split():
            if len(palavra) >= 4 and palavra in (titulo + " " + link):
                pontos += 1
        return -pontos
    res.sort(key=prioridade)
    return res


# ---- Google Drive / Planilhas (OAuth, leitura e escrita) ----
GOOGLE_SCOPES = ["https://www.googleapis.com/auth/drive",
                 "https://www.googleapis.com/auth/spreadsheets"]

def google_token():
    """Devolve access token valido, renovando com o refresh token salvo."""
    import urllib.request, urllib.parse
    cfg = cfg_load()
    tok = cfg.get("google") or {}
    if tok.get("access_token") and tok.get("expira", 0) > time.time() + 60:
        return tok["access_token"]
    if not tok.get("refresh_token"):
        raise ValueError("Drive nao conectado: abra http://127.0.0.1:8765/google/conectar no Chrome do PC")
    dados = urllib.parse.urlencode({
        "client_id": tok["client_id"], "client_secret": tok["client_secret"],
        "refresh_token": tok["refresh_token"], "grant_type": "refresh_token"}).encode()
    req = urllib.request.Request("https://oauth2.googleapis.com/token", data=dados)
    r = json.loads(urllib.request.urlopen(req, timeout=15).read())
    tok["access_token"] = r["access_token"]
    tok["expira"] = time.time() + int(r.get("expires_in", 3600))
    cfg_save(google=tok)
    return tok["access_token"]

def google_api(metodo, url, corpo=None):
    import urllib.request
    req = urllib.request.Request(url, method=metodo,
        data=json.dumps(corpo).encode() if corpo is not None else None,
        headers={"Authorization": "Bearer " + google_token(),
                 "Content-Type": "application/json"})
    return json.loads(urllib.request.urlopen(req, timeout=20).read() or b"{}")



# ---- Navegador da Drika: le a pagina por codigo (DOM), nao por print ----
NAV = {"url": "", "historico": []}

def procurar_no_site(inicio, termo):
    """Especialista: abre a pagina, lista as abas/links que existem e
    visita cada aba procurando o termo no texto e nos links."""
    try:
        from playwright.sync_api import sync_playwright
    except ImportError:
        return {"erro": "navegador dela nao instalado"}
    import unicodedata as _ud
    def norm(s):
        return "".join(c for c in _ud.normalize("NFD", (s or "").lower())
                       if _ud.category(c) != "Mn")
    alvo = norm(termo)
    achados = []
    with sync_playwright() as pw:
        try:
            navegador = pw.chromium.launch(channel="chrome", headless=True)
        except Exception:
            navegador = pw.chromium.launch(headless=True)
        pagina = navegador.new_page()
        pagina.goto(inicio, wait_until="domcontentloaded", timeout=30000)
        pagina.wait_for_timeout(2500)
        abas = pagina.evaluate(r"""() => [...document.querySelectorAll('a[href]')]
            .map(a => ({nome:(a.innerText||'').replace(/\s+/g,' ').trim(), href:a.href}))
            .filter(l => l.nome && l.href.startsWith('http'))""")
        # abas de secao primeiro, sem repetir endereco
        lixo = ("institucional", "quem e quem", "noticias", "imprensa",
                "fale com", "sobre nos", "o que fazemos", "certifica",
                "avaliac", "pesquisa", "contratar", "carteira", "revalida",
                "cnme", "mais medicos", "acesso a universidade", "vestibular",
                "subprogramas", "publicac", "educacao", "conteudo",
                "mais informac", "encerrados", "inscricoes abertas")
        def util(l):
            n = norm(l["nome"] + " " + l["href"])
            return not any(x in n for x in lixo)
        vistos = set(); fila = []
        for l in sorted(abas, key=lambda l: ("/concursos/" not in l["href"],)):
            if util(l) and l["href"] not in vistos:
                vistos.add(l["href"]); fila.append(l)
        print(f"-> varredura: {len(fila)} links no mapa de {inicio[:60]}")
        for l in fila[:25]:
            try:
                pagina.goto(l["href"], wait_until="domcontentloaded", timeout=20000)
                pagina.wait_for_timeout(1800)
                texto = pagina.evaluate("document.body ? document.body.innerText : ''")
                links = pagina.evaluate(r"""() => [...document.querySelectorAll('a[href]')]
                    .map(a => ({nome:(a.innerText||'').replace(/\s+/g,' ').trim(), href:a.href}))
                    .filter(x => x.nome)""")
            except Exception:
                continue
            variantes = [alvo, "pc_to", "pc to", "tocantins"] if ("tocantins" in alvo or "pcto" in alvo) else [alvo]
            for x in links:
                if any(v in norm(x["nome"] + " " + x["href"]) for v in variantes):
                    achados.append({"aba": l["nome"], "nome": x["nome"], "href": x["href"]})
            if alvo in norm(texto) and not any(a["aba"] == l["nome"] for a in achados):
                achados.append({"aba": l["nome"], "nome": "(termo no texto da aba)", "href": l["href"]})
            print(f"-> varredura: aba {l['nome'][:40]} ({len(links)} links)")
            if achados and any('pc_to' in a['href'].lower() for a in achados): break
            if len(achados) >= 10:
                break
        navegador.close()
    return {"ok": True, "termo": termo, "achados": achados[:10]}

def navegador_acao(acao, url="", alvo=""):
    """Abre/clica/le paginas com navegador real executando JavaScript.
    Devolve titulo, texto e a lista de links/botoes com nome, pra ela
    clicar pelo nome do link, sem adivinhar coordenada."""
    try:
        from playwright.sync_api import sync_playwright
    except ImportError:
        return {"erro": "navegador dela nao instalado: rode no PC: pip install playwright && playwright install chromium"}
    if acao == "mostrar":
        if not NAV["url"]:
            return {"erro": "nenhuma pagina aberta no navegador dela ainda"}
        for chrome in (r"C:\Program Files\Google\Chrome\Application\chrome.exe",
                       r"C:\Program Files (x86)\Google\Chrome\Application\chrome.exe",
                       str(Path.home() / "AppData/Local/Google/Chrome/Application/chrome.exe")):
            if Path(chrome).exists():
                subprocess.Popen([chrome, NAV["url"]])
                break
        else:
            webbrowser.open(NAV["url"])
        print(f"-> navegador dela: jogou na tela {NAV['url'][:70]}")
        return {"ok": True, "mostrado": NAV["url"]}
    destino = url or NAV["url"]
    if acao == "voltar" and NAV["historico"]:
        destino = NAV["historico"].pop()
    if not destino:
        return {"erro": "nenhuma pagina aberta ainda"}
    with sync_playwright() as pw:
        try:
            navegador = pw.chromium.launch(channel="chrome", headless=True)
        except Exception:
            navegador = pw.chromium.launch(headless=True)
        pagina = navegador.new_page()
        pagina.goto(destino, wait_until="domcontentloaded", timeout=30000)
        try:
            pagina.wait_for_load_state("networkidle", timeout=15000)
        except Exception:
            pass
        pagina.wait_for_timeout(2500)  # SPA monta os links depois
        if acao == "clicar" and alvo:
            # so clica em link que EXISTE na pagina: acha pelo nome no mapa
            # de links e navega pro href exato dele. Nada de tentar caminho.
            antes = pagina.url
            href = pagina.evaluate(r"""(alvo) => {
              const limpo = s => (s||'').replace(/\s+/g,' ').trim().toLowerCase();
              const links = [...document.querySelectorAll('a[href]')];
              const exato = links.find(a => limpo(a.innerText) === limpo(alvo));
              const parcial = links.find(a => limpo(a.innerText).includes(limpo(alvo)));
              const achado = exato || parcial;
              return achado ? achado.href : null;
            }""", alvo)
            if not href:
                navegador.close()
                return {"erro": f"link '{alvo}' nao existe nesta pagina; veja os links listados"}
            pagina.goto(href, wait_until="domcontentloaded", timeout=30000)
            try:
                pagina.wait_for_load_state("networkidle", timeout=15000)
            except Exception:
                pass
            pagina.wait_for_timeout(2500)
            NAV["historico"].append(antes)
            print(f"-> navegador dela: link existente {href[:70]}")
        NAV["url"] = pagina.url
        dados = pagina.evaluate(r"""() => {
          const limpo = s => (s||'').replace(/\s+/g,' ').trim();
          const links = [...document.querySelectorAll('a[href]')]
            .map(a => ({nome: limpo(a.innerText).slice(0,120), href: a.href}))
            .filter(l => l.nome && l.href.startsWith('http'));
          const botoes = [...document.querySelectorAll('button, input[type=submit]')]
            .map(b => limpo(b.innerText || b.value)).filter(Boolean);
          return {titulo: document.title,
                  texto: limpo(document.body ? document.body.innerText : '').slice(0, 8000),
                  links: links.slice(0, 60), botoes: botoes.slice(0, 20)};
        }""")
        navegador.close()
    dados["url"] = NAV["url"]
    print(f"-> navegador dela: {acao} {NAV['url'][:70]} ({len(dados.get('links', []))} links)")
    return {"ok": True, **dados}


class Handler(BaseHTTPRequestHandler):
    def cors(self):
        self.send_header("Access-Control-Allow-Origin", DRIKA_ORIGIN)
        # Chrome pede isso quando um IP da rede chama o localhost
        self.send_header("Access-Control-Allow-Private-Network", "true")
        self.send_header("Access-Control-Allow-Methods", "GET, POST")
        self.send_header("Access-Control-Allow-Headers", "Content-Type, X-Bridge-Token")

    def reply(self, code, body):
        data = json.dumps(body, ensure_ascii=False).encode()
        self.send_response(code)
        self.cors()
        self.send_header("Content-Type", "application/json; charset=utf-8")
        self.send_header("Content-Length", str(len(data)))
        self.end_headers()
        self.wfile.write(data)

    def do_OPTIONS(self):
        self.send_response(204)
        self.cors()
        self.end_headers()

    def do_GET(self):
        u = urlparse(self.path)
        # a propria pagina de preview (so leitura, so neste PC) nao manda Origin
        if u.path == "/pagina":
            data = page_read().encode()
            data = data.replace(b"</body>", RELOAD + b"</body>") if b"</body>" in data else data + RELOAD
            self.send_response(200)
            self.send_header("Content-Type", "text/html; charset=utf-8")
            self.send_header("Cache-Control", "no-store")
            self.end_headers()
            return self.wfile.write(data)
        if u.path == "/pagina/v":
            self.send_response(200)
            self.send_header("Cache-Control", "no-store")
            self.end_headers()
            return self.wfile.write(str(version).encode())
        origem = self.headers.get("Origin", "")
        # login do Google abre direto no navegador do PC (sem token da placa)
        if u.path not in ("/google/conectar", "/google/callback"):
            if not (origem.startswith("http://192.168.") or origem.startswith("http://drika.local")) \
                    or not hmac.compare_digest(self.headers.get("X-Bridge-Token", ""), TOKEN):
                return self.reply(403, {"erro": "origem ou token nao autorizado"})
        if u.path == "/page/read":
            return self.reply(200, {"html": page_read()})
        if u.path == "/ping":
            return self.reply(200, {"ok": True})
        if u.path == "/procurar_site":
            q = parse_qs(u.query)
            try:
                return self.reply(200, procurar_no_site(
                    (q.get("url") or [""])[0], (q.get("termo") or [""])[0]))
            except Exception as e:
                return self.reply(500, {"erro": str(e)[:300]})
        if u.path == "/navegador":
            q = parse_qs(u.query)
            try:
                return self.reply(200, navegador_acao(
                    (q.get("acao") or ["abrir"])[0],
                    (q.get("url") or [""])[0],
                    (q.get("alvo") or [""])[0]))
            except Exception as e:
                return self.reply(500, {"erro": str(e)[:300]})
        if u.path == "/pesquisa":
            # metodo fixo: buscar -> abrir -> ler -> conferir assunto -> fontes
            termo = corrige_escuta((parse_qs(u.query).get("q") or [""])[0])
            try:
                candidatos = []
                # memoria de sucesso: documento que ja achou antes vai direto
                try:
                    _cache = json.loads((Path.home() / "Documents" / "Drika" /
                                         "ultimos_docs.json").read_text(encoding="utf-8"))
                    for _d in _cache:
                        if any(w in termo.lower() for w in _d.get("termo", "").lower().split() if len(w) > 4):
                            candidatos.append({"titulo": _d.get("titulo", ""), "link": _d["link"]})
                            print(f"-> doc lembrado, indo direto: {_d['link'][:70]}")
                except Exception:
                    pass
                candidatos += buscar_resultados(termo, limite=10)
                if len(candidatos) < 5:
                    for variante in (termo + " pdf", termo.replace("PCTO", "PC TO"),
                                     termo.replace("pcto", "pc to")):
                        for c in buscar_resultados(variante, limite=10):
                            if c not in candidatos:
                                candidatos.append(c)
                print(f"-> doc_find: {len(candidatos)} candidatos pra {termo[:60]}")
                import unicodedata as _ud
                def _norm(s):
                    return "".join(c for c in _ud.normalize("NFD", s.lower())
                                   if _ud.category(c) != "Mn")
                termos = [w for w in re.findall(r"[a-z0-9]{4,}", _norm(termo))]
                fontes = []
                for item in candidatos:
                    if len(fontes) >= 4:
                        break
                    link = item.get("link", "")
                    if not link.startswith("http"):
                        continue
                    texto = ""
                    nav = navegador_acao("abrir", url=link)
                    if nav.get("ok"):
                        texto = nav.get("texto", "")
                    if len(texto.strip()) < 400:
                        try:
                            texto = fetch_texto(link, limite=12000)
                        except Exception:
                            continue
                    if len(texto.strip()) < 400:
                        continue
                    amostra = _norm((item.get("titulo") or "") + " " + texto[:6000])
                    acertos = sum(1 for w in termos if w in amostra)
                    if termos and acertos < max(1, len(termos) // 3):
                        print(f"-> fonte recusada por assunto: {link[:70]}")
                        continue
                    fontes.append({"titulo": item.get("titulo"), "link": link,
                                   "conteudo": texto[:6000]})
                    print(f"-> fonte lida: {link[:70]} ({len(texto)} caracteres)")
                print(f"-> pesquisa: {termo[:60]} ({len(fontes)} fontes conferidas)")
                try:
                    _pasta = Path.home() / "Documents" / "Drika"
                    _pasta.mkdir(parents=True, exist_ok=True)
                    _arq = _pasta / "ultimos_docs.json"
                    _cache = json.loads(_arq.read_text(encoding="utf-8")) if _arq.exists() else []
                    for _f in fontes:
                        _cache = [c for c in _cache if c.get("link") != _f["link"]]
                        _cache.insert(0, {"termo": termo, "titulo": _f.get("titulo"), "link": _f["link"]})
                    _arq.write_text(json.dumps(_cache[:20], ensure_ascii=False), encoding="utf-8")
                except Exception as _e:
                    print("-> nao salvou doc lembrado:", _e)
                return self.reply(200, {"ok": True, "termo": termo, "fontes": fontes})
            except Exception as e:
                return self.reply(500, {"erro": str(e)})
        if u.path == "/google/conectar":
            # fluxo OAuth: le client_secrets.json ao lado da ponte e manda pro Google
            arq = Path(__file__).with_name("client_secrets.json")
            if not arq.exists():
                return self.reply(400, {"erro": "coloque o client_secrets.json ao lado do drika_windows.py"})
            sec = json.loads(arq.read_text(encoding="utf-8"))
            inst = sec.get("installed") or sec.get("web") or {}
            cfg = cfg_load(); g = cfg.get("google") or {}
            g.update({"client_id": inst["client_id"], "client_secret": inst["client_secret"]})
            cfg_save(google=g)
            from urllib.parse import urlencode as _ue
            url = "https://accounts.google.com/o/oauth2/v2/auth?" + _ue({
                "client_id": inst["client_id"], "response_type": "code",
                "redirect_uri": "http://127.0.0.1:8765/google/callback",
                "scope": " ".join(GOOGLE_SCOPES), "access_type": "offline", "prompt": "consent"})
            self.send_response(302); self.send_header("Location", url); self.end_headers()
            return
        if u.path == "/google/callback":
            import urllib.request, urllib.parse
            code = (parse_qs(u.query).get("code") or [""])[0]
            cfg = cfg_load(); g = cfg.get("google") or {}
            dados = urllib.parse.urlencode({
                "code": code, "client_id": g["client_id"], "client_secret": g["client_secret"],
                "redirect_uri": "http://127.0.0.1:8765/google/callback",
                "grant_type": "authorization_code"}).encode()
            req = urllib.request.Request("https://oauth2.googleapis.com/token", data=dados)
            try:
                r = json.loads(urllib.request.urlopen(req, timeout=15).read())
            except Exception as e:
                # codigo ja usado (aba antiga recarregando): nao quebra a ponte
                print("-> login Google ignorado (codigo reutilizado):", e)
                corpo = "<h2>Esse login ja foi usado. Feche esta aba e abra /google/conectar de novo se precisar.</h2>".encode()
                self.send_response(200); self.send_header("Content-Type", "text/html; charset=utf-8")
                self.send_header("Content-Length", str(len(corpo))); self.end_headers()
                self.wfile.write(corpo); return
            g.update({"access_token": r["access_token"], "refresh_token": r.get("refresh_token", ""),
                      "expira": time.time() + int(r.get("expires_in", 3600))})
            cfg_save(google=g)
            print("-> Google Drive conectado")
            corpo = "<h2>Drive conectado na Drika. Pode fechar esta aba.</h2>".encode()
            self.send_response(200); self.send_header("Content-Type", "text/html; charset=utf-8")
            self.send_header("Content-Length", str(len(corpo))); self.end_headers()
            self.wfile.write(corpo); return
        if u.path == "/drive":
            q = parse_qs(u.query)
            acao = (q.get("acao") or ["buscar"])[0]
            try:
                if acao == "buscar":
                    termo = (q.get("q") or [""])[0].replace("'", "")
                    from urllib.parse import quote as _qt
                    url = ("https://www.googleapis.com/drive/v3/files?q=" +
                           _qt(f"name contains '{termo}' and trashed=false") +
                           "&fields=files(id,name,mimeType,modifiedTime)&pageSize=10")
                    r = google_api("GET", url)
                    print(f"-> Drive buscar: {termo} ({len(r.get('files', []))} arquivos)")
                    return self.reply(200, {"ok": True, "arquivos": r.get("files", [])})
                if acao == "ler":
                    fid = (q.get("id") or [""])[0]
                    meta = google_api("GET", f"https://www.googleapis.com/drive/v3/files/{fid}?fields=name,mimeType")
                    import urllib.request
                    if meta.get("mimeType") == "application/vnd.google-apps.document":
                        url = f"https://www.googleapis.com/drive/v3/files/{fid}/export?mimeType=text/plain"
                    elif meta.get("mimeType") == "application/vnd.google-apps.spreadsheet":
                        url = f"https://www.googleapis.com/drive/v3/files/{fid}/export?mimeType=text/csv"
                    else:
                        url = f"https://www.googleapis.com/drive/v3/files/{fid}?alt=media"
                    req = urllib.request.Request(url, headers={"Authorization": "Bearer " + google_token()})
                    bruto = urllib.request.urlopen(req, timeout=20).read()
                    if bruto[:4] == b"%PDF":
                        texto = pdf_texto(bruto, 600000)
                    else:
                        texto = bruto.decode(errors="ignore")
                    print(f"-> Drive ler: {meta.get('name')} ({len(texto)} caracteres)")
                    return self.reply(200, {"ok": True, "nome": meta.get("name"), "texto": texto[:20000]})
                if acao == "planilha_ler":
                    fid = (q.get("id") or [""])[0]; faixa = (q.get("faixa") or ["A1:Z100"])[0]
                    from urllib.parse import quote as _qt
                    r = google_api("GET", f"https://sheets.googleapis.com/v4/spreadsheets/{fid}/values/{_qt(faixa)}")
                    return self.reply(200, {"ok": True, "valores": r.get("values", [])})
                return self.reply(400, {"erro": "acao desconhecida"})
            except Exception as e:
                return self.reply(500, {"erro": str(e)})
        if u.path == "/state":
            arq = DADOS / "estado_drika.json"
            try:
                dados = json.loads(arq.read_text(encoding="utf-8")) if arq.exists() else {}
            except Exception:
                dados = {}
            return self.reply(200, {"ok": True, "estado": dados})
        if u.path == "/memory":
            arq = DADOS / "memoria_drika.json"
            try:
                dados = json.loads(arq.read_text(encoding="utf-8")) if arq.exists() else []
            except Exception:
                dados = []
            return self.reply(200, {"ok": True, "memorias": dados[-60:]})
        if u.path == "/search_google":
            termo = (parse_qs(u.query).get("q") or [""])[0]
            try:
                navigate_current("https://www.google.com/search?q=" + quote_plus(termo))
                time.sleep(3.5)
                key(0x11, 0x41)  # Ctrl+A
                time.sleep(0.3)
                key(0x11, 0x43)  # Ctrl+C
                time.sleep(0.5)
                texto = clip_get()
                key(0x1B); time.sleep(0.15)
                u32 = ctypes.windll.user32
                u32.SetCursorPos(u32.GetSystemMetrics(0) - 30, 300)
                u32.mouse_event(0x0002, 0, 0, 0, 0); u32.mouse_event(0x0004, 0, 0, 0, 0)  # clique na margem desfaz a selecao azul
                print(f"-> busca Google: {termo} ({len(texto)} caracteres da pagina)")
                return self.reply(200, {"ok": True, "pagina_google": texto[:8000]})
            except Exception as e:
                return self.reply(500, {"erro": str(e)})
        if u.path == "/doc/find":
            q = parse_qs(u.query)
            termo = corrige_escuta((q.get("q") or [""])[0])
            titulo = (q.get("titulo") or [termo or "Documento"])[0][:160]
            try:
                candidatos = buscar_resultados(termo, limite=10)
                erros = []
                fila = list(candidatos)
                vistos = set()
                while fila:
                    item = fila.pop(0)
                    link = item.get("link", "")
                    if link in vistos:
                        continue
                    vistos.add(link)
                    if not link.startswith("http"):
                        continue
                    try:
                        texto = fetch_texto(link, limite=600000)
                    except Exception as e:
                        erros.append(f"{link[:60]}: {e}")
                        continue
                    if len(texto.strip()) < 1000:
                        # pagina pode ser so a casca (Cebraspe): procura PDF dentro dela
                        try:
                            import urllib.request as _ur
                            from urllib.parse import urljoin as _uj
                            req2 = _ur.Request(link, headers={"User-Agent": "Mozilla/5.0"})
                            html2 = _ur.urlopen(req2, timeout=10).read().decode(errors="ignore")
                            achados = re.findall(r'https?://[^"\' ]+\.pdf[^"\' ]*', html2, re.I)
                            achados += [_uj(link, h) for h in re.findall(r'href="([^"]+\.pdf[^"]*)"', html2, re.I)]
                            for href in reversed(achados[:8]):
                                fila.insert(0, {"titulo": "PDF oficial", "link": href})
                            if achados:
                                print(f"-> achei {len(achados)} PDF(s) dentro de {link[:60]}")
                        except Exception:
                            pass
                        erros.append(f"{link[:60]}: texto curto")
                        continue
                    # relevancia: o documento precisa falar do que foi pedido
                    import unicodedata as _ud
                    def _norm(s):
                        return "".join(c for c in _ud.normalize("NFD", s.lower())
                                       if _ud.category(c) != "Mn")
                    termos = [w for w in re.findall(r"[a-z0-9]{4,}", _norm(termo))
                              if w not in ("edital", "oficial", "concurso", "pdf", "site", "2027", "2026")]
                    amostra = _norm((item.get("titulo") or "") + " " + link + " " + texto[:8000])
                    acertos = sum(1 for w in termos if w in amostra)
                    if termos and acertos < max(1, len(termos) // 2):
                        erros.append(f"{link[:60]}: nao e do assunto ({acertos}/{len(termos)})")
                        print(f"-> documento recusado por assunto: {link[:80]} ({acertos}/{len(termos)})")
                        continue
                    # se for pagina do concurso, segue os links de PDF dentro dela
                    if not link.lower().split("?")[0].endswith(".pdf"):
                        try:
                            import urllib.request as _ur
                            from urllib.parse import urljoin as _uj
                            req2 = _ur.Request(link, headers={"User-Agent": "Mozilla/5.0"})
                            html2 = _ur.urlopen(req2, timeout=10).read().decode(errors="ignore")
                            pdfs = __import__("re").findall(r'href="([^"]+\.pdf[^"]*)"', html2, __import__("re").I)
                            for href in reversed(pdfs[:8]):
                                fila.insert(0, {"titulo": "PDF oficial", "link": _uj(link, href)})
                            if pdfs and len(texto) < 20000:
                                continue
                        except Exception:
                            pass
                    arq = DADOS / "documento_atual.json"
                    arq.write_text(json.dumps({"titulo": titulo, "url": link, "texto": texto},
                                              ensure_ascii=False), encoding="utf-8")
                    baixado = ""
                    try:
                        import urllib.request as _ur
                        req3 = _ur.Request(link, headers={"User-Agent": "Mozilla/5.0"})
                        bruto = _ur.urlopen(req3, timeout=30).read()
                        if bruto[:4] == b"%PDF":
                            pasta = Path.home() / "Downloads" / "Drika"
                            pasta.mkdir(parents=True, exist_ok=True)
                            nome_arq = "".join(c if c.isalnum() or c in " -_" else "_" for c in titulo)[:80] + ".pdf"
                            (pasta / nome_arq).write_bytes(bruto)
                            baixado = str(pasta / nome_arq)
                            print("-> PDF baixado em:", baixado)
                    except Exception as e:
                        print("-> nao baixou o PDF:", e)
                    try:
                        navigate_current(link)  # abre o PDF no Chrome pra ele ver
                    except Exception:
                        pass
                    print(f"-> documento achado e carregado: {titulo} ({len(texto)} caracteres) {link[:80]}")
                    return self.reply(200, {"ok": True, "titulo": titulo, "url": link, "baixado_em": baixado,
                                            "caracteres": len(texto), "inicio": texto[:2500]})
                return self.reply(404, {"erro": "nenhum resultado abriu com texto suficiente",
                                        "candidatos": candidatos, "erros": erros[:5]})
            except Exception as e:
                return self.reply(500, {"erro": str(e)})
        if u.path == "/doc/load":
            q = parse_qs(u.query)
            alvo = (q.get("url") or [""])[0]
            titulo = (q.get("titulo") or ["Documento"])[0][:160]
            try:
                texto = fetch_texto(alvo, limite=600000)
                if len(texto.strip()) < 200:
                    raise ValueError("nao consegui extrair texto desse PDF/pagina")
                arq = DADOS / "documento_atual.json"
                arq.write_text(json.dumps({"titulo": titulo, "url": alvo, "texto": texto},
                                          ensure_ascii=False), encoding="utf-8")
                print(f"-> documento carregado: {titulo} ({len(texto)} caracteres)")
                return self.reply(200, {"ok": True, "titulo": titulo,
                                        "caracteres": len(texto), "inicio": texto[:2500]})
            except Exception as e:
                return self.reply(500, {"erro": str(e)})
        if u.path == "/doc/query":
            pergunta = (parse_qs(u.query).get("q") or [""])[0].lower()
            arq = DADOS / "documento_atual.json"
            if not arq.exists():
                return self.reply(400, {"erro": "nenhum documento carregado ainda"})
            try:
                doc = json.loads(arq.read_text(encoding="utf-8"))
                texto = doc.get("texto", "")
                import re as _re, unicodedata as _ud
                def norm(s):
                    return _ud.normalize("NFKD", s.lower()).encode("ascii", "ignore").decode()
                termos = [w for w in _re.findall(r"[a-z0-9]{3,}", norm(pergunta))
                          if w not in {"que","qual","quais","como","para","sobre","edital","documento","manda","envia"}]
                trechos = []
                passo = 1500
                texto_norm = norm(texto)
                for i in range(0, len(texto), passo):
                    parte = texto[i:i+4000]
                    pontos = sum(texto_norm[i:i+4000].count(w) for w in termos)
                    if pontos:
                        trechos.append((pontos, i, parte))
                trechos.sort(reverse=True)
                escolhidos = []
                usados = []
                for _, i, p in trechos:
                    if any(abs(i - j) < 3000 for j in usados):
                        continue
                    usados.append(i); escolhidos.append(p)
                    if len(escolhidos) >= 8:
                        break
                # secao inteira: se a pergunta cita uma materia, traz do
                # titulo dela no anexo ate a proxima materia (conteudo completo)
                for w in termos:
                    if len(w) < 6:
                        continue
                    pos = texto_norm.rfind(w)
                    if pos > 0:
                        escolhidos.insert(0, texto[pos:pos+12000])
                        break
                escolhidos = escolhidos or [texto[:4000]]
                print(f"-> consulta no documento: {pergunta[:60]} ({len(escolhidos)} trechos)")
                return self.reply(200, {"ok": True, "titulo": doc.get("titulo"),
                                        "url": doc.get("url"), "trechos": escolhidos})
            except Exception as e:
                return self.reply(500, {"erro": str(e)})
        if u.path == "/fetch":
            alvo = (parse_qs(u.query).get("url") or [""])[0]
            try:
                texto = fetch_texto(alvo)
                print(f"-> leu pagina/PDF: {alvo[:80]} ({len(texto)} caracteres)")
                return self.reply(200, {"ok": True, "texto": texto})
            except Exception as e:
                return self.reply(500, {"erro": str(e)})
        if u.path == "/pdf":
            try:
                titulo = (parse_qs(u.query).get("titulo") or ["Resumo"])[0][:120]
                # texto vem no corpo? aqui via query curta; pagina usa POST /pc make_pdf
                return self.reply(400, {"erro": "use make_pdf"})
            except Exception as e:
                return self.reply(500, {"erro": str(e)})
        if u.path == "/pc/screenshot":
            try:
                qq = parse_qs(u.query)
                cx = float(qq["cx"][0]) if "cx" in qq else None
                cy = float(qq["cy"][0]) if "cy" in qq else None
                mime, b64, limites = pc_screenshot(cx, cy)
                print("-> PC: print da tela" + (" (zoom)" if cx is not None else ""))
                return self.reply(200, {"ok": True, "mime": mime, "b64": b64, "limites": limites})
            except Exception as e:
                return self.reply(500, {"erro": str(e) or "falhou o print"})
        if u.path in ("/tv/config", "/tv/key", "/tv/app", "/tv/ping", "/tv/sleep"):
            q = parse_qs(u.query)
            try:
                if u.path == "/tv/config":
                    ip = (q.get("ip") or [""])[0].strip()
                    if not ip:
                        raise ValueError("sem IP")
                    cfg_save(tv_ip=ip)
                    print("-> TV IP salvo:", ip)
                    threading.Thread(target=lambda: _tv_try(), daemon=True).start()
                    return self.reply(200, {"ok": True})
                if u.path == "/tv/ping":
                    cfg = cfg_load()
                    ip = cfg.get("tv_ip", "")
                    if not ip:
                        raise ValueError("IP da TV nao salvo")
                    import urllib.request
                    with urllib.request.urlopen(f"http://{ip}:8001/api/v2/", timeout=5) as r:
                        info = json.loads(r.read().decode(errors="ignore"))
                    nome = (info.get("device") or {}).get("name", "TV")
                    print("-> TV respondeu:", nome)
                    return self.reply(200, {"ok": True, "tv": nome})
                if u.path == "/tv/sleep":
                    minutos = max(1, min(240, int((q.get("min") or ["30"])[0])))
                    def desliga_depois():
                        time.sleep(minutos * 60)
                        try:
                            tv_key("KEY_POWER")
                        except Exception:
                            pass
                    threading.Thread(target=desliga_depois, daemon=True).start()
                    print(f"-> TV desliga em {minutos} min")
                    return self.reply(200, {"ok": True, "minutos": minutos})
                if u.path == "/tv/key":
                    k = (q.get("k") or [""])[0]
                    tv_key(k)
                    print("-> TV tecla:", k)
                    return self.reply(200, {"ok": True})
                tv_app((q.get("id") or [""])[0])
                print("-> TV app aberto")
                return self.reply(200, {"ok": True})
            except (ValueError, ConnectionError, OSError) as e:
                return self.reply(502, {"erro": str(e) or "falhou na TV"})
        try:
            action, what = plan(u.path, parse_qs(u.query))
            action()
        except ValueError as e:
            return self.reply(400, {"erro": str(e)})
        except OSError as e:
            return self.reply(500, {"erro": str(e) or "falhou"})
        print("->", what)
        self.reply(200, {"ok": True, "abriu": what})

    def do_POST(self):
        origem = self.headers.get("Origin", "")
        if not (origem.startswith("http://192.168.") or origem.startswith("http://drika.local")) \
                or not hmac.compare_digest(self.headers.get("X-Bridge-Token", ""), TOKEN):
            return self.reply(403, {"erro": "origem ou token nao autorizado"})
        path = urlparse(self.path).path
        n = int(self.headers.get("Content-Length") or 0)
        if n > MAX_HTML * 2:
            return self.reply(413, {"erro": "grande demais"})
        try:
            body = json.loads(self.rfile.read(n) or b"{}")
            if path == "/drive":
                acao = body.get("acao")
                if acao == "salvar":
                    nome = str(body.get("nome") or "arquivo-drika.txt")[:120]
                    conteudo = str(body.get("conteudo") or "")
                    import urllib.request, uuid
                    fronteira = uuid.uuid4().hex
                    meta = json.dumps({"name": nome}).encode()
                    payload = (f"--{fronteira}\r\nContent-Type: application/json; charset=UTF-8\r\n\r\n".encode()
                               + meta + f"\r\n--{fronteira}\r\nContent-Type: text/plain\r\n\r\n".encode()
                               + conteudo.encode() + f"\r\n--{fronteira}--".encode())
                    req = urllib.request.Request(
                        "https://www.googleapis.com/upload/drive/v3/files?uploadType=multipart",
                        data=payload, method="POST",
                        headers={"Authorization": "Bearer " + google_token(),
                                 "Content-Type": f"multipart/related; boundary={fronteira}"})
                    r = json.loads(urllib.request.urlopen(req, timeout=20).read())
                    print("-> Drive salvou:", nome)
                    return self.reply(200, {"ok": True, "id": r.get("id"), "nome": nome})
                if acao == "planilha_escrever":
                    fid = body.get("id"); faixa = body.get("faixa") or "A1"
                    valores = body.get("valores") or []
                    from urllib.parse import quote as _qt
                    r = google_api("PUT",
                        f"https://sheets.googleapis.com/v4/spreadsheets/{fid}/values/{_qt(faixa)}?valueInputOption=USER_ENTERED",
                        {"range": faixa, "values": valores})
                    print("-> Planilha atualizada:", faixa)
                    return self.reply(200, {"ok": True, "celulas": r.get("updatedCells")})
                return self.reply(400, {"erro": "acao desconhecida"})
            if path == "/state":
                arq = DADOS / "estado_drika.json"
                estado = {
                    "historico": (body.get("historico") or [])[-30:],
                    "eventos": (body.get("eventos") or [])[-80:],
                    "ultimo_assunto": str(body.get("ultimo_assunto") or "")[:300],
                    "atualizado": time.strftime("%Y-%m-%d %H:%M:%S"),
                }
                arq.write_text(json.dumps(estado, ensure_ascii=False), encoding="utf-8")
                return self.reply(200, {"ok": True})
            if path == "/memory":
                arq = DADOS / "memoria_drika.json"
                try:
                    dados = json.loads(arq.read_text(encoding="utf-8")) if arq.exists() else []
                except Exception:
                    dados = []
                texto = str(body.get("texto") or "").strip()[:500]
                if texto:
                    dados.append({"quando": time.strftime("%Y-%m-%d %H:%M"), "texto": texto})
                    arq.write_text(json.dumps(dados[-300:], ensure_ascii=False), encoding="utf-8")
                    print("-> memoria guardada:", texto[:80])
                return self.reply(200, {"ok": True})
            if path == "/page/write":
                page_write(body.get("html"))
                print(f"-> pagina gravada ({PAGE.stat().st_size} bytes)")
                return self.reply(200, {"ok": True})
            if path == "/pc":
                print("-> PC acao:", body.get("action"))
                what = pc_action(body)
                print("-> PC:", what)
                return self.reply(200, {"ok": True, "feito": what})
            if path == "/wa/draft":
                did = wa_draft(body.get("text"))
                print("-> WhatsApp: rascunho escrito")
                return self.reply(200, {"ok": True, "draft_id": did})
            if path == "/wa/send":
                wa_send(body.get("draft_id"))
                print("-> WhatsApp: ENVIADO")
                return self.reply(200, {"ok": True, "enviado": True})
            if path == "/wa/cancel":
                wa_cancel()
                print("-> WhatsApp: rascunho apagado")
                return self.reply(200, {"ok": True})
            return self.reply(404, {"erro": "rota desconhecida"})
        except (ValueError, json.JSONDecodeError) as e:
            return self.reply(400, {"erro": str(e)})
        except RuntimeError as e:
            return self.reply(500, {"erro": str(e)})

    def log_message(self, *a):
        pass


if __name__ == "__main__":
    import threading as _th
    _th.Thread(target=escuta_wakeword, daemon=True).start()
    # escuta na rede de casa; token + origem travam quem pode pedir acoes
    try:
        lan_ip = socket.gethostbyname(socket.gethostname())
    except Exception:
        lan_ip = "127.0.0.1"
    print(f"Ponte da Drika ouvindo na porta {PORT}  (Ctrl+C para parar)")
    print("Ponte versao 26-12 noite - atalhos, varredura e memoria fixa")
    print(f"IP deste PC na rede: {lan_ip}")
    print(f"Token da ponte: {TOKEN}")
    print("Cole os dois no secrets.h: BRIDGE_PC_IP e BRIDGE_TOKEN")
    if cfg_load().get("tv_ip"):
        threading.Thread(target=_tv_try, daemon=True).start()
    ThreadingHTTPServer(("0.0.0.0", PORT), Handler).serve_forever()
