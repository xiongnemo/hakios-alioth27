#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Verify one ArcFetch run. Accept matching replays only across loader sections."""
import argparse
from pathlib import Path
import re

CASES = ("seed", "green", "clear-fetch", "seed-fetch", "green-fetch", "overlap", "reload", "highlight")
EXTRA = ("mask-fixed", "mask-manual", "mask-switch", "mask-reload")
LAYERS = (("pack10", 130), ("to8", 96), ("relay8", 128), ("alpha-over", 130), ("alpha-twice", 130))
SECTIONS = ("--- kept lines ", "--- end of kept lines ", "--- kernel message buffer ")


# Repeat all four directions under each initialisation policy. Retrace the
# policy sequence in reverse to expose dependence on a previous pass.
INIT = ("clear-zero", "clear-tag", "load-zero", "load-tag")
SWEEP = [name for name in INIT + INIT[::-1] for _ in range(4)]


def expected_lines(switch=False, layers=False, alpha_view=False, coverage=False, prim_order=False, winding=False, winding_init=False, winding_u8=False):
    if winding_init or winding_u8:
        return ["begin winding-u8" if winding_u8 else "begin winding-init", "PASS setup Adreno 650 Arcturus",
                *(f"PASS case=init-{i:02}-{name} bad=0,0,0 pixels=65426" for i, name in enumerate(SWEEP)),
                "PASS done cases=32/32"]
    if winding:
        return ["begin winding", "PASS setup Adreno 650 Arcturus",
                *(f"PASS case=winding-{layout}-{turn}-{front} bad=0,0,0 pixels=65426"
                  for layout in ("rg", "mrt") for front in ("cw", "ccw") for turn in ("plain", "turned")), "PASS done cases=8/8"]
    if prim_order:
        return ["begin prim-order", "PASS setup Adreno 650 Arcturus",
                *(f"PASS case=order-{name} inst={inst} layers=4 targets={3 if name == 'mrt' else 1} bad=0,0,0 pixels=65536"
                  for name in ("rg", "h", "mrt") for inst in (0, 1)), "PASS done cases=6/6"]
    if coverage:
        return ["begin coverage", "PASS setup Adreno 650 Arcturus",
                *(f"PASS case=cov-{name} bad=0,0,0 pixels=25600" for name in ("cut", "bias", "mrt")),
                "PASS case=cov-drop bad=0 stored=1 pixels=25600",
                "PASS case=cov-reload bad=0,0,0 pixels=25600", "PASS done cases=5/5"]
    if alpha_view:
        return ["begin alpha-view", "PASS setup Adreno 650 Arcturus", "PASS case=r8-write bad=0 pixels=8643",
                *(f"PASS case={name} bad=0,0,0 pixels=8643" for name in ("a8-view", "a8-direct", "r8-direct")),
                "PASS done cases=4/4"]
    if layers:
        return ["begin layers", "PASS setup Adreno 650 Arcturus",
                *(f"PASS case={name} bad=0,0,0 pixels={n*n}" for name, n in LAYERS),
                "PASS done cases=5/5"]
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


