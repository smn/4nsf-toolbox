#!/usr/bin/env python3
"""Feed NMEA 0183 sentences into the VM's serial port (COM1: in the guest).

run-emulator.sh exposes QEMU's second UART as a TCP server on 127.0.0.1:5555;
this connects to it and sends a fix at 1 Hz, optionally moving along a
heading. Defaults put the car in Wolfsburg.

  nmea.py                                 # fixed position
  nmea.py --lat 52.42 --lon 10.78 --speed 50 --heading 90   # km/h, degrees
  nmea.py --port 5555 --rate 1
  nmea.py --route "52.4227,10.7865;52.5170,13.3889" --speed 120   # drive a real road route
  nmea.py --track drive.gpx --speed 50 --skip-km 3               # replay a GPX or JSON track

--route asks the public OSRM demo server for a driving route through the
given points and drives along it at --speed; --track takes a GPX file or a
JSON list of [lat, lon] pairs. --save writes the points that are driven to a
JSON file. At the end of the track the car stops (or starts over with --loop).
"""
import argparse
import datetime
import json
import math
import re
import socket
import time
import urllib.request


def cksum(body):
    c = 0
    for ch in body:
        c ^= ord(ch)
    return f"${body}*{c:02X}\r\n"


def dm(v, lat):
    d = int(abs(v)); m = (abs(v) - d) * 60
    if lat:
        return f"{d:02d}{m:07.4f}", "N" if v >= 0 else "S"
    return f"{d:03d}{m:07.4f}", "E" if v >= 0 else "W"


def sentences(lat, lon, speed_kmh, heading, alt=80.0):
    now = datetime.datetime.now(datetime.timezone.utc)
    t = now.strftime("%H%M%S.00"); d = now.strftime("%d%m%y")
    la, ns = dm(lat, True); lo, ew = dm(lon, False)
    kn = speed_kmh / 1.852
    out = [
        cksum(f"GPGGA,{t},{la},{ns},{lo},{ew},1,08,1.0,{alt:.1f},M,46.9,M,,"),
        cksum(f"GPRMC,{t},A,{la},{ns},{lo},{ew},{kn:.1f},{heading:.1f},{d},,,A"),
        cksum("GPGSA,A,3,01,02,03,04,05,06,07,08,,,,,1.8,1.0,1.5"),
        cksum("GPGSV,2,1,08,01,70,045,45,02,60,120,44,03,50,200,43,04,45,280,42"),
        cksum("GPGSV,2,2,08,05,40,010,41,06,35,090,40,07,30,170,39,08,25,250,38"),
        cksum(f"GPVTG,{heading:.1f},T,,M,{kn:.1f},N,{speed_kmh:.1f},K,A"),
    ]
    return "".join(out)


def polyline6(text):
    """decode an encoded polyline with 6 decimals into [(lat, lon), ...]"""
    pts, lat, lon, i = [], 0, 0, 0
    while i < len(text):
        for which in (0, 1):
            shift = result = 0
            while True:
                b = ord(text[i]) - 63; i += 1
                result |= (b & 0x1F) << shift; shift += 5
                if b < 0x20:
                    break
            d = ~(result >> 1) if result & 1 else result >> 1
            if which == 0:
                lat += d
            else:
                lon += d
        pts.append((lat / 1e6, lon / 1e6))
    return pts


def osrm_route(spec):
    coords = ";".join(f"{float(p.split(',')[1])},{float(p.split(',')[0])}" for p in spec.split(";"))
    url = f"https://router.project-osrm.org/route/v1/driving/{coords}?overview=full&geometries=polyline6"
    req = urllib.request.Request(url, headers={"User-Agent": "4nsf-toolbox-nmea/1.0"})
    data = json.load(urllib.request.urlopen(req, timeout=30))
    r = data["routes"][0]
    print(f"route: {r['distance'] / 1000:.1f} km, {r['duration'] / 60:.0f} min")
    return polyline6(r["geometry"])


