#!/usr/bin/env python3
"""Offline checks for the alioth camera wiring and RWCTAB02 power blocks.

No register access, firmware generation or target code. See alioth-camera.md.
"""
import argparse
from dataclasses import dataclass, field
from pathlib import Path
import struct
import subprocess
import sys


@dataclass(frozen=True)
class Sensor:
    slot: int                       # Android cell-index
    role: str
    chip: str
    cci: int
    master: int
    sda: int                        # SCL follows SDA
    reset: int
    mclk: int                       # GPIO 94 + index
    phy: int
    slave: int                      # 7-bit
    id_reg: int
    chip_id: int
    lanes: int
    analog: tuple                   # (rail, mV)
    digital: tuple
    custom: tuple = ()


# Port wiring from devices/redmi-k40/overlays/xnu/files/bsd/dev/hakios.camera.c
# in the 16.5 tree. Its driver index runs macro, wide, front, ultra.
SENSORS = (
    Sensor(0, "primary", "IMX582", 0, 0, 101, 93, 0, 1, 0x10, 0x16, 0x0582, 4,
           ("pm8008_l7", 2900), ("pm8008_l2", 1100), ("pm8008_l6", 1800)),
    Sensor(1, "front", "S5K3T2", 1, 1, 107, 109, 3, 4, 0x10, 0, 0x3142, 4,
           ("pm8008_l5", 2800), ("pm8008_l1", 1050)),
    Sensor(2, "ultra", "IMX355", 1, 0, 105, 78, 2, 2, 0x1a, 0x16, 0x0355, 4,
           ("pm8008_l3", 2700), ("ldoc3", 1200)),
    Sensor(3, "macro", "S5K5E9", 0, 1, 103, 92, 1, 0, 0x2d, 0, 0x559b, 2,
           ("pm8008_l4", 2800), ("ldoc2", 1200)),
)
VIO = ("ldoc5", 1800)
PANEL = "ldoc2"


def require(ok, message):
    if not ok:
        raise ValueError(message)


class Tree:
    """Only query the expected paths. Never print the contents of a private DT."""
    def __init__(self, path):
        self.path = str(path.resolve())

    def get(self, fmt, node, key):
        proc = subprocess.run(["fdtget", "-t", fmt, self.path, node, key],
                              stdout=subprocess.PIPE, stderr=subprocess.DEVNULL, check=False)
        require(proc.returncode == 0, f"missing {node} {key}")
        return proc.stdout.decode("ascii").split()

    def words(self, node, key):
        return tuple(map(int, self.get("u", node, key)))

    def expect(self, node, key, *values):
        got = self.words(node, key) if isinstance(values[0], int) else tuple(self.get("s", node, key))
        require(got == values, f"unexpected {node} {key}")

    def handle(self, node):
        words = self.words(node, "phandle")
        require(len(words) == 1 and 0 < words[0] < 0xffffffff, f"invalid phandle at {node}")
        return words[0]


