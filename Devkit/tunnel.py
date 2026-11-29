#!/usr/bin/env python3
"""Host end of the serial TCP tunnel (see tunnel/sertun.c).

    Devkit/tunnel.py                       # attach to the emulator's UART3 (127.0.0.1:5557)
    Devkit/tunnel.py --forward 8080:8080   # also: host port 8080 -> guest 127.0.0.1:8080
    Devkit/tunnel.py --proxy http://127.0.0.1:3128    # upstream HTTP proxy ($HTTPS_PROXY by default)

Guest to host: sertun.exe listens on 127.0.0.1:8443 in the guest as a CONNECT
proxy; each connection becomes a channel here and this script opens the real
TCP connection, directly or through an upstream HTTP CONNECT proxy.
Host to guest: every --forward makes a local port reach a server in the guest.
Up to 8 connections in each direction share the line.
"""
import argparse, os, socket, sys, threading, urllib.parse

CONNECT, OK, FAIL, DATA, CLOSE, RCONNECT = 1, 2, 3, 4, 5, 6

class Serial:
    def __init__(self, host, port):
        self.s = socket.create_connection((host, port))
        self.s.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)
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
        while self.read_exact(1) != b"\xa5":
            pass
        t, ch, lo, hi = self.read_exact(4)
        return t, ch, self.read_exact(lo | (hi << 8))
    def send_frame(self, t, ch, payload=b""):
        with self.lock:
            self.s.sendall(bytes([0xA5, t, ch, len(payload) & 255, len(payload) >> 8]) + payload)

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

class Channel:
    def __init__(self):
        self.sock = None
        self.closed = False          # CLOSE sent or received
        self.answer = threading.Event()
        self.ok = False

class Tunnel:
    def __init__(self, ser, proxy, quiet):
        self.ser, self.proxy, self.quiet = ser, proxy, quiet
        self.ch = {}
        self.lock = threading.Lock()

    def log(self, *a):
        if not self.quiet:
            print(*a, flush=True)

    def relay_down(self, n):
        """socket -> serial for channel n"""
        c = self.ch[n]
        try:
            while True:
                d = c.sock.recv(2048)
                if not d:
                    break
                self.ser.send_frame(DATA, n, d)
        except OSError:
            pass
        if not c.closed:
            c.closed = True
            self.ser.send_frame(CLOSE, n)

    def connect(self, n, target):
        c = self.ch[n]
        try:
            c.sock = open_target(target, self.proxy)
            c.sock.settimeout(None)
            self.ser.send_frame(OK, n)
            self.log(f"ch {n}: connected {target}")
            self.relay_down(n)
        except OSError as e:
            self.log(f"ch {n}: connect {target} failed: {e}")
            c.closed = True
            self.ser.send_frame(FAIL, n, str(e).encode()[:120])

    def forward(self, lport, gport):
        l = socket.socket(); l.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
        l.bind(("127.0.0.1", lport)); l.listen(8)
        self.log(f"forward: 127.0.0.1:{lport} -> guest 127.0.0.1:{gport}")
        while True:
            s, _ = l.accept()
            with self.lock:
                n = next((i for i in range(8, 16) if i not in self.ch or self.ch[i].closed and self.ch[i].sock is None), None)
                if n is None:
                    s.close(); continue
                c = self.ch[n] = Channel()
            c.sock = s
            self.ser.send_frame(RCONNECT, n, str(gport).encode())
            if not c.answer.wait(10) or not c.ok:
                self.log(f"ch {n}: guest refused port {gport}")
                s.close(); c.sock = None; c.closed = True
                continue
            threading.Thread(target=self._fwd_relay, args=(n,), daemon=True).start()

    def _fwd_relay(self, n):
        self.relay_down(n)
        c = self.ch[n]
        try: c.sock.close()
        except OSError: pass
        c.sock = None

    def run(self):
        while True:
            t, n, payload = self.ser.recv_frame()
            c = self.ch.get(n)
            if t == CONNECT:
                self.ch[n] = Channel()
                threading.Thread(target=self.connect, args=(n, payload.decode(errors="replace")), daemon=True).start()
            elif t in (OK, FAIL) and c:
                c.ok = t == OK; c.answer.set()
            elif t == DATA and c and c.sock:
                try:
                    c.sock.sendall(payload)
                except OSError:
                    pass
            elif t == CLOSE and c:
                was = c.closed
                c.closed = True
                if c.sock:
                    try: c.sock.shutdown(socket.SHUT_RDWR)
                    except OSError: pass
                if not was:
                    self.ser.send_frame(CLOSE, n)

def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--host", default="127.0.0.1")
    ap.add_argument("--port", type=int, default=5557, help="QEMU serial TCP port of the guest's COM3:")
    ap.add_argument("--proxy", default=os.environ.get("HTTPS_PROXY") or os.environ.get("https_proxy"),
                    help="upstream HTTP CONNECT proxy URL (default: $HTTPS_PROXY)")
    ap.add_argument("--direct", action="store_true", help="ignore $HTTPS_PROXY")
    ap.add_argument("--forward", action="append", default=[], metavar="HOSTPORT:GUESTPORT",
                    help="listen on a host port and connect it to a guest port (repeatable)")
    ap.add_argument("--quiet", action="store_true")
    a = ap.parse_args()
    proxy = None if a.direct else a.proxy
    t = Tunnel(Serial(a.host, a.port), proxy, a.quiet)
    print(f"tunnel: serial {a.host}:{a.port}, upstream {'proxy ' + proxy if proxy else 'direct'}", flush=True)
    for f in a.forward:
        lp, gp = (int(x) for x in f.split(":"))
        threading.Thread(target=t.forward, args=(lp, gp), daemon=True).start()
    t.run()

if __name__ == "__main__":
    try:
        main()
    except (KeyboardInterrupt, EOFError) as e:
        print(f"tunnel: {e or 'stopped'}", file=sys.stderr)