def check_layers(text, pid):
    prefix = f"ArcturusEngine[ArcFetch {pid}]: metal-flow: "
    section, events = set(), {}
    for line in text.splitlines():
        if line.startswith(SECTIONS):
            section.clear()
        if prefix not in line:
            continue
        msg = line.split(prefix, 1)[1].strip()
        if msg.startswith("enabled "):
            continue
        event = re.fullmatch(r"([1-6]) e([1-5]) draw arc_vertex\+arc_(pack|bgra|layers) writes=7 reads=7 (.+)", msg)
        if not event:
            return "invalid layers route " + msg
        seq = int(event[1])
        if seq in section or events.setdefault(seq, event.groups()[1:]) != event.groups()[1:]:
            return "inconsistent or duplicate layer draw"
        section.add(seq)
    if len(events) != 6:
        return "missing layers draw"
    fp, rg, ten, eight = "115:RGBA16Float/rgba", "105:RG32Float/rgb1", "90:RGB10A2Unorm/rgba", "80:BGRA8Unorm/rgba"
    outputs, over_inputs = [], None
    for seq in range(1, 7):
        enc, op, rest = events[seq]
        if int(enc) != min(seq, 5) or op != ("pack", "bgra", "bgra", "layers", "layers", "layers")[seq-1]:
            return "wrong layer sequence"
        n = LAYERS[int(enc)-1][1]
        formats = (ten, rg, fp) if seq == 1 else (eight, rg, eight) if seq <= 3 else (fp, rg, fp)
        ids, slots = [], []
        for i, fmt in enumerate(formats):
            item = re.match(rf"#([1-9]\d*) out{i}={n}x{n}/{fmt} load={1 if seq == 6 else 2} "
                            rf"half={int(i != 1)} fb=1 mask={'c' if i == 1 else 'f'} "
                            r"blend=0 rgb=0:1,0 a=0:1,0 fetch=([a-f0-9]+) ", rest)
            if not item:
                return f"wrong target {i} on layer draw {seq}"
            ids.append(item[1])
            slots.append(int(item[2], 16))
            rest = rest[item.end():]
        if len(set(ids)) != 3 or len(set(slots)) != 3 or any(s < 2 or s & (s-1) for s in slots):
            return "aliased targets or fetch slots"
        if seq == 1:
            if not re.fullmatch(r"t0=#[1-9]\d*/115", rest):
                return "missing half source"
        elif seq <= 3:
            if rest != f"t0=#{outputs[-1][0]}/" + ("90" if seq == 2 else "80"):
                return "broken packed texture chain"
        else:
            if slots != [16, 64, 32]:
                return "expected layer fetch slots 4,6,5"
            bindings = re.fullmatch(rf"t0=#([1-9]\d*)/1 t1=#{outputs[0][0]}/90 t2=#{outputs[2][0]}/80 t3=#([1-9]\d*)/80", rest)
            if not bindings or (seq > 4 and rest != over_inputs) or (seq == 6 and ids != outputs[-1]):
                return "incorrect layer bindings or overlap"
            over_inputs = rest
        outputs.append(ids)
    return None


def check_alpha_route(text, pid):
    prefix = f"ArcturusEngine[ArcFetch {pid}]: metal-flow: "
    events, last = {}, 0
    for line in text.splitlines():
        if line.startswith(SECTIONS):
            last = 0
        if prefix not in line:
            continue
        msg = line.split(prefix, 1)[1].strip()
        if msg.startswith("enabled "):
            continue
        draw = re.fullmatch(r"([1-4]) e\1 draw av_vertex\+av_(.+)", msg)
        if not draw or int(draw[1]) <= last:
            return "unexpected alpha-view draw " + msg
        last = int(draw[1])
        if events.setdefault(last, draw[2]) != draw[2]:
            return "conflicting alpha-view replay"
    if len(events) != 4:
        return "missing alpha-view draws"
    plain = "blend=0 rgb=0:1,0 a=0:1,0 fetch=0"
    over = "blend=1 rgb=0:1,5 a=0:1,5 fetch=0"
    writer = re.fullmatch(r"write writes=1 reads=0 #([1-9]\d*) out0=129x67/10:R8Unorm/rgb1 "
                          r"load=2 half=0 fb=0 mask=8 " + plain, events[1])
    if not writer:
        return "unexpected R8 producer"
    targets, sources = [], []
    for seq in range(2, 5):
        pattern = "read writes=7 reads=0"
        for i in range(3):
            pattern += (rf" #([1-9]\d*) out{i}=129x67/70:RGBA8Unorm/rgba load=2 half=0 fb=0 mask=f "
                        + (over if i == 2 else plain))
        fmt = 10 if seq == 4 else 1
        state = re.fullmatch(pattern + rf" t0=#([1-9]\d*)/{fmt} t1=#\4/{fmt}", events[seq])
        if not state or (targets and targets != state.groups()[:3]):
            return f"wrong alpha-view targets, blend or source at draw {seq}"
        targets = state.groups()[:3]
        sources.append(state[4])
    if len(set(targets).union(sources)) != 6 or sources[2] != writer[1]:
        return "expected separate A8 view and A8 control followed by the original R8 texture"
    return None


