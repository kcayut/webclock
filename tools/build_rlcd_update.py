"""Build and sign the two RLCD assets from committed, device-independent sources."""
import argparse
import hashlib
import io
import os
from pathlib import Path
import re
import stat
import subprocess
import sys
import tarfile
import tempfile

from cryptography.hazmat.primitives import hashes, serialization
from cryptography.hazmat.primitives.asymmetric import ec

from rlcd_layout import LAYOUT, LOADER

ROOT = Path(__file__).resolve().parents[1]
BOARD = Path("firmware/rlcd-clock")
SOURCES = ("VERSION", "static/sounds/webclock.wav", "firmware/core", "firmware/views", "firmware/components", str(BOARD))
KEY = Path.home() / ".config/webclock/rlcd-release-p256.pem"
MANIFEST = "webclock-rlcd-v1.txt"
BINARY = "webclock-rlcd.bin"
FORMAT = b"WebClock-RLCD-S3-4.2-v1 "


def sources(destination):
    data = subprocess.check_output(["git", "archive", "HEAD", "--", *SOURCES], cwd=ROOT)
    with tarfile.open(fileobj=io.BytesIO(data)) as archive:
        for entry in archive:
            path = Path(entry.name)
            if (not (entry.isreg() or entry.isdir()) or path.name == "secrets.yaml"
                    or ".esphome" in path.parts or path.suffix in (".pem", ".key")):
                raise ValueError("Unexpected file in firmware sources")
        archive.extractall(destination, filter="data")
    return (destination / "VERSION").read_text().strip()


def compile_public(root):
    board = root / BOARD
    # A unique sentinel makes accidental inclusion of native OTA credentials detectable.
    sentinel = os.urandom(24).hex()
    with (board / "secrets.yaml").open("x") as f:
        f.write('webclock_url: ""\nwebclock_token: ""\ndevice_name: "WebClock Desk"\n'
                'webclock_control_token: ""\nwebclock_display_token: ""\n'
                f'ota_password: "{sentinel}"\n')
    subprocess.run([sys.executable, "-m", "esphome", "compile", "github.yaml"], cwd=board, check=True)
    project = board / ".esphome/build/rlcd-clock"
    flags = (project / "src/esphome/core/defines.h").read_text()
    if ("#define USE_OTA_ROLLBACK" not in flags or any("#define " + name in flags for name in
            ("USE_OTA_PASSWORD", "USE_OTA_VERSION", "USE_WIFI_AP", "USE_WEB_SERVER",
             "USE_WEBCLOCK_STATIC_PROFILE", "USE_SAFE_MODE_BOOT_IS_GOOD_ON_SHUTDOWN"))):
        raise ValueError("Public image must use signed downloads and strict boot confirmation")
    for folder in ("build", "build/bootloader"):
        config = (project / folder / "config/sdkconfig.h").read_text()
        if "#define CONFIG_BOOTLOADER_APP_ROLLBACK_ENABLE 1" not in config:
            raise ValueError("Rollback missing from build")
    for name, expected in (("bootloader/bootloader.bin", LOADER), ("partition_table/partition-table.bin", LAYOUT)):
        if hashlib.sha256((project / "build" / name).read_bytes()).hexdigest() != expected:
            raise ValueError("Review bootloader compatibility and partition layout before signing")
    image = (project / "build/firmware.ota.bin").read_bytes()
    if (not 65536 <= len(image) <= 0x600000 or image[0] != 0xE9 or image[12:14] != b"\x09\x00"
            or image[80:112].split(b"\0")[0] != b"rlcd-clock" or sentinel.encode() in image
            or FORMAT not in image):
        raise ValueError("Unexpected or private firmware")
    return image


def signing_key(path, header):
    info = path.lstat()
    if not stat.S_ISREG(info.st_mode) or info.st_uid != os.getuid() or info.st_mode & 0o077:
        raise ValueError("Use a private owner-only signing key outside the checkout")
    if path.resolve().is_relative_to(ROOT):
        raise ValueError("Do not store signing keys in the checkout")
    key = serialization.load_pem_private_key(path.read_bytes(), password=None)
    if not isinstance(key, ec.EllipticCurvePrivateKey) or not isinstance(key.curve, ec.SECP256R1):
        raise ValueError("Expected a P-256 signing key")
    pem = key.public_key().public_bytes(serialization.Encoding.PEM, serialization.PublicFormat.SubjectPublicKeyInfo)
    if b'R"KEY(' + pem + b')KEY"' not in header:
        raise ValueError("Signing key does not match the device verification key")
    return key


def sign(version, image, key):
    if not re.fullmatch(r"(?:0|[1-9][0-9]{0,2})(?:\.(?:0|[1-9][0-9]{0,2})){2}", version):
        raise ValueError("Expected a stable x.y.z version")
    line = FORMAT + f"{version} {len(image)} {hashlib.sha256(image).hexdigest()}\n".encode()
    algorithm = ec.ECDSA(hashes.SHA256())
    signature = key.sign(line, algorithm)
    key.public_key().verify(signature, line, algorithm)
    return line + signature.hex().encode() + b"\n"


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--key", type=Path, default=KEY)
    parser.add_argument("--output", type=Path, required=True, help="New directory for the two GitHub release assets")
    args = parser.parse_args()
    with tempfile.TemporaryDirectory(prefix="rlcd-release-") as name:
        staging = Path(name)
        version = sources(staging)
        image = compile_public(staging)
        key = signing_key(args.key, (staging / BOARD / "release_key.h").read_bytes())
        manifest = sign(version, image, key)
    args.output.mkdir(mode=0o700)
    (args.output / BINARY).write_bytes(image)
    (args.output / MANIFEST).write_bytes(manifest)
    print(f"Prepared {BINARY} and {MANIFEST} for v{version}. Nothing uploaded.")


if __name__ == "__main__":
    main()
