#!/usr/bin/env python3
"""Decode AppCom datagrams from an acspy.log hex dump (or raw bytes).

Wire format (reverse engineered from NgAppCom.dll traffic in the emulator):
    u32 ticket        0 for plain messages, a counter for sync requests/answers
    u32 sender_port   the UDP port of the sending application (its NgAppCom.xml <Port>)
    variant           List[ Int(msg_id), payload_variant ]
variant = u32 type, then: 4 List -> u32 count, count variants
                           6 Binary -> u32 length, bytes, zero padding to a multiple of 4
                                       (strings travel as UTF-8 without terminator)
                           8 Int -> i32     (other types: see decode_variant)

    acdecode.py acspy.log
"""
import re, struct, sys

def decode_variant(b, off):
    t, = struct.unpack_from("<I", b, off); off += 4
    if t == 4:
        n, = struct.unpack_from("<I", b, off); off += 4
        items = []
        for _ in range(n):
            v, off = decode_variant(b, off)
            items.append(v)
        return items, off
    if t == 6:
        n, = struct.unpack_from("<I", b, off); off += 4
        raw = b[off:off + n]; off += (n + 3) & ~3          # data is zero-padded to a multiple of 4
        return ("bin", raw), off
    if t == 8:
        v, = struct.unpack_from("<i", b, off); off += 4
        return v, off
    if t == 9:
        v, = struct.unpack_from("<q", b, off); off += 8
        return ("i64", v), off
    if t == 7:
        v, = struct.unpack_from("<d", b, off); off += 8
        return ("f", v), off
    return ("type%d" % t, b[off:off + 16].hex()), len(b)

def show(v):
    if isinstance(v, list):
        return "[" + ", ".join(show(x) for x in v) + "]"
    if isinstance(v, tuple) and v[0] == "bin":
        raw = v[1]
        if len(raw) >= 2 and len(raw) % 2 == 0 and all(raw[i] == 0 for i in range(1, len(raw), 2)):
            return repr(raw.decode("utf-16le").rstrip("\0")) + "w"
        if all(32 <= c < 127 or c == 0 for c in raw):
            return repr(raw.rstrip(b"\0").decode())
        return "bin(%d)%s" % (len(raw), raw[:24].hex())
    if isinstance(v, tuple):
        return "%s:%s" % v
    return str(v)

def decode(b):
    ticket, port = struct.unpack_from("<II", b, 0)
    v, off = decode_variant(b, 8)
    mid = v[0] if isinstance(v, list) and v else None
    payload = v[1:] if isinstance(v, list) else v
    return ticket, port, mid, payload, off

def main():
    text = open(sys.argv[1], errors="replace").read()
    for m in re.finditer(r"^(.*?) (\d+) bytes @(\d+)\n((?:  [0-9a-f]{4} .*\n)*)", text, re.M):
        tag, n, ts, body = m.group(1), int(m.group(2)), m.group(3), m.group(4)
        if n == 0:
            continue
        raw = bytes.fromhex("".join(line[7:7 + 48] for line in body.splitlines()))
        try:
            ticket, port, mid, payload, off = decode(raw)
            print(f"{ts:>8} {tag:32} ticket={ticket} from={port} id={mid} payload={show(payload)}")
        except Exception as e:
            print(f"{ts:>8} {tag:32} undecodable ({e}): {raw.hex()}")

if __name__ == "__main__":
    main()