# The kernel names the process in a VM diagnostic. Match only that
# record, with a timestamp and a range, never a bare ArcFetch message.
UNNEST = re.compile(
    r"\[\s*\d+\.\d+\]: ArcFetch\[\d+\] triggered unnest of range 0x[0-9a-f]+->0x[0-9a-f]+ "
    r"of DYLD shared region in VM map 0x[0-9a-f]+\.(?: While not abnormal for debuggers, "
    r"this increases system memory footprint almost permanently \(until the shared region is re-slid\)\.)?"
)


def coverage_route(ids):
    # The fragment signatures specify fetch order. A store may be omitted
    # only on the two scratch attachments in the fourth trial.
    a, b, c = ids
    for i in range(5):
        n, e = 3*i+1, i+1
        keep = int(i != 3)
        clear = "0.625,0.5" if i == 1 else "0,0"
        yield f"metal-before: {n} e{e} coverage=#{b} load=2 store={keep} clear={clear} aux_load=2 aux_store={keep}"
        rg = f"#{b} out1=160x160/105:RG32Float/rgb1"
        plain = "blend=0 rgb=0:1,0 a=0:1,0 fetch="
        yield (f"metal-flow: {n} e{e} draw arc_vertex+arc_cov_rg writes=2 reads=0 "
               f"{rg} load=2 half=0 fb=0 mask=c {plain}0")
        yield (f"metal-flow: {n+1} e{e} draw arc_vertex+arc_green writes=2 reads=0 "
               f"{rg} load=1 half=0 fb=0 mask=4 blend=1 rgb=0:1,1 a=0:1,1 fetch=0")
        if i == 4:
            e += 1
            yield f"metal-before: {n+2} e{e} coverage=#{b} load=1 store=1 clear=- aux_load=1 aux_store=1"
        end = f"metal-flow: {n+2} e{e} draw arc_vertex+arc_cov_"
        rgba = "160x160/115:RGBA16Float/rgba load=1 half=1 fb=1 mask=f " + plain
        if i < 2:
            yield (f"{end}cut writes=1 reads=2 #{a} out0={rgba}0 "
                   f"{rg} load=1 half=0 fb=1 mask=0 {plain}1")
        else:
            yield (f"{end}mrt writes=7 reads=7 #{a} out0={rgba}1 "
                   f"{rg} load=1 half=0 fb=1 mask=c {plain}4 #{c} out2={rgba}2")


def check_coverage(text, pid):
    prefix = f"ArcturusEngine[ArcFetch {pid}]: "
    records, ids = [[]], {}
    for line in text.splitlines():
        if line.startswith(SECTIONS):
            records.append([])
        if prefix not in line:
            continue
        msg = line.split(prefix, 1)[1].strip()
        if not re.match(r"metal-(?:before|flow): \d", msg):
            continue
        for serial, slot in re.findall(r"#([1-9]\d*) out([012])=", msg):
            if ids.setdefault(slot, serial) != serial:
                return "attachment changed within coverage run"
        records[-1].append(msg)
    if len(ids) != 3 or len(set(ids.values())) != 3:
        return "expected three distinct coverage attachments"
    expected = list(coverage_route([ids[str(i)] for i in range(3)]))
    unique = set()
    for stream in records:
        last = -1
        for msg in stream:
            if msg not in expected:
                return "unexpected coverage route " + msg
            index = expected.index(msg)
            if index <= last:
                return "duplicate or unordered coverage record"
            unique.add(index)
            last = index
    if len(unique) != len(expected):
        return "incomplete coverage route"
    return None


