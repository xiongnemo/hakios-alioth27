#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Verify an ArcScale comparison or a single dual-capability run."""

import argparse
import math
from pathlib import Path
import re

NATIVE = {"r32down": 128, "r32up": 2048, "r16down": 128, "r16up": 2048}
CASES = {"base": NATIVE, "probe": {**NATIVE, "direct": 1536, "swapped": 1536}}
CAP = r"CAP device=650 fp32=(-1|0|1) mps=1 masks_apple_common_mac_metal3=([a-f0-9]+,[a-f0-9]+,[a-f0-9]+,[a-f0-9]+)"
MARKER = r"ArcScale\[([1-9]\d*)\] (base|probe|query) (.+)"
ORDER = []
for role, cases in CASES.items():
    ORDER.append((role, "CAP"))
    for name in cases:
        ORDER.extend((role, key + name) for key in ("BEGIN ", "INFO ", "result "))
    ORDER.append((role, "done"))


def parse(msg, cases):
    cap = re.fullmatch(CAP, msg)
    if cap:
        return "CAP", (cap[1], cap[2])
    if msg.startswith("BEGIN "):
        return msg, None
    native = re.fullmatch(r"INFO (\w+) twice=(\d+) nonfinite=(\d+) first=(\S+) mid=(\S+) last=(\S+)", msg)
    if native:
        name, twice, nonfinite = native[1], int(native[2]), int(native[3])
        sample = tuple(float(x) for x in native.groups()[3:])
        if name in NATIVE and twice + nonfinite <= NATIVE[name] and (nonfinite or all(map(math.isfinite, sample))):
            return "INFO " + name, (twice, nonfinite, native[4])
    taps = re.fullmatch(r"INFO (direct|swapped) dynamic_bad=(\d+),(\d+) static_bad=(\d+),(\d+) first=(\S+)", msg)
    if taps:
        errors = tuple(int(x) for x in taps.groups()[1:5])
        first = tuple(float(x) for x in taps[6].split(","))
        if len(first) == 4 and max(errors) <= 384:
            want = (0.0087890625, 0.0234375)
            signature = (*want, *want) if taps[1] == "direct" else (*want[::-1], *want)
            if all(n or (math.isfinite(v) and abs(v - ref) < 0.0002)
                   for n, v, ref in zip(errors, first, signature)):
                return "INFO " + taps[1], (sum(errors), taps[6])
    result = re.fullmatch(r"(PASS|FAIL) (\w+) count=(\d+) bad=(\d+)", msg)
    if result:
        name, count, bad = result[2], int(result[3]), int(result[4])
        if cases.get(name) == count and bad <= count and (result[1] == "PASS") == (bad == 0):
            return "result " + name, bad
    final = re.fullmatch(r"(PASS|FAIL) done cases=(\d+) failures=(\d+)", msg)
    if final and int(final[2]) == len(cases) and (final[1] == "PASS") == (int(final[3]) == 0):
        return "done", int(final[3])
    raise ValueError("invalid marker " + msg)


