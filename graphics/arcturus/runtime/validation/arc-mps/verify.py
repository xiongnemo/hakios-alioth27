#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Check the ordered results of one ArcMPS process in one loader log."""

import argparse
from pathlib import Path
import re


CASES = {
    "sweep": 1024, "bgra": 768, "rgba": 768, "bilinear": 128,
    "product": 256, "small": 16, "outer": 256, "identity": 256, "padded": 256,
    "atomic": 768, "integer": 128, "centred": 128, "scalar": 256, "vector": 256,
}
DEVICE = "PASS device Adreno 650 Arcturus"
ORDER = [DEVICE]
for key in CASES:
    if key == "atomic":
        ORDER.append("BEGIN controls")
    if key not in ("centred", "vector"):
        ORDER.append("BEGIN " + {"integer": "sample", "scalar": "multiply"}.get(key, key))
    ORDER.append(key)
ORDER.append("done")


def parse(msg):
    if msg == DEVICE or msg.startswith("BEGIN "):
        return msg, 0
    result = re.fullmatch(r"(PASS|FAIL) (\w+) count=(\d+) bad=(\d+)", msg)
    if result:
        name, count, bad = result[2], int(result[3]), int(result[4])
        if CASES.get(name) == count and bad <= count and (result[1] == "PASS") == (bad == 0):
            return name, bad
    final = re.fullmatch(r"(PASS|FAIL) done cases=(\d+) failures=(\d+)", msg)
    if final and int(final[2]) == len(CASES) and (final[1] == "PASS") == (int(final[3]) == 0):
        return "done", int(final[3])
    raise ValueError("unrecognised or invalid result " + msg)


def verify(lines):
    pid, boot, last = None, False, -1
    seen = {}
    for line in lines:
        if line.startswith("== XNULOADER run"):
            if pid or boot:
                raise ValueError("multiple boots")
            boot = True
        if line.startswith(("--- kept lines ", "--- end of kept lines ", "--- kernel message buffer ", "== END OF LOG ==")):
            last = -1
        m = re.search(r"ArcMPS\[(\d+)\] (.*)", line)
        if not m:
            continue
        if pid is not None and pid != m[1]:
            raise ValueError("multiple ArcMPS processes")
        pid = m[1]
        msg = m[2].strip()
        if msg.startswith("INFO "):
            continue
        key, bad = parse(msg)
        i = ORDER.index(key)
        if i <= last or seen.setdefault(key, bad) != bad:
            raise ValueError("inconsistent, repeated or misplaced " + key)
        last = i
    missing = [name for name in ORDER if name not in seen]
    if missing:
        raise ValueError("missing " + ", ".join(missing))
    failed = [f"{name} {seen[name]}/{count}" for name, count in CASES.items() if seen[name]]
    if len(failed) != seen["done"]:
        raise ValueError("inconsistent failure count")
    if failed:
        raise ValueError("numerical mismatches " + ", ".join(failed))


def self_test():
    good = []
    for key in ORDER:
        if key == "done":
            msg = "PASS done cases=14 failures=0"
        elif key in CASES:
            msg = f"PASS {key} count={CASES[key]} bad=0"
        else:
            msg = key
        good.append("ArcMPS[501] " + msg)
    replay = ["--- kept lines replay ---"]
    verify(good)
    verify(good[:1] + ["ArcMPS[501] INFO mps=1 float32_filter=0"] + good[1:])
    verify(good[6:] + replay + good[:8])
    wrong = [line.replace("PASS product count=256 bad=0", "FAIL product count=256 bad=250")
             .replace("PASS done cases=14 failures=0", "FAIL done cases=14 failures=1") for line in good]
    for bad in ([], wrong, good[:-1], good[1:], good + good[-1:], good + replay + wrong,
                good + ["ArcMPS[501] FAIL timeout 150s"],
                good[:6] + [good[7], good[6]] + good[8:],
                good[:-1] + [good[-1].replace("[501]", "[502]")],
                ["== XNULOADER run"] + good + ["== XNULOADER run"],
                [s.replace("count=256", "count=255") for s in good],
                [s.replace("bad=0", "bad=1") for s in good],
                [s.replace("cases=14", "cases=13") for s in good],
                [s.replace("failures=1", "failures=2") for s in wrong],
                [s.replace("bad=250", "bad=257") for s in wrong],
                [s for s in good if "centred" not in s]):
        try:
            verify(bad)
        except ValueError:
            continue
        raise AssertionError("accepted invalid ArcMPS evidence")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("log", nargs="?", type=Path)
    parser.add_argument("--self-test", action="store_true")
    args = parser.parse_args()
    if args.self_test:
        self_test()
        print("ArcMPS verifier self-test PASS")
    if args.log:
        try:
            verify(args.log.read_text(errors="replace").splitlines())
        except ValueError as error:
            parser.error(str(error))
        print("ArcMPS PASS, 14 cases")
    elif not args.self_test:
        parser.error("provide a loader log or --self-test")
