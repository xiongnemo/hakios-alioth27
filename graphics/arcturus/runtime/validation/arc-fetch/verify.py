#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Verify one ArcFetch run. Accept matching replays only across loader sections."""
import argparse
from pathlib import Path
import re

CASES = ("seed", "green", "clear-fetch", "seed-fetch", "green-fetch", "overlap", "reload", "highlight")
EXTRA = ("mask-fixed", "mask-manual", "mask-switch", "mask-reload")
SECTIONS = ("--- kept lines ", "--- end of kept lines ", "--- kernel message buffer ")


def expected_lines(switch=False):
    cases = CASES + EXTRA if switch else CASES
    return ["begin switch" if switch else "begin", "PASS setup Adreno 650 Arcturus",
            *(f"PASS case={name} bad=0,0,0 pixels=25600" for name in cases),
            f"PASS done cases={len(cases)}/{len(cases)}"]


def check_switch(text, pid):
    # metal-color deduplicates states. Only metal-flow can prove that the
    # encoder actually recorded all six draws on the same attachments.
    prefix = f"ArcturusEngine[ArcFetch {pid}]: metal-flow: "
    events, section = {}, set()
    for line in text.splitlines():
        if line.startswith(SECTIONS):
            section.clear()
        if prefix not in line:
            continue
        msg = line.split(prefix, 1)[1].strip()
        if not any(name in msg for name in ("+arc_fixed", "+arc_manual")):
            continue
        event = re.fullmatch(r"([1-9]\d*) e([1-9]\d*) draw arc_vertex\+arc_(fixed|manual) writes=1 reads=([23]) "
                             r"#([1-9]\d*) out0=160x160/115:RGBA16Float/rgba load=1 half=1 fb=1 mask=f (.+?) "
                             r"#([1-9]\d*) out1=160x160/105:RG32Float/rgb1 load=1 half=0 fb=1 mask=0 "
                             r"blend=0 rgb=0:1,0 a=0:1,0 fetch=1", msg)
        if not event:
            return "bad mask route " + msg
        seq, enc, op, reads, rt0, blend, rt1 = event.groups()
        fixed = op == "fixed"
        state = "blend=1 rgb=0:1,5 a=0:1,5 fetch=0" if fixed else "blend=0 rgb=0:1,0 a=0:1,0 fetch=2"
        if reads != ("2" if fixed else "3") or blend != state or rt0 == rt1:
            return "wrong mask fetch or blend for " + op
        seq = int(seq)
        row = int(enc), op[0], rt0, rt1
        if seq in section or events.setdefault(seq, row) != row:
            return "inconsistent or duplicate mask draw"
        section.add(seq)
    groups, ids, last_seq, last_enc = [], set(), 0, 0
    for seq, (enc, op, rt0, rt1) in sorted(events.items()):
        ids.add((rt0, rt1))
        if enc != last_enc:
            if last_enc and enc != last_enc + 1:
                return "invalid encoder order"
            groups.append("")
        # The last two encoders straddle a store/load and contain no
        # intervening seed. Each new trial starts with seed + green.
        delta = 1 if enc == last_enc or len(groups) == 5 else 3
        if last_seq and seq != last_seq + delta:
            return "interrupted mask sequence"
        groups[-1] += op
        last_seq, last_enc = seq, enc
    if len(ids) != 1 or groups != ["f", "m", "fmfmfm", "fmf", "mfm"]:
        return "missing mask switches, wrong order, or changed attachments"
    return None


def check(text, route=False, switch=False):
    # A wrapped main ring and the separately kept section can overlap.
    # Each section must be a strictly ordered subsequence from the same
    # process. An explicit failure always rejects the whole run.
    expected = expected_lines(switch)
    seen, pid, boot, last = set(), None, False, -1
    for line in text.splitlines():
        if line.startswith("== XNULOADER run"):
            if boot or pid:
                return "multiple boots"
            boot = True
        if line.startswith(SECTIONS):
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
    return check_switch(text, pid) if switch else None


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

    extended = ["ArcFetch[9] " + s for s in expected_lines(True)]
    flow = []
    seq = 19  # Original eight cases
    for enc, pattern in enumerate(("f", "m", "fmfmfm", "fmf", "mfm"), 1):
        if enc < 5:
            seq += 2  # Seed and green
        for op in pattern:
            seq += 1
            if op == "f":
                name, blend = "fixed writes=1 reads=2", "blend=1 rgb=0:1,5 a=0:1,5 fetch=0"
            else:
                name, blend = "manual writes=1 reads=3", "blend=0 rgb=0:1,0 a=0:1,0 fetch=2"
            flow.append(f"ArcturusEngine[ArcFetch 9]: metal-flow: {seq} e{enc} draw arc_vertex+arc_{name} "
                        f"#11 out0=160x160/115:RGBA16Float/rgba load=1 half=1 fb=1 mask=f {blend} "
                        "#12 out1=160x160/105:RG32Float/rgb1 load=1 half=0 fb=1 mask=0 blend=0 rgb=0:1,0 a=0:1,0 fetch=1")
    run = extended + flow
    for lines in (run, run + keep + run, run[7:] + keep + run[:9]):
        error = check("\n".join(lines), switch=True)
        if error:
            raise AssertionError(error)
    invalid = [good, extended, run + flow[:1], run + keep + [flow[0].replace("#12", "#15")]]
    invalid.extend(run[:i] + run[i+1:] for i in range(len(run)))
    for a, b in (("e3 draw", "e4 draw"), ("reads=3", "reads=2"), ("writes=1", "writes=3"),
                 ("mask=0", "mask=c"), ("rgb=0:1,5", "rgb=0:1,1"), ("a=0:1,5", "a=0:1,0"),
                 ("fetch=2", "fetch=1"), ("fetch=1", "fetch=0"), ("half=1", "half=0"),
                 ("e1 draw", "e0 draw"), ("39 e5", "43 e5"), ("#11", "#12"), ("ArcFetch 9", "ArcFetch 8")):
        invalid.append([line.replace(a, b) for line in run])
    for lines in invalid:
        if not check("\n".join(lines), switch=True):
            raise AssertionError("accepted invalid switch evidence")
    if not check("\n".join(run)):
        raise AssertionError("new log accepted as original run")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("log", nargs="?", type=Path)
    parser.add_argument("--self-test", action="store_true")
    parser.add_argument("--route", action="store_true", help="also require the recorded attachment masks and fetch slots")
    parser.add_argument("--switch", action="store_true", help="require four mask trials and ordered metal-flow evidence")
    args = parser.parse_args()
    if args.self_test:
        self_test()
        print("ArcFetch verifier self-test PASS")
    if not args.log:
        if args.self_test:
            raise SystemExit(0)
        parser.error("provide a loader log or --self-test")
    problem = check(args.log.read_text(encoding="utf-8", errors="replace"), args.route, args.switch)
    if problem:
        raise SystemExit(problem)
    summary = "twelve cases and mask transitions" if args.switch else "eight cases"
    print(f"ArcFetch passed all {summary}" + (" and route checks" if args.route else ""))
