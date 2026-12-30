#!/usr/bin/env python3
"""Convert the fitted alioth IMX582 module and tuning to RWCTAB02 and RWCISP02.

Host only. Keep both inputs and outputs private, outside the repository.
Based on the HakiOS 16.5 K40 converters (b1a8bf0f) and JopangJovan's UMI
CamX V2 format work (b93f0c55). All scalars occupy 64-bit slots except
packed tuning grids. Neither the V3 reader nor another maker's tuning fits.
"""
import argparse
from io import BytesIO
import math
import os
from pathlib import Path
import re
import struct
import sys
import tempfile

# The build can run in isolated mode. Import only the adjacent board profile.
sys.path.insert(0, str(Path(__file__).resolve().parent))
from alioth_camera import SENSORS, read_power, require


def one(items):
    value, = items
    return value


def words(data):
    return struct.unpack(f"<{len(data) // 8}Q", data)


class CamX:
    def __init__(self, data):
        require(data.startswith(b"QTI Chromatix Header") and b"Parameter Parser V2.0.0" in data[:128],
                "expected CamX V2")
        require(struct.unpack_from("<2I", data, 0x98) == (0xa0, 3), "bad section directory")
        sections = [struct.unpack_from("<3Q", data, 0xa0 + i * 24) for i in range(3)]
        require([s[0] for s in sections] == [0, 1, 2], "bad section order")
        _, table, size = sections[0]
        _, pool, length = sections[1]
        require(table + size <= len(data) and pool + length <= len(data), "truncated section")
        self.symbols = {}
        for sid, name, _, start, n in struct.iter_unpack("<Q40s3Q", memoryview(data)[table:table + size]):
            require(sid not in self.symbols and start + n <= length, "bad symbol")
            self.symbols[sid] = (name.split(b"\0", 1)[0], pool + start, n)
        self.data = data

    def named(self, name):
        return [sid for sid, sym in self.symbols.items() if sym[0] == name]

    def get(self, sid, name=None):
        kind, pos, size = self.symbols[sid]
        require(name is None or name == kind, "wrong symbol type")
        return memoryview(self.data)[pos:pos + size]

    def array(self, sid, name, count, width):
        blob = self.get(sid, name)
        require(len(blob) == count * width * 8, "array count mismatch")
        return struct.iter_unpack(f"<{width}Q", blob)