def order_records(winding=False, winding_init=False, winding_u8=False):
    # Source arguments order A,C,B, so the fetch slots for outputs A,B,C are 0,2,1.
    labels = ("rg",)*4 + ("mrt",)*4 if winding else ("rg", "rg", "h", "h", "mrt", "mrt")
    if winding_init or winding_u8:
        labels = ("u8" if winding_u8 else "mrt",) * len(SWEEP)
    stem = "arc_wind" if winding or winding_init or winding_u8 else "arc_order"
    for i, label in enumerate(labels, 1):
        mask = 7 if label in ("mrt", "u8") else 1
        load = 1 if (winding_init or winding_u8) and SWEEP[i-1].startswith("load") else 2
        message = f"metal-flow: {i} e{i} draw {stem}_v+{stem}_{label} writes={mask} reads={mask}"
        for slot, fetch in enumerate((1, 4, 2) if label in ("mrt", "u8") else (1,)):
            rg = label == "rg" or slot == 1
            fmt = "105:RG32Float/rgb1" if rg else "115:RGBA16Float/rgba"
            if winding_u8 and not rg:
                fmt = "70:RGBA8Unorm/rgba" if slot == 0 else "80:BGRA8Unorm/rgba"
            message += (f" #id out{slot}=256x256/{fmt} load={load} half={int(not rg)} fb=1 mask={'c' if rg else 'f'}"
                        f" blend=0 rgb=0:1,0 a=0:1,0 fetch={fetch}")
        yield message


def check_prim_order(text, pid, winding=False, winding_init=False, winding_u8=False):
    prefix = f"ArcturusEngine[ArcFetch {pid}]: "
    expected = list(order_records(winding, winding_init, winding_u8))
    options, heads, seen = set(), set(), {}
    last = -1
    for line in text.splitlines():
        if line.startswith(SECTIONS):
            last = -1
        if prefix not in line:
            continue
        msg = line.split(prefix, 1)[1].strip()
        if msg.startswith("metal-color: this process uses "):
            options.add(msg.split("uses ", 1)[1])
        if msg.startswith("first command buffer: "):
            heads.add(msg)
        if not re.match(r"metal-flow: \d", msg):
            continue
        serials = tuple(re.findall(r"#([1-9]\d*) out", msg))
        norm = re.sub(r"#[1-9]\d* out", "#id out", msg)
        if norm not in expected or len(set(serials)) != len(serials):
            return "unexpected primitive-order draw " + msg
        j = expected.index(norm)
        if j <= last or seen.setdefault(j, serials) != serials:
            return "duplicate, misplaced or conflicting draw"
        last = j
    group = len(SWEEP) if winding_init or winding_u8 else (4 if winding else 2)
    if len(seen) != len(expected) or any(seen[i] != seen[i - i % group] for i in range(len(expected))):
        return "missing primitive draw or changed attachment"
    sysmem = options == {"sysmem only"} and r"0 binning=0 min_draws=\d+"
    gmem = options == {"GMEM wherever eligible (no threshold or tuner)"} and r"1 binning=[01] min_draws=0"
    if not (sysmem or gmem) or len(heads) != 1 or not re.fullmatch("first command buffer: gmem=" + (sysmem or gmem), heads.pop()):
        return "missing or inconsistent path selection"
    return None