def verify(lines, emit=print, mode="pair"):
    # A standalone run must prove both answers through the existing queries.
    # The original paired probe is a separate experiment with its own driver marker.
    standalone = mode in ("baseline", "enabled")
    selected = "probe" if mode == "enabled" else "base"
    roles = {selected: CASES[selected]} if standalone else CASES
    order = [key for key in ORDER if key[0] in roles]
    expected = int(mode == "enabled")
    pids, driver, seen = {}, set(), {}
    boot, last = False, -1
    for line in lines:
        if line.startswith("== XNULOADER run"):
            if boot or pids:
                raise ValueError("multiple boots")
            boot = True
        if line.startswith(("--- kept lines ", "--- end of kept lines ", "--- kernel message buffer ", "== END OF LOG ==")):
            last = -1
        switch = re.search(r"ArcturusEngine\[ArcMPS (\d+)\]: fp32-probe: enabled for ArcMPS", line)
        if switch:
            driver.add(switch[1])
        # Device services may also print "opened by ArcScale[pid], type 0".
        if not re.search(r"ArcScale\[\d+\] (base|probe|query)\b", line):
            continue
        marker = re.search(MARKER, line)
        if not marker:
            raise ValueError("incomplete marker")
        pid, role, msg = marker.groups()
        if (role == "query") != standalone:
            raise ValueError("wrong probe type for " + mode)
        if standalone:
            role = selected
            if msg.startswith("CAP "):
                dual = re.fullmatch(r"CAP device=650 fp32=(-?\d+) format_filter=(-?\d+) mps=1 masks_apple_common_mac_metal3=(\S+)", msg)
                if not dual or dual[1] != str(expected) or dual[2] != str(expected):
                    raise ValueError("expected both filtering answers " + str(expected) + ", got " + msg)
                emit(f"{mode} pid={pid} fp32={dual[1]} format_filter={dual[2]}")
                msg = msg.replace(" format_filter=" + dual[2], "")
        if pids.setdefault(role, pid) != pid:
            raise ValueError("more than one " + role + " process")
        key, value = parse(msg.strip(), CASES[role])
        pair = (role, key)
        index = order.index(pair)
        if index <= last or seen.setdefault(pair, value) != value:
            raise ValueError("inconsistent, repeated or misplaced " + str(pair))
        last = index
    for pair in order:
        if pair not in seen:
            raise ValueError("missing " + str(pair))
    if not standalone:
        if pids["base"] == pids["probe"] or driver != {pids["probe"]}:
            raise ValueError("expected two processes and only the probe driver switch")
        if seen["probe", "CAP"][0] != "1" or seen["base", "CAP"][1] != seen["probe", "CAP"][1]:
            raise ValueError("different GPU families or missing FP32 opt-in")
    elif seen[selected, "CAP"][1] != "3,1,0,0":
        raise ValueError("expected the same Apple1/Apple2/Common1 feature profile")
    failed = []
    for role, cases in roles.items():
        cap, masks = seen[role, "CAP"]
        emit(f"{role} pid={pids[role]} fp32={cap} family masks={masks}")
        failures = 0
        for name, count in cases.items():
            bad, info = seen[role, "result " + name], seen[role, "INFO " + name]
            if name in NATIVE:
                twice, nonfinite, first = info
                # The two models differ at all downsample positions, and
                # at all but the upper-left position during upsampling.
                if nonfinite > bad or twice > bad + int(name.endswith("up")):
                    raise ValueError("inconsistent model counts " + name)
                if not bad and name.endswith("down") and abs(float(first) - 0.0234375) > 0.0006:
                    raise ValueError("inconsistent first pixel " + name)
                detail = f"twice={twice} nonfinite={nonfinite} first={first}"
            else:
                if bad != info[0]:
                    raise ValueError("inconsistent control counts " + name)
                detail = "first=" + info[1]
            emit(f"  {name} bad={bad}/{count} {detail}")
            if bad:
                failures += 1
                failed.append(f"{role} {name}")
        if failures != seen[role, "done"]:
            raise ValueError("inconsistent failure count for " + role)
    if failed:
        raise ValueError("numerical mismatches " + ", ".join(failed))