def block(name, entries):
    return struct.pack("<8sI", name, len(entries) // 12) + entries


def registers(cam, count, sid):
    out = bytearray()
    for override, _, reg, n, values, ab, db, op, has_delay, wait in cam.array(sid, b"regSetting", count, 10):
        require(not override and not op and ab == 2 and db == 1, "unexpected register encoding")
        delay = one(words(cam.get(wait, b"delayUs"))) if has_delay else 0
        require(delay <= 100000 and 0 < n and len(out) + n * 12 <= 8192 * 12, "invalid write count or delay")
        for value, in cam.array(values, b"registerData", n, 1):
            require(value <= 255, "invalid IMX582 data byte")
            out += struct.pack("<HHBBBBI", reg, value, ab, db, 0, 0, delay)
    return out


def module(cam):
    driver = words(cam.get(one(cam.named(b"sensorDriverData"))))

    def index(name):
        refs = set(cam.named(name))
        return one(i for i, sid in enumerate(driver) if sid in refs)

    def records(name, width):
        i = index(name)
        require(i > 0, "array without a count")
        return cam.array(driver[i], name, driver[i - 1], width)

    # Only version zero has the complete IMX582 initialisation.
    def primary(flag, sid):
        return not flag or one(words(cam.get(sid, b"sensorVersion"))) == 0

    count, modes = one((n, ref) for flag, sid, n, ref in records(b"resolutionInfo", 4) if primary(flag, sid))
    require(1 <= count <= 16, "invalid mode count")
    first = index(b"sensorName") + 1
    lanes = one(words(cam.get(one(cam.named(b"laneAssign")))))
    out = bytearray(struct.pack("<8s8I", b"RWCTAB02", *driver[first:first + 6], lanes, count))
    tables = []
    for i, m in enumerate(cam.array(modes, b"resolutionData", count, 38)):
        require(0 < m[1] <= 8, "bad stream count")
        vc, dt, x, y, width, height, bits, _ = next(cam.array(m[2], b"streamConfiguration", m[1], 8))
        require(vc == 0 and dt == 0x2b and bits == 10, "expected VC0 RAW10")
        fps, = struct.unpack("<d", struct.pack("<Q", m[10]))
        out += struct.pack("<12I", width, height, x, y, m[11], m[15], m[14], m[7], m[3], m[4],
                           round(fps * 1000), dt)
        tables.append(block(f"res{i}".encode(), registers(cam, m[18], m[19])))
    for name, i in ((b"pwrup", first + 7), (b"pwrdn", first + 9)):
        entries = bytearray()
        for kind, value, ms in cam.array(driver[i + 1], b"powerSetting", driver[i], 3):
            require(kind in (0, 1, 2, 3, 6, 9), "unsupported rail")
            if kind == 0:
                require(value % 1000 == 0, "fractional MCLK")
                value //= 1000
            entries += struct.pack("<HHII", 8 if kind == 9 else kind, value, 0, ms * 1000)
        out += block(name, entries)
    read_power(SENSORS[0], BytesIO(out))

    n, sid = one((n, sid) for version, n, sid in records(b"initSettings", 3) if version == 0)
    tables.append(block(b"init", registers(cam, n, sid)))
    i = index(b"regToRealGain") + 1
    for name in (b"on", b"off", b"holdon", b"holdoff"):
        n, sid = driver[i:i + 2]
        tables.append(block(name, registers(cam, n, sid)))
        i += 2
    if cam.named(b"testPatternData"):
        patterns = cam.get(driver[index(b"testPatternData")])
        for _, n, sid in struct.iter_unpack("<3Q", patterns[:len(patterns) // 24 * 24]):
            if n and sid in cam.symbols and cam.symbols[sid][0] == b"regSetting":
                tables.append(block(b"tpgon", registers(cam, n, sid)))
                break
    require(all(len(t) > 12 for t in tables), "empty sensor table")
    return out + struct.pack("<I", len(tables)) + b"".join(tables)


GRID = 17 * 13
CCTS = (10000, 7500, 6500, 5000, 4150, 4000, 3800, 2850, 2300, 1900)


def scalar(word):
    return struct.unpack("<f", struct.pack("<I", word & 0xffffffff))[0]


def tuning_set(cam, kind):
    # Qualcomm includes multiple uses of each module. Select the first
    # non-identity tree without flash, as in 16.5, in symbol-id order.
    shading = kind == b"lsc34"
    width = 4 * (GRID + 1) if shading else 9
    for sid in sorted(cam.named(b"mod_" + kind + b"_led_idx_data")):
        off = next((row for row in struct.iter_unpack("<3Q", cam.get(sid)) if not row[0]), None)
        if not off:
            continue
        _, lights, aec = off
        out = bytearray(struct.pack("<I", lights))
        used = False
        for lf, lt, _, _, n, ref in cam.array(aec, None, lights, 6):
            rows = cam.get(ref)
            require(n and len(rows) % n == 0 and len(rows) // n >= 16 + width * 4, "bad CCT array")
            out += struct.pack("<2fI", scalar(lf), scalar(lt), n)
            for i in range(n):
                cf, ct, *values = struct.unpack_from(f"<2Q{width}f", rows, i * (len(rows) // n))
                if shading:
                    # Four 17x13 grids each have one extra slot in CamX V2.
                    values = [x for j, x in enumerate(values) if j % (GRID + 1) != GRID]
                require(all(math.isfinite(x) for x in (*values, scalar(lf), scalar(lt), scalar(cf), scalar(ct))),
                        "non-finite tuning")
                used |= any(abs(x - int(shading or j % 4 == 0)) >= 1e-4 for j, x in enumerate(values))
                out += struct.pack(f"<2f{len(values)}f", scalar(cf), scalar(ct), *values)
            require(n <= 6, "too many CCT ranges for ISP")
        if used:
            require(lights <= 6, "too many lux ranges for ISP")
            return out
    raise ValueError("no usable colour matrix or shading grid")


def tuning(cam):
    out = b"RWCISP02" + tuning_set(cam, b"cc13") + tuning_set(cam, b"lsc34")
    refs = cam.named(b"refPtV1")
    values = [scalar(q) for q in words(cam.get(refs[0]))[6:]] if refs else []
    points = [(r, b) for r, b in zip(values[::2], values[1::2]) if r > 0 and b > 0]
    if len(points) != len(CCTS):
        points = []
    require(all(math.isfinite(v) for pair in points for v in pair), "non-finite reference light")
    return out + struct.pack("<I", len(points)) + b"".join(
        struct.pack("<3f", r, b, t) for (r, b), t in zip(points, CCTS))


def extract(source, dest):
    # Never fall back to a different vendor's primary or a stale tuning.
    fitted = (source / "fitted").read_text(encoding="ascii").splitlines()
    name = one(line.strip() for line in fitted if "_imx582" in line.lower())
    require(re.fullmatch(r"alioth_[a-zA-Z0-9]+_imx582_wide", name), "wrong fitted module")
    table = module(CamX((source / f"com.qti.sensormodule.{name}.bin").read_bytes()))
    isp = tuning(CamX((source / f"com.qti.tuned.{name}.bin").read_bytes()))
    require(dest.resolve() != source.resolve(), "output must differ from source")
    dest.mkdir(mode=0o700, parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(dir=dest) as stage:
        for ext, data in (("tab", table), ("isp", isp)):
            path = Path(stage) / f"camera-imx582.{ext}"
            path.write_bytes(data)
            path.chmod(0o600)
        for path in Path(stage).iterdir():
            os.replace(path, dest / path.name)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--input", required=True, type=Path, help="fw-camera with fitted and both CamX files")
    parser.add_argument("--output", required=True, type=Path, help="private small-image fw directory")
    args = parser.parse_args()
    try:
        extract(args.input, args.output)
    except (ValueError, IndexError, KeyError, OSError, OverflowError, struct.error):
        sys.exit("IMX582: fitted module and matching V2 tuning required, extraction refused")
