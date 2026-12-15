"""Release signing tests use a disposable key, never the release key."""
import hashlib
from pathlib import Path
import sys
from tempfile import TemporaryDirectory
import unittest

from cryptography.exceptions import InvalidSignature
from cryptography.hazmat.primitives import hashes, serialization
from cryptography.hazmat.primitives.asymmetric import ec

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "tools"))
import build_rlcd_update as update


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
