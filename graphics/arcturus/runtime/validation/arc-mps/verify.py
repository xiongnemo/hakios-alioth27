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
FILTER = {"r32": 1024, "rg32": 1024, "rgba32": 1024}
ENABLED = "PASS fp32-filter enabled"
DEVICE = "PASS device Adreno 650 Arcturus"
ORDER = [DEVICE]
for key in CASES:
    if key == "atomic":
        ORDER.append("BEGIN controls")
    if key not in ("centred", "vector"):
        ORDER.append("BEGIN " + {"integer": "sample", "scalar": "multiply"}.get(key, key))
    ORDER.append(key)
ORDER.append("done")
FP_ORDER = ORDER[:-1].copy()
FP_ORDER.insert(FP_ORDER.index("BEGIN controls") + 1, ENABLED)
for key in FILTER:
    FP_ORDER.extend(["BEGIN " + key, key])
FP_ORDER.append("done")


def parse(msg, cases):
    if msg in (DEVICE, ENABLED) or msg.startswith("BEGIN "):
        return msg, 0
    result = re.fullmatch(r"(PASS|FAIL) (\w+) count=(\d+) bad=(\d+)", msg)
    if result:
        name, count, bad = result[2], int(result[3]), int(result[4])
        if cases.get(name) == count and bad <= count and (result[1] == "PASS") == (bad == 0):
            return name, bad
    final = re.fullmatch(r"(PASS|FAIL) done cases=(\d+) failures=(\d+)", msg)
    if final and int(final[2]) == len(cases) and (final[1] == "PASS") == (int(final[3]) == 0):
        return "done", int(final[3])
    raise ValueError("unrecognised or invalid result " + msg)


# The kernel names the process in a VM diagnostic. Match only that
# record, with a timestamp and a range, never a bare ArcMPS message.
UNNEST = re.compile(
    r"\[\s*\d+\.\d+\]: ArcMPS\[\d+\] triggered unnest of range 0x[0-9a-f]+->0x[0-9a-f]+ "
    r"of DYLD shared region in VM map 0x[0-9a-f]+\.(?: While not abnormal for debuggers, "
    r"this increases system memory footprint almost permanently \(until the shared region is re-slid\)\.)?"
)


def verify(lines, fp32=False):
    cases = {**CASES, **FILTER} if fp32 else CASES
    order = FP_ORDER if fp32 else ORDER
    pid, boot, last = None, False, -1
    driver = set()
    seen = {}
    for line in lines:
        if line.startswith("== XNULOADER run"):
            if pid or boot:
                raise ValueError("multiple boots")
            boot = True
        if line.startswith(("--- kept lines ", "--- end of kept lines ", "--- kernel message buffer ", "== END OF LOG ==")):
            last = -1
        switch = re.search(r"ArcturusEngine\[ArcMPS (\d+)\]: fp32-probe: enabled for ArcMPS", line)
        if switch:
            driver.add(switch[1])
        m = re.search(r"ArcMPS\[(\d+)\] (.*)", line)
        if not m or UNNEST.fullmatch(line.rstrip()):
            continue
        if pid is not None and pid != m[1]:
            raise ValueError("multiple ArcMPS processes")
        pid = m[1]
        msg = m[2].strip()
        if msg.startswith("INFO "):
            continue
        key, bad = parse(msg, cases)
        i = order.index(key)
        if i <= last or seen.setdefault(key, bad) != bad:
            raise ValueError("inconsistent, repeated or misplaced " + key)
        last = i
    missing = [name for name in order if name not in seen]
    if missing:
        raise ValueError("missing " + ", ".join(missing))
    if fp32 and driver != {pid}:
        raise ValueError("no matching ArcMPS driver opt-in")
    failed = [f"{name} {seen[name]}/{count}" for name, count in cases.items() if seen[name]]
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
    vm = ("[  12.345678]: ArcMPS[501] triggered unnest of range 0x1000->0x2000 "
          "of DYLD shared region in VM map 0xabcd.")
    verify(good + replay + [vm] + good)
    verify(good[:1] + ["ArcMPS[501] INFO mps=1 float32_filter=0"] + good[1:])
    verify(good[6:] + replay + good[:8])
    wrong = [line.replace("PASS product count=256 bad=0", "FAIL product count=256 bad=250")
             .replace("PASS done cases=14 failures=0", "FAIL done cases=14 failures=1") for line in good]
    for bad in ([], wrong, good + [vm.split("]: ", 1)[1]], good + [vm + " ArcMPS[501] FAIL timeout"],
                good[:-1], good[1:], good + good[-1:], good + replay + wrong,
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


    extended = good[:-1].copy()
    extended.insert(FP_ORDER.index(ENABLED), "ArcMPS[501] " + ENABLED)
    for name in FILTER:
        extended += [f"ArcMPS[501] BEGIN {name}", f"ArcMPS[501] PASS {name} count=1024 bad=0"]
    extended.append("ArcMPS[501] PASS done cases=17 failures=0")
    extended.insert(0, "ArcturusEngine[ArcMPS 501]: fp32-probe: enabled for ArcMPS")
    verify(extended, True)
    for lines, enabled in ((good, True), (extended, False), (extended[1:], True),
                           ([s.replace("ArcMPS 501", "ArcMPS 502") for s in extended], True),
                           ([s for s in extended if ENABLED not in s], True),
                           ([s for s in extended if "rg32 " not in s], True),
                           ([s.replace("count=1024", "count=512") for s in extended], True)):
        try:
            verify(lines, enabled)
        except ValueError:
            continue
        raise AssertionError("accepted wrong FP32 configuration")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("log", nargs="?", type=Path)
    parser.add_argument("--self-test", action="store_true")
    parser.add_argument("--fp32", action="store_true", help="require the additional FP32 linear sampler checks")
    args = parser.parse_args()
    if args.self_test:
        self_test()
        print("ArcMPS verifier self-test PASS")
    if args.log:
        try:
            verify(args.log.read_text(errors="replace").splitlines(), args.fp32)
        except ValueError as error:
            parser.error(str(error))
        print("ArcMPS PASS, 17 cases" if args.fp32 else "ArcMPS PASS, 14 cases")
    elif not args.self_test:
        parser.error("provide a loader log or --self-test")
