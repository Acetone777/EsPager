#!/usr/bin/env python3
"""PC agent for the ESP32 universal remote.

Run on the Windows PC. The ESP32 finds this agent in the local network (UDP
discovery) and calls it over HTTP to:
  - shut down / reboot / sleep / lock the PC
  - send media keys (play/pause, next, prev, volume)
The agent also sends Windows toast notifications to the ESP32 automatically
and accepts POST /notify.

Usage:
  python pc_agent.py --port 8765 --esp32 192.168.1.50
  python pc_agent.py --port 8765              (ESP32 IP comes from /hello)
"""
import argparse
import asyncio
import ctypes
import json
import os
import socket
import subprocess
import sys
import threading
import time
import urllib.parse
import urllib.request
import uuid
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer

ESP32 = ""
DISCOVER_MSG = b"ESP32-REMOTE-DISCOVER"
ESP32_LOCK = threading.Lock()
BASE_DIR = os.path.dirname(os.path.abspath(__file__))
STATE_FILE = os.path.join(BASE_DIR, "esp32_ip.txt")
LOG_FILE = os.path.join(BASE_DIR, "pc_agent.log")
LOG_LOCK = threading.Lock()
SEEN = set()

# Hardware temperatures for /status. -1 = unknown.
TEMP_LOCK = threading.Lock()
CPU_TEMP = -1
GPU_TEMP = -1
CREATE_NO_WINDOW = 0x08000000


def log(msg):
    line = "%s %s" % (time.strftime("%Y-%m-%d %H:%M:%S"), msg)
    try:
        with LOG_LOCK:
            with open(LOG_FILE, "a", encoding="utf-8") as f:
                f.write(line + "\n")
    except OSError:
        pass
    if sys.stdout is not None:
        try:
            print(line, flush=True)
        except Exception:
            pass

VK = {
    "mute": 0xAD,
    "volup": 0xAF,
    "voldown": 0xAE,
    "next": 0xB0,
    "prev": 0xB1,
    "playpause": 0xB3,
}


def get_esp32():
    with ESP32_LOCK:
        return ESP32


def set_esp32(ip):
    global ESP32
    with ESP32_LOCK:
        ESP32 = ip
        try:
            with open(STATE_FILE, "w") as f:
                f.write(ip)
        except OSError:
            pass


def load_esp32():
    global ESP32
    with ESP32_LOCK:
        if ESP32:
            return ESP32
        try:
            with open(STATE_FILE) as f:
                ESP32 = f.read().strip()
        except OSError:
            ESP32 = ""
        return ESP32


def press_key(vk):
    user32 = ctypes.windll.user32
    user32.keybd_event(vk, 0, 0, 0)
    user32.keybd_event(vk, 0, 0x0002, 0)


def run_cmd(action):
    if action == "shutdown":
        subprocess.Popen(["shutdown", "/s", "/t", "0"])
    elif action == "reboot":
        subprocess.Popen(["shutdown", "/r", "/t", "0"])
    elif action == "sleep":
        subprocess.Popen(["rundll32.exe", "powrprof.dll,SetSuspendState", "0,1,0"])
    elif action == "lock":
        ctypes.windll.user32.LockWorkStation()
    elif action in VK:
        press_key(VK[action])
    else:
        return False, "unknown action"
    return True, "ok"


def forward_notify(title, msg, src):
    esp = get_esp32()
    if not esp:
        return False, "esp32 not set (device must find the PC first, or use --esp32 IP)"
    data = urllib.parse.urlencode({"title": title, "msg": msg, "src": src}).encode()
    req = urllib.request.Request("http://%s/notify" % esp, data=data)
    with urllib.request.urlopen(req, timeout=5) as r:
        return True, r.read().decode(errors="replace")


def local_mac():
    node = uuid.getnode()
    if node & 0x010000000000:  # multicast bit: not a real hardware MAC
        return ""
    return ":".join("%02X" % ((node >> (8 * i)) & 0xFF) for i in reversed(range(6)))