def check(text, route=False, switch=False, layers=False, alpha_view=False, coverage=False, prim_order=False, winding=False, winding_init=False, winding_u8=False):
    # A wrapped main ring and the separately kept section can overlap.
    # Each section must be a strictly ordered subsequence from the same
    # process. An explicit failure always rejects the whole run.
    expected = expected_lines(switch, layers, alpha_view, coverage, prim_order, winding, winding_init, winding_u8)
    seen, pid, boot, last = set(), None, False, -1
    for line in text.splitlines():
        if line.startswith("== XNULOADER run"):
            if boot or pid:
                return "multiple boots"
            boot = True
        if line.startswith(SECTIONS):
            last = -1
        if UNNEST.fullmatch(line):
            continue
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
    if prim_order or winding or winding_init or winding_u8:
        return check_prim_order(text, pid, winding, winding_init, winding_u8) if route else None
    if coverage:
        return check_coverage(text, pid) if route else None
    if alpha_view:
        return check_alpha_route(text, pid) if route else None
    if layers:
        return check_layers(text, pid) if route else None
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
    prefix = "ArcturusEngine[ArcFetch 55]: "
    output = "\n".join("ArcFetch[55] " + line for line in expected_lines(prim_order=True))
    draws = []
    for line in order_records():
        for i in range(3):
            line = line.replace("#id", f"#{i+1}", 1)
        draws.append(prefix + line)
    for label, state in (("sysmem only", "0 binning=0 min_draws=32"),
                         ("GMEM wherever eligible (no threshold or tuner)", "1 binning=1 min_draws=0")):
        trace = output + "\n" + prefix + "metal-color: this process uses " + label + "\n"
        trace += prefix + "first command buffer: gmem=" + state + "\n" + "\n".join(draws)
        for ok in (trace, trace + "\n--- kept lines (ArcFetch) ---\n" + trace):
            problem = check(ok, route=True, prim_order=True)
            if problem:
                raise AssertionError(problem)
        for bad in (trace.replace("bad=0", "bad=1"), trace.replace("fetch=4", "fetch=1"), trace.replace("mask=c", "mask=f"),
                    trace.replace("#2 out1", "#1 out1"), trace.replace("gmem=", "missing="), trace.replace("inst=1", "inst=0"),
                    trace.replace(draws[0], draws[1]), trace.replace(draws[-1], ""), trace.replace("65536", "1")):
            if not check(bad, route=True, prim_order=True):
                raise AssertionError("accepted invalid primitive order")

    fan = ["ArcFetch[55] " + line for line in expected_lines(winding=True)]
    fan += [prefix + "metal-color: this process uses GMEM wherever eligible (no threshold or tuner)",
            prefix + "first command buffer: gmem=1 binning=1 min_draws=0"]
    for line in order_records(winding=True):
        for i in range(3):
            line = line.replace("#id", f"#{i+1}", 1)
        fan.append(prefix + line)
    trace = "\n".join(fan)
    for sample in (trace, trace + "\n--- kept lines (ArcFetch) ---\n" + trace):
        problem = check(sample, route=True, winding=True)
        if problem:
            raise AssertionError(problem)
    for bad in (trace.replace("65426", "65425", 1), trace.replace("bad=0,0,0", "bad=0,0,1", 1),
                trace.replace("load=2", "load=1", 1), trace.replace(fan[-1], fan[-1].replace("#3", "#4")),
                trace.replace("turned-cw", "plain-cw", 1), trace.replace(fan[5], ""), trace.replace(fan[-2], ""),
                trace + "\nArcFetch[55] FAIL done cases=7/8"):
        if not check(bad, route=True, winding=True):
            raise AssertionError("accepted invalid winding evidence")

    init = ["ArcFetch[55] " + line for line in expected_lines(winding_init=True)]
    init.extend(line for line in fan if line.startswith((prefix + "metal-color:", prefix + "first command buffer:")))
    for line in order_records(winding_init=True):
        for i in range(3):
            line = line.replace("#id", f"#{i+1}", 1)
        init.append(prefix + line)
    text = "\n".join(init)
    problem = check(text, route=True, winding_init=True)
    if problem:
        raise AssertionError(problem)
    for bad in (text.replace("load=1", "load=2", 1), text.replace(init[-1], init[-1].replace("#3", "#5")),
                text.replace("bad=0,0,0", "bad=1,0,0", 1), text.replace("init-04-clear-tag", "init-04-clear-zero"),
                text.replace("32/32", "31/32"), text + "\nArcFetch[55] wind-error i=0 slot=0"):
        if not check(bad, route=True, winding_init=True):
            raise AssertionError("accepted invalid initialisation evidence")

    u8 = [x.replace("begin winding-init", "begin winding-u8").replace("arc_wind_mrt", "arc_wind_u8")
          .replace("out0=256x256/115:RGBA16Float", "out0=256x256/70:RGBA8Unorm")
          .replace("out2=256x256/115:RGBA16Float", "out2=256x256/80:BGRA8Unorm") for x in init]
    sample = "\n".join(u8)
    problem = check(sample, route=True, winding_u8=True)
    if problem:
        raise AssertionError(problem)
    for bad in (text, sample.replace("70:RGBA8", "80:BGRA8", 1), sample.replace("80:BGRA8", "70:RGBA8", 1),
                sample.replace("arc_wind_u8", "arc_wind_mrt", 1), sample.replace("bad=0,0,0", "bad=0,0,2", 1)):
        if not check(bad, route=True, winding_u8=True):
            raise AssertionError("accepted incorrect UNORM fan evidence")

    good = ["ArcFetch[9] " + s for s in expected_lines()]
    keep = ["--- kept lines (test) ---"]
    vm = ("[  12.345678]: ArcFetch[9] triggered unnest of range 0x1000->0x2000 "
          "of DYLD shared region in VM map 0xabcd.")
    if check("\n".join(good[:2] + [vm] + good[2:])):
        raise AssertionError("kernel VM message confused with a result")
    for bad in (vm + " FAIL", vm.split("]: ")[1], vm.replace("0x1000", "not-an-address")):
        if not check("\n".join(good + [bad])):
            raise AssertionError("discarded an unexpected result")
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

    numeric = ["ArcFetch[9] " + s for s in expected_lines(layers=True)]
    flow = []
    for i, op in enumerate(("pack", "bgra", "bgra", "layers", "layers", "layers"), 1):
        e = min(i, 5)
        n = LAYERS[e-1][1]
        line = f"ArcturusEngine[ArcFetch 9]: metal-flow: {i} e{e} draw arc_vertex+arc_{op} writes=7 reads=7"
        for j, slot in enumerate((16, 64, 32) if i > 3 else (2, 8, 4)):
            fmt = "115:RGBA16Float/rgba"
            if i in (2, 3):
                fmt = "80:BGRA8Unorm/rgba"
            if i == 1 and j == 0:
                fmt = "90:RGB10A2Unorm/rgba"
            if j == 1:
                fmt = "105:RG32Float/rgb1"
            line += (f" #{10*e+j} out{j}={n}x{n}/{fmt} load={1 if i == 6 else 2} half={int(j != 1)} "
                     f"fb=1 mask={'c' if j == 1 else 'f'} blend=0 rgb=0:1,0 a=0:1,0 fetch={slot:x}")
        flow.append(line + " " + (("t0=#1/115", "t0=#10/90", "t0=#20/80")[i-1] if i <= 3 else
                                  "t0=#2/1 t1=#10/90 t2=#30/80 t3=#3/80"))
    run = numeric + flow
    for lines in (run, run + keep + run, run[6:] + keep + run[:10]):
        error = check("\n".join(lines), route=True, layers=True)
        if error:
            raise AssertionError(error)
    invalid = [good, extended, numeric, run+flow[:1]]
    invalid.extend(run[:i] + run[i+1:] for i in range(len(run)))
    for a, b in (("reads=7", "reads=3"), ("fetch=40", "fetch=20"), ("t0=#2/1", "t0=#2/10"),
                 ("t1=#10/90", "t1=#11/90"), ("t0=#20/80", "t0=#10/80"), ("load=1", "load=2"),
                 ("6 e5", "6 e4"), ("pixels=16900", "pixels=16901"), ("bad=0,0,0", "bad=0,0,1")):
        invalid.append([x.replace(a, b) for x in run])
    for lines in invalid:
        if not check("\n".join(lines), route=True, layers=True):
            raise AssertionError("accepted invalid layers evidence")
    if check("\n".join(numeric), layers=True) or not check("\n".join(numeric)):
        raise AssertionError("confused numeric modes")

    alpha = ["ArcFetch[9] " + s for s in expected_lines(alpha_view=True)]
    prefix = "ArcturusEngine[ArcFetch 9]: metal-flow: "
    plain = "blend=0 rgb=0:1,0 a=0:1,0 fetch=0"
    over = "blend=1 rgb=0:1,5 a=0:1,5 fetch=0"
    flow = [prefix + "1 e1 draw av_vertex+av_write writes=1 reads=0 #7 out0=129x67/10:R8Unorm/rgb1 "
            "load=2 half=0 fb=0 mask=8 " + plain]
    for i, source in enumerate(("11/1", "10/1", "7/10"), 2):
        outputs = "".join(f" #{j+1} out{j}=129x67/70:RGBA8Unorm/rgba load=2 half=0 fb=0 mask=f "
                          + (over if j == 2 else plain) for j in range(3))
        flow.append(prefix + f"{i} e{i} draw av_vertex+av_read writes=7 reads=0{outputs} t0=#{source} t1=#{source}")
    run = alpha + flow
    if check("\n".join(alpha), alpha_view=True) or not check("\n".join(alpha)):
        raise AssertionError("confused alpha-view with default")
    for lines in (run, run + keep + run, run[-5:] + keep + run[:-4]):
        error = check("\n".join(lines), route=True, alpha_view=True)
        if error:
            raise AssertionError(error)
    invalid = [good, numeric, alpha, run + flow, run + keep + ["ArcFetch[9] FAIL setup"]]
    invalid.extend(run[:i] + run[i+1:] for i in range(len(run)))
    for a, b in (("bad=0,0,0", "bad=0,1,0"), ("pixels=8643", "pixels=8642"), ("blend=1", "blend=0"),
                 ("t1=#11/1", "t1=#10/1"), ("#7/10", "#8/10"), ("#11/1", "#10/1"), ("mask=8", "mask=f")):
        invalid.append([x.replace(a, b) for x in run])
    for lines in invalid:
        if not check("\n".join(lines), route=True, alpha_view=True):
            raise AssertionError("accepted invalid alpha-view evidence")


    cov = ["ArcFetch[9] " + s for s in expected_lines(coverage=True)]
    cov += ["ArcturusEngine[ArcFetch 9]: " + s for s in coverage_route((11, 42, 33))]
    for lines in (cov, cov + keep + cov, cov[8:] + keep + cov[:10]):
        reason = check("\n".join(lines), route=True, coverage=True)
        if reason:
            raise AssertionError(reason)
    invalid = [cov+cov[-1:], cov+keep+["ArcFetch[9] FAIL timeout"], alpha]
    invalid.extend(cov[:i] + cov[i+1:] for i in range(len(cov)))
    for a, b in (("mask=c", "mask=4"), ("clear=0,0", "clear=1,0"), ("#11", "#42"), ("fetch=4", "fetch=2"),
                 ("store=0", "store=1"), ("e6 ", "e5 "), ("bad=0 stored=1", "bad=1 stored=1")):
        invalid.append([line.replace(a, b) for line in cov])
    for lines in invalid:
        if not check("\n".join(lines), route=True, coverage=True):
            raise AssertionError("accepted invalid mask or coverage evidence")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("log", nargs="?", type=Path)
    parser.add_argument("--self-test", action="store_true")
    parser.add_argument("--route", action="store_true", help="also require the recorded attachment masks and fetch slots")
    modes = parser.add_mutually_exclusive_group()
    modes.add_argument("--winding-u8", action="store_true", help="check RGBA8 and BGRA8 feedback with an RG32F control")
    modes.add_argument("--winding-init", action="store_true", help="check clear and load with zero and tagged inputs")
    modes.add_argument("--winding", action="store_true", help="check the eight indexed fan draws")
    modes.add_argument("--prim-order", action="store_true", help="check six single-draw primitive ordering trials")
    modes.add_argument("--coverage", action="store_true", help="RG32 mask, discard and colour multiplication")
    modes.add_argument("--alpha-view", action="store_true", help="R8 draw and A8 view against both direct formats")
    modes.add_argument("--layers", action="store_true", help="five separate packed texture and source-over trials")
    modes.add_argument("--switch", action="store_true", help="require four mask trials and ordered metal-flow evidence")
    args = parser.parse_args()
    if args.self_test:
        self_test()
        print("ArcFetch verifier self-test PASS")
    if not args.log:
        if args.self_test:
            raise SystemExit(0)
        parser.error("provide a loader log or --self-test")
    problem = check(args.log.read_text(encoding="utf-8", errors="replace"), args.route, args.switch, args.layers, args.alpha_view, args.coverage, args.prim_order, args.winding, args.winding_init, args.winding_u8)
    if problem:
        raise SystemExit(problem)
    summary = "twelve cases and mask transitions" if args.switch else "eight cases"
    if args.alpha_view:
        summary = "four alpha-view cases"
    if args.prim_order:
        summary = "six primitive-order cases"
    if args.winding_u8:
        summary = "32 UNORM winding cases"
    if args.winding_init:
        summary = "32 winding initialisation cases"
    if args.winding:
        summary = "eight winding cases"
    if args.coverage:
        summary = "five coverage cases"
    if args.layers:
        summary = "five layer cases"
    print(f"ArcFetch passed all {summary}" + (" and route checks" if args.route else ""))
