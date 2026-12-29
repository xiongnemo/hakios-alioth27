#!/usr/bin/env python3
"""Files a run handed the bench through /dev/hakios-out (init/to_bench.c), made into files again.

    bench-out.py RAW DIR [--stages]
    bench-out.py RAW NEW_DIR --seed-generation 8HEX --chip 0x06050002 [--max-mib 16] [--merge-capture MORE ...]

RAW is what "bench out" fetched: "RWOUT001", then records of "RWF1", the name's length (32 bits), the file's
(64 bits), the name, the bytes. A record cut short at the end (the device was full) is dropped. With --stages only
the shader stages (*.stage) of the most frequent build are kept, and other builds' stages in DIR go.
For a chip-tagged Arcturus build, use --seed-generation with the generation from the device log and a fresh
directory. Repeat --merge-capture for later runs on the same build. Only cache files of that generation
are selected, with identical names and data counted once against the combined size limit. A mismatched chip, a partial capture or conflicting
duplicate names fail the whole import. Set ARCTURUS_CACHE_SEED=NEW_DIR for root26-darwin.sh on the next boot.
"""
import argparse
import os
from pathlib import Path
import re
import struct
import sys
import tempfile


def records(data, strict):
    """Keep the original names until the seed filter has checked them, including duplicates."""
    at = 8
    while at < len(data):
        if at + 16 > len(data) or data[at:at + 4] != b"RWF1":
            if strict:
                sys.exit(f"bench-out.py: invalid or truncated record at {at}")
            break
        nl, size = struct.unpack_from("<IQ", data, at + 4)
        end = at + 16 + nl + size
        if end > len(data):
            if strict:
                sys.exit(f"bench-out.py: truncated record at {at}, increase out_mb or collect fewer files")
            print(f"bench-out.py: the last record was cut short ({len(data) - at} of {16 + nl + size} bytes): dropped")
            break
        name = data[at + 16:at + 16 + nl].decode("utf-8", "replace")
        yield name, data[at + 16 + nl:end]
        at = end


# Arcturus compiler.cpp writes the magic and the chip before the stage or kernel. The .stage files
# of ArcturusEngineCA.m's hm_fold_keep are bare masks, scoped to the same chip by their generation.
MAGIC = {"stage": 0x53434D48, "kernel": 0x4B434D48}
CACHE_NAME = re.compile(r"([0-9a-f]{8})-(?:[0-9a-f]{32}\.(stage|kernel)|fold-[0-9a-f]{16}\.stage)")


def read_capture(raw):
    data = Path(raw).read_bytes()
    if data[:8] != b"RWOUT001":
        sys.exit(f"bench-out.py: {raw}: expected RWOUT001, got {data[:8]!r}. "
                 "Fetch bench out (oem sound) after a run with out_mb=N and no rec_sound.")
    return data


def seed_entries(captures, generation):
    for raw in captures:
        if os.path.getsize(raw) > 256 << 20:
            sys.exit(f"bench-out.py: {raw}: raw capture exceeds the 256 MiB device limit")
        matched = False
        for name, body in records(read_capture(raw), strict=True):
            match = CACHE_NAME.fullmatch(name)
            if match and match[1] == generation:
                matched = True
                yield name, body, match[2] or "fold"
        if not matched:
            sys.exit(f"bench-out.py: {raw}: no cache records for generation {generation}")


