"""
Muqet incubator dashboard (runs on the Windows laptop).

What it does:
  1. Listens for the QNX advisor's live UDP messages on port 5005.
  2. Serves a web page at http://localhost:8000 that updates ~10 times per second
     (Server-Sent Events).
  3. ESP32 BRIDGE: finds the ESP32 on USB by itself and connects it to QNX:
       ESP32 --USB serial--> this program --UDP 5006--> QNX "hw" process
       QNX "hw" --UDP--> this program (port 5007) --USB serial--> ESP32
     The bridge only copies lines. It makes no decisions about the heater.

Run it with:  python dashboard.py      (then open http://localhost:8000)
The ESP32 bridge needs pyserial once:  pip install pyserial
(Without it, or without a board plugged in, the dashboard still works for the simulation.)

Optional settings (environment variables):
  MUQET_SERIAL=COM5           use this port instead of searching
  MUQET_QNX_IP=192.168.56.101 where the QNX VM is

If Windows Firewall asks whether Python may communicate, allow it (Private and
Public), otherwise the QNX data can't reach this program.
"""

import json
import os
import socket
import threading
import time
import webbrowser
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer

UDP_PORT = int(os.environ.get("DASH_PORT", "5005"))
QNX_IP = os.environ.get("MUQET_QNX_IP", "192.168.56.101")
QNX_ESP_PORT = 5006      # QNX hw listens here for ESP32 data
BRIDGE_PORT = 5007       # we listen here for QNX's heater/alarm commands
# USB-serial chips used on ESP32 boards: CP2102 (Silicon Labs) and CH340/CH9102 (WCH)
ESP32_USB_IDS = {(0x10C4, 0xEA60), (0x1A86, 0x7523), (0x1A86, 0x55D4), (0x1A86, 0x55D3)}
HTTP_PORT = 8000
HERE = os.path.dirname(os.path.abspath(__file__))

_lock = threading.Lock()
_latest = None        # newest decoded message from QNX
_seq = 0              # increments on every message
_last_rx = 0.0        # when we last heard from QNX
_rx_count = 0
_esp = {"state": "off", "port": "", "lines": 0, "last": 0.0}   # bridge status for the page


def udp_listener():
    global _latest, _seq, _last_rx, _rx_count
    sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    sock.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
    sock.bind(("0.0.0.0", UDP_PORT))
    print(f"[dashboard] listening for QNX data on UDP port {UDP_PORT}")
    while True:
        data, addr = sock.recvfrom(65535)
        try:
            msg = json.loads(data.decode("utf-8"))
        except (UnicodeDecodeError, json.JSONDecodeError):
            continue
        with _lock:
            _latest = msg
            _seq += 1
            _last_rx = time.time()
            _rx_count += 1
            if _rx_count == 1:
                print(f"[dashboard] receiving data from QNX at {addr[0]}")


# ---------------------------------------------------------------- ESP32 bridge
def find_esp32_port(list_ports):
    forced = os.environ.get("MUQET_SERIAL")
    if forced:
        return forced
    for p in list_ports.comports():
        if (p.vid, p.pid) in ESP32_USB_IDS:
            return p.device
    for p in list_ports.comports():  # fallback: anything that looks like a USB serial chip
        d = (p.description or "").upper()
        if "CP210" in d or "CH340" in d or "CH910" in d or "USB SERIAL" in d:
            return p.device
    return None


