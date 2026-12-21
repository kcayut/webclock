"""On-device OTA lifecycle and signing checks. No hardware or release key."""
import hashlib
from pathlib import Path
import re
import shutil
import subprocess
import sys
from tempfile import TemporaryDirectory
import unittest

from cryptography.exceptions import InvalidSignature
from cryptography.hazmat.primitives import hashes, serialization
from cryptography.hazmat.primitives.asymmetric import ec

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "tools"))
import build_rlcd_update as update


class ControllerTest(unittest.TestCase):
    def test_all_persistent_globals_are_flushed(self):
        root = Path(__file__).resolve().parents[1]
        board = (root / 'rlcd-clock/clock.yaml').read_text()
        durable = set()
        for config in (board, (root / 'core/desk.yaml').read_text()):
            # Both inline and block entries, without resolving !secret or !include.
            block = config.split('\nglobals:\n')[1].split('\n\n')[0]
            for item in re.split(r'^  - ', block, flags=re.M):
                if re.search(r'restore_value:\s*(yes|true)', item):
                    durable.add(re.search(r'\bid:\s*(\w+)', item)[1])
        self.assertTrue({'time_tools', 'tool_prefs', 'display_options', 'muse_avatar', 'muse_mode',
                         'daily_alarm', 'wake_mode', 'face_prefs', 'wifi_enabled'} <= durable)
        args = board.split('flush_settings(esphome::global_preferences,')[1].split(');')[0]
        self.assertCountEqual(re.findall(r'\w+', args), durable)

    def test_update_lifecycle(self):
        root = Path(__file__).resolve().parents[1]
        board = root / 'rlcd-clock'
        source = (board / 'firmware_update.h').read_text()
        # Compile the real lifecycle with simulated platform entry points.
        # Manifest, signature, stream and image checks are separate from this test.
        controller = source[source.index('class Updater :'):source.index('  State download_() {')]
        controller += """
          State download_() {
            if (target_) return State::Verified;
            candidate_.version = "1.10.0";
            return State::Available;
          }
        };
        """
        with TemporaryDirectory() as tmp:
            folder = Path(tmp)
            (folder / 'controller.inc').write_text(controller)
            muse = (root / 'components/rlcd_muse/idf/transport.c').read_text()
            begin = muse.index('static bool settings_match(')
            (folder / 'muse_settings.inc').write_text(muse[begin:muse.index('static esp_err_t save_credentials(', begin)])
            includes = [folder, board, root / 'core', root / 'views', root / 'components/webclock']
            binary = folder / 'controller'
            subprocess.run([shutil.which('clang++') or 'g++', '-std=c++20', '-fsanitize=address,undefined',
                            *(f'-I{path}' for path in includes), Path(__file__).with_name('rlcd_update_probe.cpp'),
                            '-o', binary], check=True)
            subprocess.run([binary], check=True)


class SigningTest(unittest.TestCase):
    def test_manifest_and_tampering(self):
        key = ec.generate_private_key(ec.SECP256R1())
        image = b"\xe9" + bytes(65535)
        manifest = update.sign("1.10.1", image, key)
        line, encoded, end = manifest.split(b"\n")
        self.assertEqual(end, b"")
        self.assertEqual(line, b"WebClock-RLCD-S3-4.2-v1 1.10.1 65536 " + hashlib.sha256(image).hexdigest().encode())
        verify = key.public_key().verify
        signature = bytes.fromhex(encoded.decode())
        algorithm = ec.ECDSA(hashes.SHA256())
        verify(signature, line + b"\n", algorithm)
        for field in line.split():
            with self.assertRaises(InvalidSignature):
                verify(signature, line.replace(field, b"wrong") + b"\n", algorithm)
        for version in ("1.0", "v1.0.0", "1.01.0", "2.0.0-rc", "3.1000.2", "1.2.3\n"):
            with self.assertRaises(ValueError):
                update.sign(version, image, key)

    def test_wrong_or_exposed_key_cannot_sign(self):
        key = ec.generate_private_key(ec.SECP256R1())
        header = b'R"KEY(' + key.public_key().public_bytes(
            serialization.Encoding.PEM, serialization.PublicFormat.SubjectPublicKeyInfo) + b')KEY"'
        with TemporaryDirectory() as temp:
            path = Path(temp, "test.pem")
            path.write_bytes(key.private_bytes(serialization.Encoding.PEM, serialization.PrivateFormat.PKCS8,
                                               serialization.NoEncryption()))
            path.chmod(0o600)
            self.assertEqual(update.signing_key(path, header).public_key(), key.public_key())
            with self.assertRaises(ValueError):
                update.signing_key(path, b"unrelated key")
            link = Path(temp, "alias")
            link.symlink_to(path)
            with self.assertRaises(ValueError):
                update.signing_key(link, header)
            path.chmod(0o644)
            with self.assertRaises(ValueError):
                update.signing_key(path, header)
