#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Verify one ArcFetch run. Accept matching replays only across loader sections."""
import argparse
from pathlib import Path
import re

CASES = ("seed", "green", "clear-fetch", "seed-fetch", "green-fetch", "overlap", "reload", "highlight")


def expected_lines():
    return ["begin", "PASS setup Adreno 650 Arcturus",
            *(f"PASS case={name} bad=0,0,0 pixels=25600" for name in CASES),
            "PASS done cases=8/8"]


def check(text, route=False):
    # A wrapped main ring and the separately kept section can overlap.
    # Each section must be a strictly ordered subsequence from the same
    # process. An explicit failure always rejects the whole run.
    expected = expected_lines()
    seen, pid, boot, last = set(), None, False, -1
    for line in text.splitlines():
        if line.startswith("== XNULOADER run"):
            if boot or pid:
                return "multiple boots"
            boot = True
        if line.startswith(("--- kept lines ", "--- end of kept lines ", "--- kernel message buffer ")):
            last = -1
        match = re.search(r"ArcFetch\[([0-9]+)\] (.*)", line)
        if not match:
            continue
        if pid and pid != match[1]:
            return "multiple ArcFetch processes"
        pid = match[1]
        msg = match[2].strip()
        if msg not in expected:
            return "unexpected ArcFetch result " + msg
        index = expected.index(msg)
        if index <= last:
            return "duplicate or misplaced ArcFetch result " + msg
        seen.add(index)
        last = index
    if len(seen) != len(expected):
        return "missing ArcFetch results"
    if route:
        states = [s for s in text.splitlines() if f"ArcturusEngine[ArcFetch {pid}]: metal-color:" in s]
        if not any("draw arc_vertex+arc_green writes=2 reads=0" in s and "mask=4 blend=1 rgb=0:1,1" in s for s in states):
            return "green-only additive draw was not confirmed"
        slots = re.compile(r"out0=.*?/115:RGBA16Float/.*?mask=f .*?fetch=10 out1=.*?/105:RG32Float/.*?"
                           r"mask=c .*?fetch=40 out2=.*?/115:RGBA16Float/.*?mask=f .*?fetch=20(?: |$)")
        if not any("draw arc_vertex+arc_fetch writes=7 reads=7" in s and slots.search(s) for s in states):
            return "the three fetch slots 4,6,5 were not confirmed"
    return None


def self_test():
    good = ["ArcFetch[9] " + s for s in expected_lines()]
    keep = ["--- kept lines (test) ---"]
    for lines in (good, good + keep + good, good[5:] + keep + good[:6]):
        if check("\n".join(lines)):
            raise AssertionError("rejected consistent ArcFetch output")
    for lines in ([], good[:-1], good + good, good + keep + good[:-1] + good[-2:],
                  good[:2] + good[3:4] + good[2:3] + good[4:],
                  good + keep + ["ArcFetch[9] FAIL case=seed"],
                  good + keep + ["ArcFetch[10] begin"],
                  good + keep + [good[-1].replace("8/8", "7/8")],
                  good + ["== XNULOADER run"] + good):
        if not check("\n".join(lines)):
            raise AssertionError("accepted invalid ArcFetch evidence")
    if not check("\n".join(good), route=True):
        raise AssertionError("missing route evidence")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("log", nargs="?", type=Path)
    parser.add_argument("--self-test", action="store_true")
    parser.add_argument("--route", action="store_true", help="also require the recorded attachment masks and fetch slots")
    args = parser.parse_args()
    if args.self_test:
        self_test()
        print("ArcFetch verifier self-test PASS")
    if not args.log:
        if args.self_test:
            raise SystemExit(0)
        parser.error("provide a loader log or --self-test")
    problem = check(args.log.read_text(encoding="utf-8", errors="replace"), args.route)
    if problem:
        raise SystemExit(problem)
    print("ArcFetch passed all eight cases" + (" and route checks" if args.route else ""))
