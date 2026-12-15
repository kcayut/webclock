"""Only the available application space may change during the USB migration."""
import csv
from pathlib import Path
import struct
import sys
import unittest
import zlib

FIRMWARE = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(FIRMWARE.parent / "tools"))
import rlcd_layout


class LayoutTest(unittest.TestCase):
    def test_persistent_data_and_slots(self):
        with (FIRMWARE / "rlcd-clock/partitions.csv").open() as f:
            self.assertEqual([(name, kind, subtype, int(base, 0), int(size, 0)) for
                              name, kind, subtype, base, size, _ in csv.reader(f, skipinitialspace=True)
                              if not name.startswith("#")], [
                ("nvs", "data", "nvs", 0x9000, 0x4000),
                ("otadata", "data", "ota", 0xD000, 0x2000),
                ("phy_init", "data", "phy", 0xF000, 0x1000),
                ("app0", "app", "ota_0", 0x10000, 0x600000),
                ("webclock", "data", "nvs", 0x610000, 0x80000),
                ("app1", "app", "ota_1", 0x690000, 0x600000),
            ])

    def test_only_confirmed_boot_records(self):
        data = bytearray(b"\xff" * 0x10000)
        with self.assertRaises(ValueError):
            rlcd_layout.active_slot(data)

        def put(offset, sequence, state=2):
            crc = zlib.crc32(struct.pack("<I", sequence), 0xFFFFFFFF)
            struct.pack_into("<I20xII", data, offset, sequence, state, crc)

        put(0xE000, 1)
        self.assertEqual(rlcd_layout.active_slot(data), 0)
        put(0xD000, 2)
        self.assertEqual(rlcd_layout.active_slot(data), 1)
        data[0xD01C] ^= 1
        with self.assertRaises(ValueError):
            rlcd_layout.active_slot(data)
        for state in (0, 1, 3, 4, 0xFFFFFFFF):
            put(0xD000, 2, state)
            with self.assertRaises(ValueError):
                rlcd_layout.active_slot(data)