def mac_for_ip(ip):
    """Real hardware MAC of the adapter that owns `ip` (Windows)."""
    if not ip or sys.platform != "win32":
        return ""
    try:
        from ctypes import wintypes

        class IP_ADDR_STRING(ctypes.Structure):
            pass

        IP_ADDR_STRING._fields_ = [
            ("Next", ctypes.POINTER(IP_ADDR_STRING)),
            ("IpAddress", ctypes.c_char * 16),
            ("IpMask", ctypes.c_char * 16),
            ("Context", wintypes.DWORD),
        ]

        class IP_ADAPTER_INFO(ctypes.Structure):
            pass

        IP_ADAPTER_INFO._fields_ = [
            ("Next", ctypes.POINTER(IP_ADAPTER_INFO)),
            ("ComboIndex", wintypes.DWORD),
            ("AdapterName", ctypes.c_char * 260),
            ("Description", ctypes.c_char * 132),
            ("AddressLength", wintypes.UINT),
            ("Address", ctypes.c_ubyte * 8),
            ("Index", wintypes.DWORD),
            ("Type", wintypes.UINT),
            ("DhcpEnabled", wintypes.UINT),
            ("CurrentIpAddress", ctypes.POINTER(IP_ADDR_STRING)),
            ("IpAddressList", IP_ADDR_STRING),
            ("GatewayList", IP_ADDR_STRING),
            ("DhcpServer", IP_ADDR_STRING),
            ("HaveWins", wintypes.BOOL),
            ("PrimaryWinsServer", IP_ADDR_STRING),
            ("SecondaryWinsServer", IP_ADDR_STRING),
            ("LeaseObtained", wintypes.DWORD),
            ("LeaseExpires", wintypes.DWORD),
        ]

        iphlpapi = ctypes.windll.iphlpapi
        size = wintypes.ULONG(0)
        iphlpapi.GetAdaptersInfo(None, ctypes.byref(size))
        if size.value == 0:
            return ""
        buf = ctypes.create_string_buffer(size.value)
        if iphlpapi.GetAdaptersInfo(buf, ctypes.byref(size)) != 0:
            return ""
        info = ctypes.cast(buf, ctypes.POINTER(IP_ADAPTER_INFO))
        while info:
            a = info.contents
            if a.AddressLength == 6:
                cur = ctypes.byref(a.IpAddressList)
                while cur:
                    s = cur.contents
                    if s.IpAddress.decode(errors="ignore") == ip:
                        return ":".join("%02X" % a.Address[i] for i in range(6))
                    if not s.Next:
                        break
                    cur = s.Next
            info = a.Next
    except Exception:
        pass
    return ""


def my_mac(esp_ip=""):
    return mac_for_ip(local_ip_for(esp_ip)) or local_mac()


def discovery_loop(port, agent_port):
    sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    sock.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
    sock.setsockopt(socket.SOL_SOCKET, socket.SO_BROADCAST, 1)
    sock.bind(("0.0.0.0", port))
    log("Discovery on UDP port %d (for the ESP32)" % port)
    while True:
        try:
            data, addr = sock.recvfrom(256)
        except OSError:
            continue
        if data.strip() != DISCOVER_MSG:
            continue
        reply = json.dumps({
            "ok": True,
            "service": "esp32-remote",
            "host": socket.gethostname(),
            "port": agent_port,
            "mac": my_mac(addr[0]),
        }).encode()
        try:
            sock.sendto(reply, addr)
        except OSError:
            pass


def local_ip_for(host):
    s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    try:
        s.connect((host, 9))
        return s.getsockname()[0]
    except OSError:
        return ""
    finally:
        s.close()


