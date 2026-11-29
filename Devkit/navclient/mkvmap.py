#!/usr/bin/env python3
"""mkvmap.py: build the offline vector map (a .vmap file) for navclient from
an OpenStreetMap extract.

  pip install shapely numpy          # and the osmium command line tool
  mkvmap.py netherlands-latest.osm.pbf nl.vmap

Extracts per country or region: https://download.geofabrik.de/

The file holds three levels of detail. Each is a grid of data tiles (web
mercator, zoom 7, 10 and 13), each tile a zlib stream of features:

  u8 kind, varint npoints, npoints * (zigzag varint dx, zigzag varint dy)

in tile units (4096 per tile side, features reach a little over the edge so
that thick lines meet), sorted by kind, which is the drawing order, and
ended by a zero byte. Kinds: 1 built-up area, 2 industry, 3 forest, 4 park,
5 water, 6 island (land inside water); 10 river or canal, 11 railway;
20 service road, 21 street, 22 tertiary, 23 secondary, 24 primary, 25 trunk,
26 motorway. vmap.c draws a display tile of any zoom from the data tile that
contains it.

Header, little endian: "VMP1", u32 version, u32 levels (3), then per level
u32 zoom, x0, y0, width, height, index offset; then u32 places offset, u32
place count. An index is width * height pairs of u32 offset, u32 length
(zero for an empty tile). A place is u32 x, u32 y (fractions of the world
times 2^32), u8 rank, u8 name length, name in UTF-8; ranks 1 city, 2 town,
3 village, 4 suburb, 5 hamlet or neighbourhood.

Map data (c) OpenStreetMap contributors, ODbL.
"""
import argparse
import json
import math
import os
import struct
import subprocess
import sys
import time
import zlib

import numpy as np
import shapely

UNITS = 4096
LEVELS = (7, 10, 13)

ROADS = {
    "motorway": (26, 0), "trunk": (25, 0), "primary": (24, 0),
    "motorway_link": (26, 1), "trunk_link": (25, 2), "primary_link": (24, 2),
    "secondary": (23, 1), "tertiary": (22, 1), "secondary_link": (23, 2), "tertiary_link": (22, 2),
    "unclassified": (21, 2), "residential": (21, 2), "living_street": (21, 2), "service": (20, 2),
}                                   # highway -> (kind, first level that carries it)
SKIP_SERVICE = {"parking_aisle", "driveway", "drive-through", "emergency_access"}
PLACES = {"city": 1, "town": 2, "village": 3, "suburb": 4, "quarter": 4, "hamlet": 5, "neighbourhood": 5}

FILTER = [
    "w/highway=" + ",".join(ROADS),
    "nwr/natural=water,wood", "nwr/landuse=forest,residential,industrial,commercial,retail",
    "nwr/leisure=park", "w/waterway=river,canal", "w/railway=rail",
    "n/place=" + ",".join(PLACES),
]
EXPORT = {
    "attributes": {},
    "linear_tags": ["highway", "waterway", "railway"],
    "area_tags": ["natural=water", "natural=wood", "landuse", "leisure=park"],
    "include_tags": ["highway", "natural", "landuse", "leisure", "waterway", "railway", "place", "name",
                     "population", "service"],
}

# per level: line tolerance, area tolerance (units), smallest area kept (square units) per kind
SIMPLIFY = {0: (1.5, 2.5), 1: (1.5, 2.5), 2: (1.0, 2.0)}
MIN_AREA = {0: {5: 60, 3: 120, 1: 120}, 1: {5: 40, 3: 80, 4: 200, 1: 80, 2: 200},
            2: {5: 400, 3: 2000, 4: 2000, 1: 2000, 2: 2000}}
LINE_BUFFER = 96                    # units past the tile edge that lines keep: the widest road, at the deepest zoom
AREA_BUFFER = 8


def world(coords):
    """lon, lat (degrees) -> fractions of the web mercator world"""
    a = np.asarray(coords, dtype=np.float64)
    x = (a[:, 0] + 180.0) / 360.0
    lat = np.radians(np.clip(a[:, 1], -85.05, 85.05))
    y = (1.0 - np.arcsinh(np.tan(lat)) / math.pi) / 2.0
    return np.column_stack([x, y])


def encode(kind, pts):
    """one feature: kind, count, zigzag varint deltas"""
    p = np.rint(pts).astype(np.int64)
    if len(p) > 1:
        keep = np.ones(len(p), dtype=bool)
        keep[1:] = np.any(p[1:] != p[:-1], axis=1)
        p = p[keep]
    d = np.empty_like(p)
    d[0] = p[0]
    d[1:] = p[1:] - p[:-1]
    zz = ((d << 1) ^ (d >> 63)).ravel().tolist()
    out = bytearray([kind])
    n = len(p)
    while n >= 0x80:
        out.append((n & 0x7f) | 0x80)
        n >>= 7
    out.append(n)
    for v in zz:
        while v >= 0x80:
            out.append((v & 0x7f) | 0x80)
            v >>= 7
        out.append(v)
    return len(p), bytes(out)


