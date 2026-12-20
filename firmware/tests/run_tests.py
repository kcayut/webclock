"""Host checks; uses the server's public holiday data, never its private state."""
import argparse
import json
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT.parent))
from webclock.services import local_alarms
from webclock.services.holiday_service import HolidayService
from webclock.services.schedule_service import validate_schedule
from webclock.services.storage import revision

def check_alarm_exchange(binary):
    slots = local_alarms.empty_slots()
    with subprocess.Popen([str(binary), "--exchange"], stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                          text=True, encoding="utf-8") as clock:
        try:
            for turn in range(3):
                changes = json.loads(clock.stdout.readline())["changes"]
                local_alarms.validate_changes(changes)
                if turn == 1:
                    # While the clock was offline, edit the name in slot 0 and time in slot 1.
                    for i, update in enumerate(({"name": "平日"}, {"time": "08:00"})):
                        old = slots[i]["value"]
                        edit = dict(slot=i, rev=1, base=old, value={**old, **update})
                        local_alarms.apply_changes(slots, [edit], strict=True)
                local_alarms.apply_changes(slots, changes, strict=False)
                clock.stdin.write(json.dumps({"slots": slots}) + "\n")
                clock.stdin.flush()
            clock.stdin.close()
            if clock.wait(timeout=10):
                raise RuntimeError("Clock rejected the server response")
        finally:
            if clock.poll() is None:
                clock.kill()
    assert slots[0]["value"]["time"] == "07:15" and slots[0]["value"]["name"] == "平日"
    assert slots[1]["value"]["time"] == "08:00" and slots[2]["value"] is None
    print("Clock/server alarm round trip passed")


parser = argparse.ArgumentParser()
parser.add_argument("--arduinojson", type=Path, help="Directory containing ArduinoJson.h (7.4.3)")
parser.add_argument("--mbedtls-include", type=Path, help="Host mbedTLS 3.x directory containing mbedtls/gcm.h")
parser.add_argument("--mbedcrypto", type=Path, help="Host libmbedcrypto.a for BLE protocol tests")
args = parser.parse_args()
if bool(args.mbedtls_include) != bool(args.mbedcrypto):
    parser.error("Give both --mbedtls-include and --mbedcrypto for the BLE protocol tests")
include = args.arduinojson
if include is None:
    headers = [path for board in ("ee04-clock", "rlcd-clock")
               for path in (ROOT / board / ".esphome/build" / board).rglob("ArduinoJson.h")
               if (path.parent / "ArduinoJson.hpp").is_file()]
    if not headers:
        parser.error("Compile the ESPHome YAML once to fetch ArduinoJson, or pass --arduinojson PATH")
    include = headers[0].parent
compiler = shutil.which("clang++") or shutil.which("g++")
if not compiler:
    parser.error("Install a C++17 host compiler (clang++ or g++)")

schedules = [validate_schedule(dict(id="wake", name="起床", time="07:30", rule={"weekdays": [1, 2, 3, 4, 5]}, skip_holidays=True))]
holidays = HolidayService().export()
config = dict(schema_version=2, timezone="Asia/Taipei")
config.update(config_revision=revision(config), schedule_revision=revision(schedules), holiday_revision=revision(holidays))
bundle = dict(config=config, schedules=dict(revision=revision(schedules), schedules=schedules), holidays=dict(holidays, revision=revision(holidays)))
with tempfile.TemporaryDirectory(prefix="webclock-firmware-test-") as folder:
    temp = Path(folder)
    fixture = temp / "fixture.json"
    fixture.write_text(json.dumps(bundle, ensure_ascii=False), encoding="utf-8")
    tests = [(ROOT / "tests" / "test_alarm_core.cpp", "c++17"),
             (ROOT / "tests" / "test_sync_codec.cpp", "c++17"),
             (ROOT / "tests" / "test_desk_retention.cpp", "c++17"),
             (ROOT / "tests" / "test_clock.cpp", "c++20"),
             (ROOT / "tests" / "test_local_alarms.cpp", "c++20"),
             (ROOT / "tests" / "test_rlcd_panel.cpp", "c++20"),
             (ROOT / "rlcd-clock" / "test_alarm_wav.cpp", "c++20"),
             (ROOT / "rlcd-clock" / "test_clock_tools.cpp", "c++20"),
             (ROOT / "rlcd-clock" / "test_firmware_release.cpp", "c++20"),
             (ROOT / "rlcd-clock" / "test_wake_log.cpp", "c++20"),
             (ROOT / "rlcd-clock" / "test_voice_phrase.cpp", "c++20"),
             (ROOT / "rlcd-clock" / "test_voice_training.cpp", "c++20")]
    if args.mbedcrypto:
        tests.append((ROOT / "tests" / "test_alarm_ble_protocol.cpp", "c++20"))
    for source, standard in tests:
        extra = ["-I", str(args.mbedtls_include), str(args.mbedcrypto)] if source.stem == "test_alarm_ble_protocol" else []
        if source.stem == "test_rlcd_panel":
            extra = ["-I", str(ROOT / "tests" / "panel_stubs")]
        binary = temp / source.stem
        subprocess.run([compiler, f"-std={standard}", "-Wall", "-Wextra", "-Werror", "-fsanitize=address,undefined",
                        "-I", str(ROOT / "components" / "webclock"), "-I", str(include),
                        "-I", str(ROOT / "core"), "-I", str(ROOT / "views"), str(source), *extra, "-o", str(binary)], check=True)
        subprocess.run([str(binary), str(fixture)] if source.stem == "test_sync_codec" else [str(binary)], check=True)
        if source.stem == "test_local_alarms":
            check_alarm_exchange(binary)
        if source.stem == "test_alarm_ble_protocol":
            print("BLE enrollment and authenticated alarm protocol vectors passed")
print("PASS: alarm engine, schema-2 codec, desk retention, desk controls, local alarm sync, RLCD clock tools, firmware releases, wake log, personal phrases and manual training; physical hardware not tested")