def announce_loop(agent_port, announce_port=8767, interval=5):
    """Tell the ESP32 our IP and MAC even across networks (unicast UDP)."""
    while True:
        esp = get_esp32()
        if esp:
            ip = local_ip_for(esp)
            if ip:
                mac = mac_for_ip(ip) or local_mac()
                payload = json.dumps({
                    "ok": True,
                    "service": "esp32-remote",
                    "event": "announce",
                    "ip": ip,
                    "host": socket.gethostname(),
                    "port": agent_port,
                    "mac": mac,
                }).encode()
                try:
                    s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
                    s.sendto(payload, (esp, announce_port))
                    s.close()
                except OSError:
                    pass
        time.sleep(interval)


def extract_notification(n):
    app = ""
    try:
        app = n.app_info.display_info.display_name or ""
    except Exception:
        pass
    if not app:
        try:
            aumid = n.app_info.app_user_model_id or ""
            app = aumid.split("!")[0].split(".")[-1] or "PC"
        except Exception:
            app = "PC"
    texts = []
    try:
        visual = n.notification.visual
        for b in visual.bindings:
            t = [e.text for e in b.get_text_elements() if e.text]
            if t:
                texts = t
                break
    except Exception:
        pass
    title = texts[0] if texts else app
    msg = "\n".join(texts[1:]) if len(texts) > 1 else ""
    return app, title, msg


def list_current_toasts():
    try:
        from winrt.windows.ui.notifications.management import UserNotificationListener
        from winrt.windows.ui.notifications import NotificationKinds

        async def fetch():
            l = UserNotificationListener.current
            items = await l.get_notifications_async(NotificationKinds.TOAST)
            out = []
            for n in items:
                app, title, msg = extract_notification(n)
                out.append({"app": app, "title": title, "msg": msg})
            return out

        return asyncio.run(fetch())
    except Exception as e:
        return [{"error": str(e)}]


def toast_loop():
    try:
        from winrt.windows.ui.notifications.management import (
            UserNotificationListener,
            UserNotificationListenerAccessStatus,
        )
        from winrt.windows.ui.notifications import NotificationKinds
    except Exception as e:
        log("Toast capture off (winrt not installed): %s" % e)
        log("Install: python -m pip install winrt-Windows.UI.Notifications winrt-Windows.UI.Notifications.Management winrt-Windows.ApplicationModel")
        return

    async def watch():
        listener = UserNotificationListener.current
        status = listener.get_access_status()
        if status != UserNotificationListenerAccessStatus.ALLOWED:
            try:
                status = await listener.request_access_async()
            except Exception as e:
                log("Notification access request failed: %s" % e)
        if status != UserNotificationListenerAccessStatus.ALLOWED:
            log("Toast capture: access not allowed (status %s). Allow it in Windows Settings > Privacy > Notifications." % status)
            return
        items = await listener.get_notifications_async(NotificationKinds.TOAST)
        for n in items:
            SEEN.add((n.id, str(n.creation_time)))
        log("Toast capture: on (%d existing skipped)" % len(items))
        while True:
            try:
                items = await listener.get_notifications_async(NotificationKinds.TOAST)
                for n in items:
                    key = (n.id, str(n.creation_time))
                    if key in SEEN:
                        continue
                    SEEN.add(key)
                    app, title, msg = extract_notification(n)
                    try:
                        ok, info = forward_notify(title, msg, app)
                        log("Toast -> ESP32 [%s] %s: %s (%s)" % (app, title, msg[:60], "ok" if ok else info))
                    except Exception as e:
                        log("Toast [%s] %s: %s -> ESP32 failed: %s" % (app, title, msg[:60], e))
                if len(SEEN) > 2000:
                    SEEN.clear()
                    for n in items:
                        SEEN.add((n.id, str(n.creation_time)))
            except Exception as e:
                log("Toast poll error: %s" % e)
            await asyncio.sleep(0.4)

    asyncio.run(watch())