def load_track(path):
    text = open(path).read()
    if text.lstrip().startswith("<"):
        return [(float(a), float(b)) for a, b in re.findall(r'<(?:trkpt|rtept|wpt)\s+lat="([-0-9.]+)"\s+lon="([-0-9.]+)"', text)]
    return [(float(p[0]), float(p[1])) for p in json.loads(text)]


def metres(a, b):
    dy = (b[0] - a[0]) * 111320.0
    dx = (b[1] - a[1]) * 111320.0 * math.cos(math.radians((a[0] + b[0]) / 2))
    return math.hypot(dx, dy), (math.degrees(math.atan2(dx, dy)) + 360) % 360


class Track:
    """position that advances along a list of points"""
    def __init__(self, pts, skip_m=0.0, loop=False):
        self.pts, self.i, self.along, self.loop, self.done = pts, 0, 0.0, loop, False
        self.heading = metres(pts[0], pts[1])[1] if len(pts) > 1 else 0.0
        self.advance(skip_m)

    def advance(self, dist):
        while dist > 0 and not self.done:
            if self.i >= len(self.pts) - 1:
                if self.loop:
                    self.i, self.along = 0, 0.0
                    continue
                self.done = True
                break
            seg, brg = metres(self.pts[self.i], self.pts[self.i + 1])
            if seg > 0.01:
                self.heading = brg
            if self.along + dist < seg:
                self.along += dist
                break
            dist -= seg - self.along
            self.i += 1; self.along = 0.0

    def pos(self):
        if self.i >= len(self.pts) - 1:
            return self.pts[-1]
        a, b = self.pts[self.i], self.pts[self.i + 1]
        seg = metres(a, b)[0]
        f = self.along / seg if seg > 0 else 0.0
        return a[0] + (b[0] - a[0]) * f, a[1] + (b[1] - a[1]) * f


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--host", default="127.0.0.1")
    ap.add_argument("--port", type=int, default=5555)
    ap.add_argument("--lat", type=float, default=52.4227)
    ap.add_argument("--lon", type=float, default=10.7865)
    ap.add_argument("--speed", type=float, default=0.0, help="km/h")
    ap.add_argument("--heading", type=float, default=0.0, help="degrees true")
    ap.add_argument("--rate", type=float, default=1.0, help="fixes per second")
    ap.add_argument("--route", help='"lat,lon;lat,lon[;...]": drive the OSRM road route through these points')
    ap.add_argument("--track", help="GPX file or JSON list of [lat, lon] to drive along")
    ap.add_argument("--skip-km", type=float, default=0.0, help="start this far into the track")
    ap.add_argument("--loop", action="store_true", help="start over at the end of the track")
    ap.add_argument("--save", help="write the track that is driven as JSON")
    a = ap.parse_args()
    lat, lon = a.lat, a.lon
    track = None
    if a.route or a.track:
        pts = osrm_route(a.route) if a.route else load_track(a.track)
        if a.save:
            json.dump(pts, open(a.save, "w"))
        track = Track(pts, a.skip_km * 1000.0, a.loop)
        print(f"track: {len(pts)} points")
    while True:
        try:
            s = socket.create_connection((a.host, a.port))
            print("connected to", a.host, a.port)
            while True:
                dt = 1.0 / a.rate
                dist = a.speed / 3.6 * dt  # metres
                if track:
                    lat, lon = track.pos()
                    s.sendall(sentences(lat, lon, 0.0 if track.done else a.speed, track.heading).encode("ascii"))
                    track.advance(dist)
                    time.sleep(dt)
                    continue
                s.sendall(sentences(lat, lon, a.speed, a.heading).encode("ascii"))
                lat += dist * math.cos(math.radians(a.heading)) / 111320.0
                lon += dist * math.sin(math.radians(a.heading)) / (111320.0 * math.cos(math.radians(lat)))
                time.sleep(dt)
        except (ConnectionRefusedError, BrokenPipeError, ConnectionResetError) as e:
            print("serial port not ready:", e, "- retrying")
            time.sleep(2)


if __name__ == "__main__":
    main()