class Builder:
    def __init__(self):
        self.tiles = [dict(), dict(), dict()]
        self.places = []
        self.count = [0, 0, 0]
        self.points = [0, 0, 0]

    def put(self, level, tx, ty, kind, pts, minpts):
        n, data = encode(kind, pts)
        if n < minpts:
            return
        self.tiles[level].setdefault((tx, ty), []).append((kind, data))
        self.count[level] += 1
        self.points[level] += n

    def line(self, level, kind, xy):
        """xy: world fractions"""
        scale = (1 << LEVELS[level]) * UNITS
        g = shapely.linestrings(xy * scale)
        g = shapely.simplify(g, SIMPLIFY[level][0], preserve_topology=False)
        if g.is_empty:
            return
        x0, y0, x1, y1 = g.bounds
        tx0, tx1 = int((x0 - LINE_BUFFER) // UNITS), int((x1 + LINE_BUFFER) // UNITS)
        ty0, ty1 = int((y0 - LINE_BUFFER) // UNITS), int((y1 + LINE_BUFFER) // UNITS)
        if tx0 == tx1 and ty0 == ty1:
            self.put(level, tx0, ty0, kind, shapely.get_coordinates(g) - (tx0 * UNITS, ty0 * UNITS), 2)
            return
        for ty in range(ty0, ty1 + 1):
            for tx in range(tx0, tx1 + 1):
                ox, oy = tx * UNITS, ty * UNITS
                c = shapely.clip_by_rect(g, ox - LINE_BUFFER, oy - LINE_BUFFER, ox + UNITS + LINE_BUFFER,
                                         oy + UNITS + LINE_BUFFER)
                if c.is_empty:
                    continue
                for part in shapely.get_parts(c):
                    if part.geom_type == "LineString":
                        self.put(level, tx, ty, kind, shapely.get_coordinates(part) - (ox, oy), 2)

    def area(self, level, kind, poly):
        """poly: a polygon or multipolygon in world fractions"""
        scale = (1 << LEVELS[level]) * UNITS
        g = shapely.transform(poly, lambda a: a * scale)
        if g.area < MIN_AREA[level].get(kind, 1e30):
            return
        g = shapely.simplify(g, SIMPLIFY[level][1], preserve_topology=False)
        if not g.is_valid:
            g = shapely.make_valid(g)
        if g.is_empty:
            return
        x0, y0, x1, y1 = g.bounds
        tx0, tx1 = int((x0 - AREA_BUFFER) // UNITS), int((x1 + AREA_BUFFER) // UNITS)
        ty0, ty1 = int((y0 - AREA_BUFFER) // UNITS), int((y1 + AREA_BUFFER) // UNITS)
        single = tx0 == tx1 and ty0 == ty1
        for ty in range(ty0, ty1 + 1):
            for tx in range(tx0, tx1 + 1):
                ox, oy = tx * UNITS, ty * UNITS
                c = g if single else shapely.clip_by_rect(g, ox - AREA_BUFFER, oy - AREA_BUFFER,
                                                          ox + UNITS + AREA_BUFFER, oy + UNITS + AREA_BUFFER)
                if c.is_empty:
                    continue
                for part in shapely.get_parts(c):
                    if part.geom_type != "Polygon" or part.is_empty:
                        continue
                    self.put(level, tx, ty, kind, shapely.get_coordinates(part.exterior)[:-1] - (ox, oy), 3)
                    if kind == 5:               # islands in water are drawn as land again
                        for ring in part.interiors:
                            if shapely.Polygon(ring).area >= 30:
                                self.put(level, tx, ty, 6, shapely.get_coordinates(ring)[:-1] - (ox, oy), 3)

    def feature(self, f):
        p = f.get("properties") or {}
        g = f.get("geometry") or {}
        t = g.get("type")
        if t == "Point":
            rank = PLACES.get(p.get("place"))
            name = p.get("name")
            if rank and name:
                w = world([g["coordinates"]])[0]
                try:
                    pop = int(str(p.get("population", "0")).replace(".", "").replace(",", "").split()[0])
                except (ValueError, IndexError):
                    pop = 0
                self.places.append((rank, -pop, name, w[0], w[1]))
            return
        if t == "LineString":
            if len(g["coordinates"]) < 2:
                return
            hw = p.get("highway")
            if hw in ROADS:
                kind, first = ROADS[hw]
                if hw == "service" and p.get("service") in SKIP_SERVICE:
                    return
            elif p.get("waterway") in ("river", "canal"):
                kind, first = 10, (0 if p["waterway"] == "river" else 1)
            elif p.get("railway") == "rail":
                if p.get("service") in ("yard", "siding", "spur", "crossover"):
                    return
                kind, first = 11, 1
            else:
                return
            xy = world(g["coordinates"])
            for level in range(first, 3):
                self.line(level, kind, xy)
            return
        if t in ("Polygon", "MultiPolygon"):
            if p.get("natural") == "water":
                kind = 5
            elif p.get("natural") == "wood" or p.get("landuse") == "forest":
                kind = 3
            elif p.get("leisure") == "park":
                kind = 4
            elif p.get("landuse") == "residential":
                kind = 1
            elif p.get("landuse") in ("industrial", "commercial", "retail"):
                kind = 2
            else:
                return
            polys = [g["coordinates"]] if t == "Polygon" else g["coordinates"]
            for rings in polys:
                if len(rings[0]) < 4:
                    continue
                poly = shapely.Polygon(world(rings[0]), [world(r) for r in rings[1:] if len(r) >= 4] if kind == 5 else None)
                for level in range(3):
                    if kind in MIN_AREA[level]:
                        self.area(level, kind, poly)

    def write(self, path):
        header = 12 + 3 * 24 + 8
        grids = []
        for level in range(3):
            keys = self.tiles[level].keys()
            if not keys:
                grids.append((0, 0, 0, 0))
                continue
            x0, y0 = min(k[0] for k in keys), min(k[1] for k in keys)
            x1, y1 = max(k[0] for k in keys), max(k[1] for k in keys)
            grids.append((x0, y0, x1 - x0 + 1, y1 - y0 + 1))
        index_at, pos = [], header
        for x0, y0, w, h in grids:
            index_at.append(pos)
            pos += w * h * 8
        with open(path, "wb") as f:
            f.seek(pos)
            indexes = []
            sizes = []
            for level in range(3):
                x0, y0, w, h = grids[level]
                idx = bytearray(w * h * 8)
                total = 0
                for (tx, ty), feats in sorted(self.tiles[level].items()):
                    feats.sort(key=lambda kd: kd[0])
                    blob = zlib.compress(b"".join(d for _, d in feats) + b"\0", 9)
                    struct.pack_into("<II", idx, ((ty - y0) * w + (tx - x0)) * 8, f.tell(), len(blob))
                    f.write(blob)
                    total += len(blob)
                indexes.append(idx)
                sizes.append(total)
            places_at = f.tell()
            self.places.sort()
            n = 0
            for rank, _, name, wx, wy in self.places:
                b = name.encode("utf-8")[:60]
                f.write(struct.pack("<IIBB", int(wx * 2 ** 32) & 0xffffffff, int(wy * 2 ** 32) & 0xffffffff, rank, len(b)) + b)
                n += 1
            size = f.tell()
            f.seek(0)
            f.write(b"VMP1" + struct.pack("<II", 1, 3))
            for level in range(3):
                f.write(struct.pack("<IIIIII", LEVELS[level], *grids[level], index_at[level]))
            f.write(struct.pack("<II", places_at, n))
            for level in range(3):
                f.seek(index_at[level])
                f.write(indexes[level])
        for level in range(3):
            print("zoom %2d: %6d tiles, %8d features, %9d points, %6.1f MB" % (
                LEVELS[level], len(self.tiles[level]), self.count[level], self.points[level], sizes[level] / 1e6))
        print("%d places; %s is %.1f MB" % (n, path, size / 1e6))


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("extract", help="OpenStreetMap extract (.osm.pbf)")
    ap.add_argument("output", help="the map file to write (.vmap)")
    ap.add_argument("--work", help="folder for intermediate files (default: next to the output)")
    ap.add_argument("--limit", type=int, default=0, help="stop after this many features (for a quick test)")
    a = ap.parse_args()
    work = a.work or os.path.dirname(os.path.abspath(a.output))
    filtered = os.path.join(work, "vmap-filtered.osm.pbf")
    seq = os.path.join(work, "vmap-features.geojsonseq")
    cfg = os.path.join(work, "vmap-export.json")
    t0 = time.time()
    if not os.path.exists(seq) or os.path.getmtime(seq) < os.path.getmtime(a.extract):
        print("filtering the extract ...")
        subprocess.run(["osmium", "tags-filter", "--overwrite", "-o", filtered, a.extract] + FILTER, check=True)
        with open(cfg, "w") as f:
            json.dump(EXPORT, f)
        print("assembling geometries ...")
        subprocess.run(["osmium", "export", "--overwrite", "-c", cfg, "-f", "geojsonseq",
                        "-x", "print_record_separator=false", "-o", seq, filtered], check=True)
    b = Builder()
    n = 0
    with open(seq, encoding="utf-8") as f:
        for line in f:
            line = line.strip()
            if not line:
                continue
            try:
                b.feature(json.loads(line))
            except (shapely.errors.GEOSException, ValueError) as e:
                print("skipped a feature:", e, file=sys.stderr)
            n += 1
            if n % 200000 == 0:
                print("%8d features read, %.0f s" % (n, time.time() - t0))
            if a.limit and n >= a.limit:
                break
    b.write(a.output)
    print("done in %.0f s" % (time.time() - t0))


if __name__ == "__main__":
    main()
