# /// script
# requires-python = ">=3.10"
# dependencies = ["pyserial>=3.5,<4"]
# ///
"""Write a Muse Gadget SDK token while the RLCD's token screen is open."""

import argparse
from getpass import getpass
import re
from time import monotonic

import serial


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("port", help="RLCD USB serial device")
    args = parser.parse_args()
    token = getpass("Muse SDK token: ").strip()
    if not re.fullmatch(r"mgst_[A-Za-z0-9_-]{42}[AEIMQUYcgkosw048]", token):
        parser.exit(2, "SDK token 格式錯誤。\n")
    try:
        with serial.Serial(args.port, 115200, timeout=0.25, write_timeout=2) as port:
            port.reset_input_buffer()
            port.write(f"\n>sdk_token={token}\n".encode("ascii"))
            deadline = monotonic() + 6
            while monotonic() < deadline:
                reply = port.read_until(size=256).strip()
                if reply == b"@sdk_token ok":
                    print("SDK token 已儲存，桌鐘將重新啟動。")
                    return
                if reply == b"@sdk_token error":
                    parser.exit(1, "桌鐘無法儲存 SDK token。\n")
    except (OSError, serial.SerialException) as exc:
        parser.exit(1, f"USB 傳輸失敗：{exc}\n")
    parser.exit(1, "桌鐘未回應。請確認 USB 埠，並保持 Muse 的 USB 設定畫面開啟。\n")


if __name__ == "__main__":
    main()
