"""Offline alioth camera tests. No device tree or vendor files needed."""
from io import BytesIO
import struct
import unittest

from alioth_camera import Model, PANEL, SENSORS, VIO, read_power, sequence


def prefix(sensor):
    # Synthetic, one empty mode. No register table.
    lanes = 0x10 if sensor.slot == 3 else 0x3210
    data = struct.pack("<8s8I", b"RWCTAB02", sensor.slave << 1, 2, 2, sensor.id_reg,
                       sensor.chip_id, 0xffffffff, lanes, 1)
    data += struct.pack("<16xI28x", sensor.lanes)
    for name, steps in zip((b"pwrup", b"pwrdn"), sequence(sensor)):
        data += struct.pack("<8sI", name, len(steps))
        for kind, value, delay in steps:
            data += struct.pack("<HHII", kind, value, 0, delay)
    return data


class AliothCameraTest(unittest.TestCase):
    def test_slots(self):
        self.assertEqual([(s.slot, s.chip, s.mclk, s.phy, s.reset) for s in SENSORS],
                         [(0, "IMX582", 0, 1, 93), (1, "S5K3T2", 3, 4, 109),
                          (2, "IMX355", 2, 2, 78), (3, "S5K5E9", 1, 0, 92)])
        self.assertEqual([s.digital[0] for s in SENSORS if s.digital[0] == PANEL], ["ldoc2"])
        self.assertEqual([s.slot for s in SENSORS if s.custom], [0])

    def test_reject_wrong_module_and_corrupt_power(self):
        for s in SENSORS:
            data = prefix(s)
            f = BytesIO(data + b"unread")
            read_power(s, f)
            self.assertEqual(f.read(), b"unread")
            with self.assertRaises(ValueError):
                read_power(SENSORS[(s.slot + 1) % 4], BytesIO(data))
            for i in range(len(data)):
                with self.assertRaises(ValueError):
                    read_power(s, BytesIO(data[:i]))
                if 40 <= i < 88 and not 56 <= i < 64:
                    continue  # only the lane count and PHY of each mode are in scope
                with self.assertRaises(ValueError):
                    read_power(s, BytesIO(data[:i] + bytes([data[i] ^ 1]) + data[i + 1:]))

    def test_protocol(self):
        expected = [(5000, 2000), (4000, 2000), (13000, 2000), (32000, 2000)]
        for s, (up_us, down_us) in zip(SENSORS, expected):
            up, down = sequence(s)
            self.assertEqual(sum(step[2] for step in up), up_us)
            self.assertEqual(sum(step[2] for step in down), down_us)
            self.assertEqual(up[0], (8, 0, 1000))
            self.assertEqual(up[-2][:2], (0, 19200))
            self.assertEqual(up[-1][:2], (8, 1))
            self.assertEqual(sorted(k for k, _, _ in up[1:]), sorted(k for k, _, _ in down))
            self.assertEqual(down[0][0], 0 if s.role == "ultra" else 8)

    def test_camcc_guard_and_exclusive_owner(self):
        model = Model()
        for off in (0, 2, 0x80000001, 0xffffffff, None):
            for clocks in ((1, off), (off, 1)):
                with self.assertRaisesRegex(ValueError, "inaccessible"):
                    model.probe(SENSORS[0], *clocks)
        self.assertEqual(model.camcc_reads, 0)
        with self.assertRaisesRegex(ValueError, "MCLK"):
            model.probe(SENSORS[0], 1, 1, busy=True)
        self.assertEqual(model.camcc_reads, 1)
        model.sensor = SENSORS[2]
        with self.assertRaisesRegex(ValueError, "in use"):
            model.probe(SENSORS[0], 1, 1)
        self.assertEqual(model.camcc_reads, 1)
        self.assertFalse(model.active)

    def test_release_only_camera_votes(self):
        for s in SENSORS:
            up, _ = sequence(s)
            for existing in (set(), {PANEL, VIO[0], s.analog[0], "ldoc7"}):
                for i in range(len(up) + 1):
                    model = Model(set(existing))
                    if i < len(up):
                        with self.assertRaisesRegex(ValueError, "power failure"):
                            model.probe(s, 1, 1, reject=i)
                    else:
                        model.probe(s, 1, 1)
                    sticky = s.slot == 3 and i > 2  # macro VDIG vote already acknowledged
                    self.assertEqual(model.active, existing | ({PANEL} if sticky else set()))
                    self.assertFalse(model.owned)
                    self.assertIsNone(model.sensor)
                    model.probe(SENSORS[0], 1, 1)
                    self.assertEqual(model.active, existing | ({PANEL} if sticky else set()))


if __name__ == "__main__":
    unittest.main()