def seed(captures, out, generation, chip, limit):
    if os.path.lexists(out):
        sys.exit("bench-out.py: use a new seed directory for each capture")
    selected, total = {}, 0
    counts = {"stage": 0, "kernel": 0, "fold": 0}
    for name, body, kind in seed_entries(captures, generation):
        if kind == "fold":
            if not 1 <= len(body) <= 256 or any(v > 1 for v in body):
                sys.exit(f"bench-out.py: invalid fold mask in {name}")
        elif len(body) <= 8 or struct.unpack_from("<II", body) != (MAGIC[kind], chip):
            sys.exit(f"bench-out.py: wrong cache format or chip in {name}, expected {kind} for {chip:#010x}")
        if name in selected:
            if body != selected[name]:
                sys.exit(f"bench-out.py: conflicting records for {name}")
            continue
        total += len(body)
        if total > limit:
            sys.exit(f"bench-out.py: seed exceeds {limit} bytes, check the capture or adjust --max-mib")
        selected[name] = body
        counts[kind] += 1
    if not (counts["stage"] or counts["kernel"]):
        sys.exit(f"bench-out.py: no tagged stage or kernel for generation {generation}")
    # Publish one complete directory. Neither a rejected record nor a failed write leaves a partial seed.
    out = Path(out)
    out.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(dir=out.parent) as tmp:
        fresh = Path(tmp) / "seed"
        fresh.mkdir(mode=0o700)
        for name, body in selected.items():
            with (fresh / name).open("xb") as f:
                f.write(body)
        fresh.rename(out)
    print(f"bench-out.py: generation={generation} chip={chip:#010x} stage={counts['stage']} "
          f"kernel={counts['kernel']} fold={counts['fold']} bytes={total} into {out}")


def main():
    parser = argparse.ArgumentParser(description=__doc__, allow_abbrev=False)
    parser.add_argument("raw")
    parser.add_argument("out")
    mode = parser.add_mutually_exclusive_group()
    mode.add_argument("--stages", action="store_true")
    mode.add_argument("--seed-generation", metavar="8HEX")
    parser.add_argument("--chip", type=lambda s: int(s, 0))
    parser.add_argument("--max-mib", type=int)
    parser.add_argument("--merge-capture", action="append", default=[], metavar="MORE",
                        help="add another local capture to the same seed (repeatable)")
    args = parser.parse_args()
    raw, out = args.raw, args.out
    if args.seed_generation is not None:
        if not re.fullmatch("[0-9a-fA-F]{8}", args.seed_generation):
            parser.error("--seed-generation requires eight hexadecimal digits")
        if args.chip is None or not 0 < args.chip <= 0xFFFFFFFF:
            parser.error("--seed-generation requires a nonzero 32-bit --chip")
        if args.max_mib is not None and not 1 <= args.max_mib <= 256:
            parser.error("--max-mib must be between 1 and 256")
        seed([raw, *args.merge_capture], out, args.seed_generation.lower(), args.chip, (args.max_mib or 16) << 20)
        return
    if args.chip is not None or args.max_mib is not None or args.merge_capture:
        parser.error("--chip, --max-mib and --merge-capture require --seed-generation")
    data = read_capture(raw)
    files = {os.path.basename(name): body for name, body in records(data, strict=False)}
    if not args.stages and any(n.endswith('.origin') or (n.startswith('a1-') and n.endswith('.air')) for n in files):
        sys.exit("bench-out.py: private AIR. Use seed-capture.py --private-air or select only a seed")
    if args.stages:
        files = {n: b for n, b in files.items() if n.endswith(".stage")}
        gens = {}
        for n in files:
            m = re.match(r"([0-9a-f]{8})-", n)
            if m:
                gens[m.group(1)] = gens.get(m.group(1), 0) + 1
        if gens:
            gen = max(gens, key=gens.get)
            files = {n: b for n, b in files.items() if n.startswith(gen + "-")}
            os.makedirs(out, exist_ok=True)
            for old in os.listdir(out):
                if old.endswith(".stage") and not old.startswith(gen + "-"):
                    os.remove(os.path.join(out, old))
    os.makedirs(out, exist_ok=True)
    for n, b in files.items():
        tmp = os.path.join(out, n + ".tmp")
        with open(tmp, "wb") as f:
            f.write(b)
        os.replace(tmp, os.path.join(out, n))
    print(f"bench-out.py: {len(files)} files, {sum(map(len, files.values()))} bytes, into {out}"
          f" ({len(os.listdir(out))} there now)")


if __name__ == "__main__":
    main()