def esp32_bridge():
    try:
        import serial
        from serial.tools import list_ports
    except ImportError:
        _esp["state"] = "no-pyserial"
        print("[bridge] pyserial not installed -> ESP32 bridge off (run:  pip install pyserial)")
        return

    udp = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    udp.bind(("0.0.0.0", BRIDGE_PORT))
    udp.settimeout(0.2)
    port_lock = threading.Lock()
    ser_box = {"ser": None}

    def qnx_to_esp32():
        # commands from QNX hw ("H,..", "A,..", "N,..") -> ESP32
        while True:
            try:
                data, _ = udp.recvfrom(512)
            except socket.timeout:
                continue
            except OSError:
                continue
            with port_lock:
                ser = ser_box["ser"]
                if ser is None:
                    continue
                try:
                    ser.write(data if data.endswith(b"\n") else data + b"\n")
                except Exception:
                    pass  # the reader loop notices a broken port and reconnects

    threading.Thread(target=qnx_to_esp32, daemon=True).start()

    announced_missing = False
    while True:
        dev = find_esp32_port(list_ports)
        if dev is None:
            _esp["state"], _esp["port"] = "searching", ""
            if not announced_missing:
                print("[bridge] no ESP32 found on USB yet (still looking; the simulation works without it)")
                announced_missing = True
            time.sleep(1.0)
            continue
        try:
            ser = serial.Serial(dev, 115200, timeout=0.1)
        except Exception as e:
            _esp["state"], _esp["port"] = "busy", dev
            print(f"[bridge] can't open {dev}: {e}  (close Arduino IDE's Serial Monitor?)")
            time.sleep(2.0)
            continue
        print(f"[bridge] ESP32 connected on {dev} -> forwarding to QNX {QNX_IP}:{QNX_ESP_PORT}")
        announced_missing = False
        _esp["state"], _esp["port"] = "connected", dev
        with port_lock:
            ser_box["ser"] = ser
        try:
            while True:
                raw = ser.readline()
                if not raw:
                    continue
                line = raw.decode("ascii", "replace").strip()
                if line.startswith("D,"):
                    udp.sendto(line.encode("ascii"), (QNX_IP, QNX_ESP_PORT))
                    _esp["lines"] += 1
                    _esp["last"] = time.time()
                elif line:
                    print(f"[esp32] {line}")   # startup messages, comments
        except Exception as e:
            print(f"[bridge] lost {dev}: {e}")
        with port_lock:
            ser_box["ser"] = None
        try:
            ser.close()
        except Exception:
            pass
        _esp["state"] = "searching"
        time.sleep(1.0)


def esp_status():
    st = dict(_esp)
    st["fresh"] = st["state"] == "connected" and time.time() - st["last"] < 1.5
    st.pop("last", None)
    return st


class Handler(BaseHTTPRequestHandler):
    def log_message(self, *args):  # keep the console quiet
        pass

    def do_GET(self):
        if self.path in ("/", "/index.html"):
            with open(os.path.join(HERE, "index.html"), "rb") as f:
                body = f.read()
            self.send_response(200)
            self.send_header("Content-Type", "text/html; charset=utf-8")
            self.send_header("Content-Length", str(len(body)))
            self.end_headers()
            self.wfile.write(body)
            return

        if self.path == "/events":
            self.send_response(200)
            self.send_header("Content-Type", "text/event-stream; charset=utf-8")
            self.send_header("Cache-Control", "no-cache")
            self.end_headers()
            last_sent = -1
            last_ping = 0.0
            try:
                while True:
                    with _lock:
                        seq, msg, age = _seq, _latest, time.time() - _last_rx
                    now = time.time()
                    if seq != last_sent and msg is not None:
                        payload = dict(msg)
                        payload["_connected"] = age < 1.5
                        payload["_esp"] = esp_status()
                        self.wfile.write(b"data: " + json.dumps(payload, ensure_ascii=False).encode("utf-8") + b"\n\n")
                        self.wfile.flush()
                        last_sent = seq
                        last_ping = now
                    elif now - last_ping > 1.0:
                        status = {"_connected": age < 1.5, "_status_only": True, "_esp": esp_status()}
                        self.wfile.write(b"data: " + json.dumps(status).encode("utf-8") + b"\n\n")
                        self.wfile.flush()
                        last_ping = now
                    time.sleep(0.05)
            except (BrokenPipeError, ConnectionResetError, ConnectionAbortedError):
                return

        self.send_response(404)
        self.end_headers()


def main():
    threading.Thread(target=udp_listener, daemon=True).start()
    threading.Thread(target=esp32_bridge, daemon=True).start()
    server = ThreadingHTTPServer(("127.0.0.1", HTTP_PORT), Handler)
    url = f"http://localhost:{HTTP_PORT}"
    print(f"[dashboard] open {url}  (Ctrl+C to stop)")
    if os.environ.get("DASH_NO_BROWSER") is None:
        threading.Timer(1.0, lambda: webbrowser.open(url)).start()
    try:
        server.serve_forever()
    except KeyboardInterrupt:
        pass


if __name__ == "__main__":
    main()