def check_tree(dt):
    pins = "/soc/pinctrl@f000000"
    bus = "/soc/i2c@888000"
    pmic = bus + "/qcom,pm8008@9"
    dt.expect(bus, "reg", 0x888000, 0x4000)
    dt.expect(bus + "/qcom,pm8008@8", "reg", 8)
    dt.expect(pmic, "reg", 9)
    for source, group, mux, gpios in (
        (bus, "/qupv3_se16_i2c_pins/qupv3_se16_i2c_active", "qup16", ("gpio48", "gpio49")),
        (bus + "/qcom,pm8008@8", "/pm8008_active", "gpio", ("gpio77",)),
    ):
        require(dt.handle(pins + group) in dt.words(source, "pinctrl-0"), "PM8008 pin group")
        dt.expect(pins + group + "/mux", "pins", *gpios)
        dt.expect(pins + group + "/mux", "function", mux)
    reset = pins + "/pm8008_active/config"
    dt.expect(reset, "pins", "gpio77")
    dt.expect(reset, "drive-strength", 2)
    for key in ("output-high", "bias-pull-up"):
        require(dt.words(reset, key) == (), f"PM8008 reset {key}")
    ctl = dt.handle(pins)
    camcc = "/soc/qcom,camcc@ad00000"
    dt.expect(camcc, "reg", 0xad00000, 0x10000)
    clock = dt.handle(camcc)
    domain = dt.handle("/soc/qcom,gdsc@ad0c144")
    rails = {}

    def regulator(name, path):
        rails[name] = dt.handle(path)
        limits = tuple(dt.words(path, f"regulator-{bound}-microvolt") for bound in ("min", "max"))
        require(all(len(x) == 1 for x in limits), f"{name} regulator limits")
        require(0 < limits[0][0] <= limits[1][0], f"{name} invalid voltage limits")
        return limits[0][0], limits[1][0]

    limits = {}
    for i in range(1, 8):
        # In the fitted DT even L6 and L7 have an @4400 suffix. Check reg.
        address = 0x3f00 + 0x100 * i
        path = pmic + f"/qcom,pm8008-regulator/qcom,pm8008-l{i}@{min(address, 0x4400):x}"
        dt.expect(path, "reg", address)
        dt.expect(path, "regulator-name", f"pm8008_l{i}")
        name = f"pm8008_l{i}"
        limits[name] = regulator(name, path)
    for i in (2, 3, 5, 7):
        path = f"/soc/rsc@18200000/rpmh-regulator-ldoc{i}"
        dt.expect(path, "qcom,resource-name", f"ldoc{i}")
        name = f"ldoc{i}"
        limits[name] = regulator(name, path + f"/regulator-pm8150a-l{i}")
    require(len(set(rails.values())) == len(rails), "aliased regulator phandles")
    dt.expect("/soc/qcom,dsi-display-primary", "dvdd-supply", rails[PANEL])
    for s in SENSORS:
        address = 0xac4f000 + s.cci * 0x1000
        cci = f"/soc/qcom,cci@{address:x}"
        dt.expect(cci, "reg", address, 0x1000)
        dt.expect(cci, "cell-index", s.cci)
        require(dt.get("s", cci, "status") in (["ok"], ["okay"]), f"{s.chip} CCI disabled")
        start = 6 * s.master
        require(dt.words(cci, "gpios")[start:start + 6] == (ctl, s.sda, 0, ctl, s.sda + 1, 0),
                f"{s.chip} CCI pin mismatch")
        node = cci + f"/qcom,cam-sensor@{s.slot}"
        dt.expect(node, "compatible", "qcom,cam-sensor")
        require(dt.get("s", node, "status") in (["ok"], ["okay"]), f"{s.chip} disabled")
        dt.expect(node, "cell-index", s.slot)
        dt.expect(node, "cci-master", s.master)
        dt.expect(node, "csiphy-sd-index", s.phy)
        dt.expect(node, "gpios", ctl, 94 + s.mclk, 0, ctl, s.reset, 0)
        dt.expect(node, "gpio-reset", 1)
        dt.expect(node, "clocks", clock, 73 + 2 * s.mclk)
        dt.expect(node, "clock-rates", 19200000)
        supplies = {"cam_vana": s.analog, "cam_vdig": s.digital, "cam_vio": VIO, "cam_clk": ("", 0)}
        if s.custom:
            supplies["cam_v_custom1"] = s.custom
        names = dt.get("s", node, "regulator-names")
        require(sorted(names) == sorted(supplies), f"{s.chip} supplies")
        for name in names:
            rail, mv = supplies[name]
            if rail:
                low, high = limits[rail]
                require(low <= mv * 1000 <= high, f"{s.chip} {rail} voltage out of range")
            dt.expect(node, name + "-supply", rails[rail] if rail else domain)
        for bound in ("min", "max"):
            dt.expect(node, f"rgltr-{bound}-voltage", *(supplies[name][1] * 1000 for name in names))
        dt.expect(cci + f"/qcom,eeprom@{s.slot}", "cam_vio-supply", rails[VIO[0]])
        if s.slot in (0, 3):
            motor = cci + f"/qcom,actuator@{s.slot}"
            dt.expect(node, "actuator-src", dt.handle(motor))
            dt.expect(motor, "cam_vaf-supply", rails["ldoc7"])
            for bound in ("min", "max"):
                dt.expect(motor, f"rgltr-{bound}-voltage", 2856000)
            low, high = limits["ldoc7"]
            require(low <= 2856000 <= high, "VAF voltage out of range")