def _read_cpu_temp():
    # ACPI thermal zone temperature (max of zones), in degrees C.
    ps = (
        "$t=Get-CimInstance -Namespace root/WMI -ClassName MSAcpi_ThermalZoneTemperature "
        "-ErrorAction SilentlyContinue | ForEach-Object { $_.CurrentTemperature/10-273.15 }; "
        "if($t){[math]::Round(($t | Measure-Object -Maximum).Maximum,0)}"
    )
    try:
        r = subprocess.run(
            ["powershell", "-NoProfile", "-NonInteractive", "-Command", ps],
            capture_output=True, text=True, timeout=8,
            creationflags=CREATE_NO_WINDOW,
        )
        s = r.stdout.strip()
        if s:
            return int(round(float(s.replace(",", "."))))
    except Exception:
        pass
    return -1


class _AdlTemperature(ctypes.Structure):
    _fields_ = [("iSize", ctypes.c_int), ("iTemperature", ctypes.c_int)]


class _AdlGpu:
    """Reads the AMD GPU temperature through atiadlxx.dll."""
    MALLOC = ctypes.CFUNCTYPE(ctypes.c_void_p, ctypes.c_int)

    def __init__(self):
        self.lib = None
        self.ctx = ctypes.c_void_p()
        self.adapter = -1
        self._bufs = []
        try:
            self.lib = ctypes.WinDLL(r"C:\Windows\System32\atiadlxx.dll")
            cb = self.MALLOC(self._malloc_cb)
            if self.lib.ADL2_Main_Control_Create(cb, 1, ctypes.byref(self.ctx)) != 0:
                self.lib = None
                return
            self._cb = cb
            num = ctypes.c_int()
            if self.lib.ADL2_Adapter_NumberOfAdapters_Get(self.ctx, ctypes.byref(num)) != 0:
                return
            for i in range(num.value):
                active = ctypes.c_int()
                if self.lib.ADL2_Adapter_Active_Get(self.ctx, i, ctypes.byref(active)) == 0 and active.value == 1:
                    self.adapter = i
                    break
        except Exception:
            self.lib = None

    def _malloc_cb(self, size):
        b = ctypes.create_string_buffer(max(size, 8))
        self._bufs.append(b)
        return ctypes.addressof(b)

    def read(self):
        if not self.lib or self.adapter < 0:
            return -1
        try:
            t = _AdlTemperature()
            t.iSize = ctypes.sizeof(_AdlTemperature)
            if self.lib.ADL2_Overdrive5_Temperature_Get(self.ctx, self.adapter, 0, ctypes.byref(t)) == 0:
                return int(round(t.iTemperature / 1000.0))
        except Exception:
            pass
        return -1


class _NvmlGpu:
    """Reads an NVIDIA GPU temperature through nvml.dll (comes with the driver)."""

    def __init__(self):
        self.lib = None
        self.handle = ctypes.c_void_p()
        try:
            self.lib = ctypes.WinDLL("nvml.dll")
            if self.lib.nvmlInit_v2() != 0:
                self.lib = None
                return
            if self.lib.nvmlDeviceGetHandleByIndex_v2(0, ctypes.byref(self.handle)) != 0:
                self.lib = None
        except Exception:
            self.lib = None

    def read(self):
        if not self.lib:
            return -1
        try:
            t = ctypes.c_uint(0)
            # Sensor 0 is NVML_TEMPERATURE_GPU.
            if self.lib.nvmlDeviceGetTemperature(self.handle, 0, ctypes.byref(t)) == 0:
                return int(t.value)
        except Exception:
            pass
        return -1


def temp_loop():
    global CPU_TEMP, GPU_TEMP
    nv = _NvmlGpu()   # NVIDIA
    gpu = _AdlGpu()   # AMD
    i = 0
    while True:
        if i % 3 == 0:
            cpu = _read_cpu_temp()
            with TEMP_LOCK:
                CPU_TEMP = cpu
        g = nv.read()
        if g < 0:
            g = gpu.read()
        with TEMP_LOCK:
            GPU_TEMP = g
        i += 1
        time.sleep(5)


