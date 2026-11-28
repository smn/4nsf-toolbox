#!/usr/bin/env python3
"""Host end of the serial TCP tunnel (see tunnel/sertun.c).

    Devkit/tunnel.py                 # attach to the emulator's UART3 (127.0.0.1:5557)
    Devkit/tunnel.py --port 5557 --proxy http://127.0.0.1:3128   # upstream HTTP proxy

In the guest, sertun.exe COM3: listens on 127.0.0.1:8443 as a CONNECT proxy
and sends each connection request here as a frame; this script opens the real
TCP connection (directly, or through an upstream HTTP CONNECT proxy, which it
also takes from $HTTPS_PROXY) and relays bytes both ways. One connection at a
time, which is all the sample needs.
"""
import argparse, os, socket, sys, threading, urllib.parse

CONNECT, OK, FAIL, DATA, CLOSE = 1, 2, 3, 4, 5

def frame(t, payload=b""):
    return bytes([0xA5, t, len(payload) & 255, len(payload) >> 8]) + payload

class Serial:
    def __init__(self, host, port):
        self.s = socket.create_connection((host, port))
        self.lock = threading.Lock()
    def read_exact(self, n):
        buf = b""
        while len(buf) < n:
            c = self.s.recv(n - len(buf))
            if not c:
                raise EOFError("serial link closed")
            buf += c
        return buf
    def recv_frame(self):
        while True:
            b = self.read_exact(1)
            if b == b"\xa5":
                break
        t, lo, hi = self.read_exact(3)
        return t, self.read_exact(lo | (hi << 8))
    def send_frame(self, t, payload=b""):
        with self.lock:
            self.s.sendall(frame(t, payload))

def open_target(target, proxy):
    host, _, port = target.rpartition(":")
    port = int(port)
    if not proxy:
        return socket.create_connection((host, port), timeout=20)
    u = urllib.parse.urlparse(proxy)
    s = socket.create_connection((u.hostname, u.port), timeout=20)
    s.sendall(f"CONNECT {host}:{port} HTTP/1.1\r\nHost: {host}:{port}\r\n\r\n".encode())
    resp = b""
    while b"\r\n\r\n" not in resp:
        c = s.recv(1024)
        if not c:
            raise OSError("proxy closed")
        resp += c
    line = resp.split(b"\r\n", 1)[0].decode(errors="replace")
    if " 200 " not in line:
        s.close()
        raise OSError(f"proxy: {line}")
    return s

def relay(ser, tgt, closed):
    """target -> serial"""
    try:
        while True:
            d = tgt.recv(2048)
            if not d:
                break
            ser.send_frame(DATA, d)
    except OSError:
        pass
    if not closed.is_set():
        closed.set()
        ser.send_frame(CLOSE)

def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--host", default="127.0.0.1")
    ap.add_argument("--port", type=int, default=5557, help="QEMU serial TCP port of the guest's COM3:")
    ap.add_argument("--proxy", default=os.environ.get("HTTPS_PROXY") or os.environ.get("https_proxy"),
                    help="upstream HTTP CONNECT proxy URL (default: $HTTPS_PROXY)")
    ap.add_argument("--direct", action="store_true", help="ignore $HTTPS_PROXY")
    a = ap.parse_args()
    proxy = None if a.direct else a.proxy
    ser = Serial(a.host, a.port)
    print(f"tunnel: serial {a.host}:{a.port}, upstream {'proxy ' + proxy if proxy else 'direct'}", flush=True)
    tgt = None
    closed = threading.Event()
    while True:
        t, payload = ser.recv_frame()
        if t == CONNECT:
            target = payload.decode(errors="replace")
            try:
                tgt = open_target(target, proxy)
                tgt.settimeout(None)
                closed = threading.Event()
                ser.send_frame(OK)
                print(f"connected {target}", flush=True)
                threading.Thread(target=relay, args=(ser, tgt, closed), daemon=True).start()
            except OSError as e:
                print(f"connect {target} failed: {e}", flush=True)
                ser.send_frame(FAIL, str(e).encode()[:200])
        elif t == DATA and tgt:
            try:
                tgt.sendall(payload)
            except OSError:
                pass
        elif t == CLOSE and tgt:
            print("guest closed", flush=True)
            try:
                tgt.shutdown(socket.SHUT_RDWR)
            except OSError:
                pass
            tgt.close(); tgt = None
            if not closed.is_set():
                closed.set()
                ser.send_frame(CLOSE)

if __name__ == "__main__":
    try:
        main()
    except (KeyboardInterrupt, EOFError) as e:
        print(f"tunnel: {e or 'stopped'}", file=sys.stderr)
