#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Verify one ArcOrder client and its matching command queue diagnostics."""

import argparse
from pathlib import Path
import re

SECTIONS = ("--- kept lines ", "--- end of kept lines ", "--- kernel message buffer ")
CLIENT = re.compile(r"ArcOrder\[([1-9]\d*)\] (.*)")
DRIVER = re.compile(r"ArcturusEngine\[ArcOrder ([1-9]\d*)\]: queue: (caller.*)")


# The kernel names the process in a VM diagnostic. Match only that
# record, with a timestamp and a range, never a bare ArcOrder message.
UNNEST = re.compile(
    r"\[\s*\d+\.\d+\]: ArcOrder\[\d+\] triggered unnest of range 0x[0-9a-f]+->0x[0-9a-f]+ "
    r"of DYLD shared region in VM map 0x[0-9a-f]+\.(?: While not abnormal for debuggers, "
    r"this increases system memory footprint almost permanently \(until the shared region is re-slid\)\.)?"
)


def expected(caller, nested):
    rows = ["BEGIN Adreno 650 Arcturus"]
    for name, order in (("head", "A"), ("event", "AB"), ("reserved", "ABC"), ("reenter", "AB")):
        rows.append("BEGIN " + name)
        if caller and name == "head":
            rows.append("caller submit 1")
        if caller and name == "reenter":
            rows.append("caller submit 2")
            if nested:
                rows.append("caller submit 3")
        rows.append(f"PASS {name} scheduled={order} completed={order} bytes={256*len(order)}")
    return rows + ["PASS done cases=4/4"]


def check(text, caller=True, qos=False):
    # B in the reentry trial may enqueue just before or just after A
    # relinquishes its ticket. Both outcomes retain the same visible order.
    rows = expected(caller, True)
    seen, pid, boot, mode, last = set(), None, False, False, -1
    for line in text.splitlines():
        if line.startswith("== XNULOADER run"):
            if boot or pid:
                raise ValueError("multiple boots")
            boot = True
        if line.startswith(SECTIONS):
            last = -1
        if UNNEST.fullmatch(line):
            continue
        driver = DRIVER.search(line)
        match = driver or CLIENT.search(line)
        if not match:
            continue
        if pid and pid != match[1]:
            raise ValueError("different ArcOrder processes")
        pid = match[1]
        msg = match[2].strip()
        if driver and msg.startswith("caller="):
            if msg != f"caller={int(caller)} qos={int(qos)}":
                raise ValueError("unexpected queue mode " + msg)
            mode = True
            continue
        if msg not in rows or bool(driver) != msg.startswith("caller submit "):
            raise ValueError("unexpected result " + msg)
        i = rows.index(msg)
        if i <= last:
            raise ValueError("out-of-order or duplicate " + msg)
        seen.add(msg)
        last = i
    if (caller or qos) and not mode:
        raise ValueError("missing queue mode")
    for msg in expected(caller, False):
        if msg not in seen:
            raise ValueError("missing " + msg)
    return sum(msg.startswith("caller submit ") for msg in seen)


def self_test():
    prefix = "ArcturusEngine[ArcOrder 42]: queue: "
    keep = ["--- kept lines replay ---"]
    vm = ("[  12.345678]: ArcOrder[42] triggered unnest of range 0x1000->0x2000 "
          "of DYLD shared region in VM map 0xabcd.")
    for caller, qos in [(True, False), (True, True), (False, False), (False, True)]:
        for nested in ([False, True] if caller else [False]):
            good = [prefix + f"caller={int(caller)} qos={int(qos)}"]
            good += [(prefix if s.startswith("caller ") else "ArcOrder[42] ") + s for s in expected(caller, nested)]
            for lines in (good, [vm] + good, good + keep + good, good[4:] + keep + good[:6]):
                assert check("\n".join(lines), caller, qos) == (2 + nested if caller else 0)
            invalid = [good + [vm + " FAIL"], good + [vm.split("]: ")[1]],
                       good + [good[-1]], good + keep + ["ArcOrder[42] FAIL timeout 15s"],
                       good + ["== XNULOADER run"], good + keep + ["ArcOrder[43] BEGIN head"],
                       good + [prefix + "caller submit 4"]]
            for i, row in enumerate(good):
                if row.endswith("caller submit 3") or (i == 0 and not (caller or qos)):
                    continue
                invalid.append(good[:i] + good[i+1:])
            for a, b in (("scheduled=AB", "scheduled=BA"), ("completed=ABC", "completed=BAC"),
                         ("bytes=768", "bytes=256"), ("qos=", "qos=9"), ("ArcOrder 42", "ArcOrder 41")):
                invalid.append([line.replace(a, b) for line in good])
            if caller:
                bad = good.copy()
                bad.insert(bad.index("ArcOrder[42] BEGIN event") + 1, bad.pop(bad.index(prefix + "caller submit 2")))
                invalid.append(bad)
            for lines in invalid:
                try:
                    check("\n".join(lines), caller, qos)
                except ValueError:
                    continue
                raise AssertionError("accepted invalid ArcOrder evidence")
    print("ArcOrder verifier self-test PASS")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("log", type=Path, nargs="?")
    parser.add_argument("--baseline", action="store_true", help="expect no caller submissions")
    parser.add_argument("--qos", action="store_true", help="expect the queue priority option enabled")
    parser.add_argument("--self-test", action="store_true")
    args = parser.parse_args()
    if args.self_test:
        self_test()
    if args.log:
        try:
            count = check(args.log.read_text(errors="replace"), not args.baseline, args.qos)
        except ValueError as exc:
            parser.error(str(exc))
        print(f"ArcOrder PASS 4/4, caller submissions {count}")
    elif not args.self_test:
        parser.error("provide a loader log or --self-test")