class Handler(BaseHTTPRequestHandler):
    disable_nagle_algorithm = True  # send the reply at once (low latency)

    def _json(self, obj, code=200):
        body = json.dumps(obj).encode()
        self.send_response(code)
        self.send_header("Content-Type", "application/json")
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        self.wfile.write(body)

    def do_GET(self):
        parsed = urllib.parse.urlparse(self.path)
        q = urllib.parse.parse_qs(parsed.query)
        if parsed.path == "/cmd":
            action = (q.get("action") or [""])[0]
            ok, info = run_cmd(action)
            self._json({"ok": ok, "action": action, "info": info}, 200 if ok else 400)
        elif parsed.path == "/status":
            with TEMP_LOCK:
                cpu_t, gpu_t = CPU_TEMP, GPU_TEMP
            self._json({"ok": True, "host": socket.gethostname(), "esp32": get_esp32(),
                        "cpu_temp": cpu_t, "gpu_temp": gpu_t})
        elif parsed.path == "/hello":
            ip = (q.get("ip") or [""])[0]
            if ip:
                set_esp32(ip)
                log("ESP32 registered: %s" % ip)
            self._json({"ok": True, "esp32": get_esp32(),
                        "mac": my_mac(ip), "host": socket.gethostname()})
        elif parsed.path == "/toasts":
            # Diagnostic: what Windows currently shows in the Notification Center.
            self._json({"ok": True, "toasts": list_current_toasts()})
        else:
            self._json({"ok": False, "err": "not found"}, 404)

    def do_POST(self):
        parsed = urllib.parse.urlparse(self.path)
        length = int(self.headers.get("Content-Length", 0))
        body = self.rfile.read(length).decode(errors="replace") if length else ""
        if parsed.path == "/notify":
            form = urllib.parse.parse_qs(body)
            title = (form.get("title") or [""])[0]
            msg = (form.get("msg") or [""])[0]
            src = (form.get("src") or ["PC"])[0]
            try:
                ok, info = forward_notify(title, msg, src)
            except Exception as e:
                ok, info = False, str(e)
            self._json({"ok": ok, "info": info}, 200 if ok else 502)
        else:
            self._json({"ok": False, "err": "not found"}, 404)

    def log_message(self, fmt, *args):
        log("%s - %s" % (self.address_string(), fmt % args))


class AgentServer(ThreadingHTTPServer):
    def handle_error(self, request, client_address):
        import traceback
        log("request error from %s: %s" % (client_address, traceback.format_exc().strip().splitlines()[-1]))


def main():
    global ESP32
    ap = argparse.ArgumentParser()
    ap.add_argument("--port", type=int, default=8765)
    ap.add_argument("--bind", default="0.0.0.0")
    ap.add_argument("--discover-port", type=int, default=8766,
                    help="UDP port the ESP32 uses to find this PC (0 = off)")
    ap.add_argument("--esp32", default="", help="ESP32 IP to forward notifications to")
    args = ap.parse_args()
    if args.esp32:
        set_esp32(args.esp32)
    else:
        load_esp32()
    srv = AgentServer((args.bind, args.port), Handler)
    log("PC agent on http://<pc-ip>:%d  ESP32=%s" % (args.port, get_esp32() or "waiting for /hello"))
    if args.discover_port > 0:
        threading.Thread(target=discovery_loop, args=(args.discover_port, args.port),
                         daemon=True).start()
    threading.Thread(target=announce_loop, args=(args.port,), daemon=True).start()
    threading.Thread(target=toast_loop, daemon=True).start()
    threading.Thread(target=temp_loop, daemon=True).start()
    try:
        srv.serve_forever()
    except KeyboardInterrupt:
        pass


if __name__ == "__main__":
    main()