def self_test():
    good = []
    for role, cases in CASES.items():
        probe = role == "probe"
        if probe:
            good.append("ArcturusEngine[ArcMPS 42]: fp32-probe: enabled for ArcMPS")
        prefix = f"ArcScale[{42 if probe else 41}] {role} "
        good.append(prefix + f"CAP device=650 fp32={int(probe)} mps=1 masks_apple_common_mac_metal3=3,1,0,0")
        for name, count in cases.items():
            good.append(prefix + "BEGIN " + name)
            if name in NATIVE:
                up = name.endswith("up")
                info = f"twice={int(up)} nonfinite=0 first={0 if up else 0.0234375} mid=0.5 last=1.17"
            else:
                a, b = "0.0087890625", "0.0234375"
                uv = f"{a},{b}" if name == "direct" else f"{b},{a}"
                info = f"dynamic_bad=0,0 static_bad=0,0 first={uv},{a},{b}"
            good.extend([prefix + f"INFO {name} {info}", prefix + f"PASS {name} count={count} bad=0"])
        good.append(prefix + f"PASS done cases={len(cases)} failures=0")

    def quiet(_):
        pass

    replay = ["--- kept lines replay ---"]
    verify(good, quiet)
    verify(good[:2] + ["MiniIOSurface: opened by ArcScale[41], type 0"] + good[2:], quiet)
    verify(good[10:] + replay + good[:16], quiet)
    verify([s.replace("fp32=0", "fp32=1") for s in good], quiet)
    verify([s.replace("fp32=0", "fp32=-1") for s in good], quiet)
    invalid = [good[:i] + good[i + 1:] for i in range(len(good))]
    invalid.extend([good + good[-1:], good + ["== XNULOADER run next"], good + replay + ["ArcScale[42] probe FAIL exception"]])
    for a, b in (("ArcScale[41]", "ArcScale[42]"), ("probe CAP device=650 fp32=1", "probe CAP device=650 fp32=0"),
                 ("fp32=0 mps=1", "fp32=0 mps=0"), ("count=1536", "count=1535"), ("twice=0", "twice=128"),
                 ("dynamic_bad=0,0", "dynamic_bad=0,1"), ("0.0087890625", "0.0234375"), ("first=0.0234375", "first=nan"),
                 ("base CAP device=650 fp32=0 mps=1 masks_apple_common_mac_metal3=3", "base CAP device=650 fp32=0 mps=1 masks_apple_common_mac_metal3=7")):
        invalid.append([s.replace(a, b) for s in good])
    invalid.append([s.replace("r32down twice=0 nonfinite=0 first=0.0234375", "r32down twice=128 nonfinite=0 first=0.00878906")
                    .replace("PASS r32down count=128 bad=0", "FAIL r32down count=128 bad=128")
                    .replace("PASS done cases=4 failures=0", "FAIL done cases=4 failures=1")
                    .replace("PASS done cases=6 failures=0", "FAIL done cases=6 failures=1") for s in good])
    for bad in invalid:
        try:
            verify(bad, quiet)
        except ValueError:
            continue
        raise AssertionError("accepted invalid evidence")
    total_bad = len(invalid)
    for mode, role, flag in [("baseline", "base", "0"), ("enabled", "probe", "1")]:
        data = [line.replace("] " + role + " ", "] query ").replace(" mps=", " format_filter=" + flag + " mps=")
                for line in good if "] " + role + " " in line]
        verify(data, quiet, mode)
        verify(data[4:] + replay + data[:5], quiet, mode)
        bad_cases = [data[:-1], data[1:], good, data + data[-1:]]
        for a, b in [("fp32=" + flag, "fp32=" + str(1 - int(flag))),
                     ("format_filter=" + flag, "format_filter=" + str(1 - int(flag))),
                     ("format_filter=" + flag, "format_filter=-1"),
                     ("format_filter=" + flag, "format_filter=-2"),
                     (" format_filter=" + flag, ""), ("=3,1,0,0", "=7,1,0,0"),
                     ("r32down count=128", "r32down count=127"), ("r16up count=2048", "r16up count=2047")]:
            bad_cases.append([line.replace(a, b) for line in data])
        if flag == "1":
            for a, b in [("dynamic_bad=0,0", "dynamic_bad=0,1"), ("static_bad=0,0", "static_bad=1,0"),
                         ("swapped count=1536", "swapped count=1535")]:
                bad_cases.append([line.replace(a, b) for line in data])
        for bad in bad_cases:
            try:
                verify(bad, quiet, mode)
            except ValueError:
                total_bad += 1
                continue
            raise AssertionError("accepted invalid " + mode + " evidence")
    print(f"ArcScale verifier PASS (9 valid, {total_bad} invalid)")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("log", nargs="?", type=Path)
    parser.add_argument("--self-test", action="store_true")
    parser.add_argument("--mode", choices=("pair", "baseline", "enabled"), default="pair")
    args = parser.parse_args()
    if args.self_test:
        self_test()
    if args.log:
        try:
            verify(args.log.read_text(errors="replace").splitlines(), mode=args.mode)
        except ValueError as error:
            parser.error(str(error))
        print("ArcScale PASS")
    elif not args.self_test:
        parser.error("provide a loader log or --self-test")
