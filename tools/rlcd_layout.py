"""Offline preflight for the RLCD 4 to 6 MiB per-slot USB migration. Never writes flash."""
import argparse
import hashlib
from pathlib import Path
import struct
import zlib


LOADER = "03f90b60145aa4f48694ef8340a18b6d7a98e1bd336a7156c7838007b936a512"
PREVIOUS = "8506268e6a9a10c418aa675b4d6ce7dce42a1342b9669fc602f08fd6d9f3331a"
LAYOUT = "e64bb809bb5fb5e01e70257f7585d0d3bbeaa1faa6439bd518cb3b818d9d5b67"


def active_slot(data):
    valid = []
    for offset in (0xD000, 0xE000):
        record = data[offset:offset + 32]
        if record == b"\xff" * 32:
            continue
        sequence, state, crc = struct.unpack("<I20xII", record)
        if (sequence in (0, 0xFFFFFFFF) or state != 2
                or zlib.crc32(record[:4], 0xFFFFFFFF) != crc):
            raise ValueError("Expected only confirmed or empty OTA records")
        valid.append(sequence)
    if not valid:
        raise ValueError("No confirmed application in the backup")
    return (max(valid) - 1) % 2


def check(flash, table):
    if len(flash) != 0x1000000 or flash[0x8C00:0x9000] != b"\xff" * 1024:
        raise ValueError("Expected the complete 16 MiB image with a standard partition sector")
    for name, data, expected in (("bootloader", flash[:0x5180], LOADER),
                                 ("old layout", flash[0x8000:0x8C00], PREVIOUS),
                                 ("new layout", table, LAYOUT)):
        if hashlib.sha256(data).hexdigest() != expected:
            raise ValueError(f"Unexpected {name}. Do not change the partition table")
    slot = active_slot(flash)
    offset = (0x10000, 0x690000)[slot]
    if flash[offset] != 0xE9 or flash[offset + 12:offset + 14] != b"\x09\x00":
        raise ValueError("Expected a bootable ESP32-S3 slot")
    return slot


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("backup", type=Path)
    parser.add_argument("table", type=Path)
    args = parser.parse_args()
    slot = check(args.backup.read_bytes(), args.table.read_bytes())
    print(f"Confirmed app{slot}. Update only the partition table at 0x8000.")
