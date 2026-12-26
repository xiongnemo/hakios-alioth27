#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Verify one ArcFetch run. Missing, duplicate and failed cases all fail validation."""
import argparse
from pathlib import Path
import re

CASES = ("seed", "green", "clear-fetch", "seed-fetch", "green-fetch", "overlap", "reload", "highlight")


def check(text, route=False):
    lines = re.findall(r"ArcFetch\[(\d+)\] ([^\r\n]*)", text)
    if len({pid for pid, _ in lines}) != 1:
        return "expected one ArcFetch process"
    expected = ["begin", "PASS setup Adreno 650 Arcturus"]
    expected.extend(f"PASS case={name} bad=0,0,0 pixels=25600" for name in CASES)
    expected.append("PASS done cases=8/8")
    seen = [line for _, line in lines]
    if seen != expected:
        return "missing, duplicate, failed or out-of-order ArcFetch output"
    if route:
        states = [s for s in text.splitlines() if f"ArcturusEngine[ArcFetch {lines[0][0]}]: metal-color:" in s]
        if not any("draw arc_vertex+arc_green writes=2 reads=0" in s and "mask=4 blend=1 rgb=0:1,1" in s for s in states):
            return "green-only additive draw was not confirmed"
        slots = re.compile(r"out0=.*?/115:RGBA16Float/.*?mask=f .*?fetch=10 out1=.*?/105:RG32Float/.*?"
                           r"mask=c .*?fetch=40 out2=.*?/115:RGBA16Float/.*?mask=f .*?fetch=20(?: |$)")
        if not any("draw arc_vertex+arc_fetch writes=7 reads=7" in s and slots.search(s) for s in states):
            return "the three fetch slots 4,6,5 were not confirmed"
    return None


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("log", type=Path)
    parser.add_argument("--route", action="store_true", help="also require the recorded attachment masks and fetch slots")
    args = parser.parse_args()
    problem = check(args.log.read_text(errors="replace"), args.route)
    if problem:
        raise SystemExit(problem)
    print("ArcFetch passed all eight cases" + (" and route checks" if args.route else ""))