# 16.5 module power protocol. First hold reset low for 1 ms. Supply order
# and shutdown differ between parts. Wait times below are in milliseconds.
# A=VANA, D=VDIG, I=VIO, C=CUSTOM1, M=MCLK, R=reset.
def sequence(sensor):
    order, up_ms, down, down_ms = {
        "IMX582": ("ACDI", (0, 0, 0, 1, 1, 2), "RMIDCA", (2, 0, 0, 0, 0, 0)),
        "S5K3T2": ("AID", (0, 0, 0, 1, 2), "RDIAM", (1, 0, 0, 0, 1)),
        "IMX355": ("ADI", (0, 0, 1, 1, 10), "MRIDA", (1, 1, 0, 0, 0)),
        "S5K5E9": ("ADI", (1, 1, 1, 10, 18), "RIDAM", (1, 0, 0, 0, 1)),
    }[sensor.chip]
    codes = {"M": 0, "A": 1, "D": 2, "I": 3, "C": 6, "R": 8}
    require(len(order) + 2 == len(up_ms) and len(down) == len(down_ms), "incomplete delays")
    up = [(8, 0, 1000)]
    up.extend((codes[k], 19200 if k == "M" else 1, ms * 1000) for k, ms in zip(order + "MR", up_ms))
    return up, [(codes[k], 0, ms * 1000) for k, ms in zip(down, down_ms)]


def read_power(sensor, stream):
    """Read only the bounded prefix through pwrdn. This never validates mode writes."""
    def read(fmt):
        size = struct.calcsize(fmt)
        data = stream.read(size)
        require(len(data) == size, f"{sensor.chip} truncated power prefix")
        return struct.unpack(fmt, data)

    *header, count = read("<8s8I")
    lanes = 0x3210 if sensor.lanes == 4 else 0x10
    require(header == [b"RWCTAB02", 2 * sensor.slave, 2, 2, sensor.id_reg, sensor.chip_id, 0xffffffff, lanes],
            f"{sensor.chip} header or sensor mismatch")
    require(1 <= count <= 16, f"{sensor.chip} mode count")
    for _ in range(count):
        require(read("<12I")[4:6] == (sensor.lanes, 0), f"{sensor.chip} CSI lanes or PHY")
    for tag, expected in zip((b"pwrup", b"pwrdn"), sequence(sensor)):
        require(read("<8sI") == (tag.ljust(8, b"\0"), len(expected)), f"{sensor.chip} power block")
        for i, (kind, value, delay) in enumerate(expected):
            require(read("<HHII") == (kind, value, 0, delay), f"{sensor.chip} {tag.decode()} step {i}")


@dataclass
class Model:
    """Host only. Hold at most one sensor. Never release borrowed or display rails."""
    active: set = field(default_factory=set)
    owned: set = field(default_factory=set)
    sensor: Sensor = None
    camcc_reads: int = 0

    def probe(self, sensor, ahb, xo, busy=False, reject=None):
        require(self.sensor is None and not self.owned, "camera already in use")
        # A gated CAMCC read aborts, even during discovery. Both GCC CBCR
        # readbacks must be enabled and neither may report CLK_OFF.
        require(all(isinstance(v, int) and 0 <= v <= 0xffffffff and (v & 0x80000001) == 1
                    for v in (ahb, xo)), "CAMCC inaccessible")
        self.camcc_reads += 1
        require(not busy, "MCLK already in use")
        resources = {1: sensor.analog, 2: sensor.digital, 3: VIO, 6: sensor.custom}
        up, down = sequence(sensor)
        self.sensor = sensor
        try:
            for i, (kind, value, _) in enumerate(up):
                require(i != reject, f"power failure at step {i}")
                if kind in resources:
                    rail = resources[kind][0]
                    if rail not in self.active:
                        self.active.add(rail)
                        if rail != PANEL:
                            self.owned.add(rail)
                elif kind == 0:
                    require(value == 19200 and all(r[0] in self.active for r in resources.values() if r),
                            "incomplete rails before MCLK")
        finally:
            for kind, _, _ in down:
                if kind in resources and resources[kind][0] in self.owned:
                    rail = resources[kind][0]
                    self.active.remove(rail)
                    self.owned.remove(rail)
            self.sensor = None
            require(not self.owned, "power-down left a rail on")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--dtb", type=Path, required=True, help="local fitted Android DTB, requires fdtget")
    parser.add_argument("--tables", type=Path, required=True, help="local directory of converted camera-*.tab files")
    args = parser.parse_args()
    try:
        check_tree(Tree(args.dtb))
        for s in SENSORS:
            with (args.tables / f"camera-{s.chip.lower()}.tab").open("rb") as stream:
                read_power(s, stream)
            print(f"slot {s.slot} {s.role} {s.chip} CCI{s.cci}.{s.master} MCLK{s.mclk} PHY{s.phy} wiring and power OK")
    except (OSError, ValueError) as e:
        print(f"alioth camera preflight failed: {e}", file=sys.stderr)
        return 1
    print("Offline preflight only. No hardware queried or configured.")
    return 0


if __name__ == "__main__":
    sys.exit(main())
