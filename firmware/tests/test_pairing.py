"""USB handshake and native group invitation against a disposable WebClock."""
from io import BytesIO
import json
from pathlib import Path
from tempfile import TemporaryDirectory
import unittest
from unittest.mock import Mock, patch
import sys
from urllib.parse import urlsplit

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]
sys.path[:0] = [str(ROOT), str(ROOT/'tests'), str(HERE.parent/'setup')]
import app as clock
import pair
import test_managed_display as managed
from scripts.local_tls import create


class PairingTest(unittest.TestCase):
    def test_local_usb_uses_existing_groups_and_waits_for_physical_confirmation(self):
        server = managed.ManagedDisplayTest()
        self.addCleanup(server.doCleanups)
        server.setUp()
        group = server.group("桌鐘")
        browser = clock.app.test_client()
        replies = {
            b"WCD1 DESK_PAIR?\n": [b"WCD1 DESK_PAIR_READY\n"],
            b"WCD1 PAIR_CONFIRM\n": [b"WCD1 PAIRED\n"],
        }
        requests = []

        class Port:
            def write(self, message):
                requests.append(message)
                self.pending = replies.get(message, [b"WCD1 PAIR_REVIEW\n", b"WCD1 PAIR_CONFIRM?\n"])

            def readline(self, limit):
                return self.pending.pop(0) if self.pending else b""

        class Opener:
            def open(self, request, timeout):
                self_url = urlsplit(request.full_url)
                res = browser.open(self_url.path, base_url="https://clock.local",
                                   method=request.get_method(), data=request.data, headers=request.headers)
                if res.status_code >= 400:
                    raise pair.HTTPError(request.full_url, res.status_code, "test", {}, BytesIO())
                return BytesIO(res.data)

        vendor = server.root / 'static/vendor'
        vendor.mkdir(parents=True)
        (vendor / 'qrcode.js').write_text('')
        create(server.root, 'clock.local', 443)
        profile = server.root / 'tls/local/pairing.json'
        with patch.object(pair, 'build_opener', return_value=Opener()), \
             patch('builtins.input', side_effect=['owner', '1']), \
             patch.object(pair, 'getpass', return_value='a-long-test-password'):
            pair.local_pairing(Port(), profile)
        sent = json.loads(requests[1][len(b"WCD1 PAIR "):])
        self.assertEqual(sent["group"], group["id"])
        self.assertEqual(sent["ca"], json.loads(profile.read_text())["ca"])
        self.assertEqual(requests[2], b"WCD1 PAIR_CONFIRM\n")

    def test_service_addresses_and_usb_ack(self):
        self.assertEqual(pair.server_url(" https://clock.example/proxy/ "), "https://clock.example/proxy")
        self.assertEqual(pair.server_url("http://192.168.2.1:8080"), "http://192.168.2.1:8080")
        for url in ("http://example.com", "http://8.8.8.8", "https://name@host", "https://host/?x", "ftp://host"):
            with self.assertRaises(ValueError):
                pair.server_url(url)

        class Port:
            def write(self, msg):
                self.sent = msg
            def readline(self, limit):
                return b"WCD1 READY 001122334455\n"
        port = Port()
        self.assertEqual(pair.command(port,b"WCD1 HELLO","READY"),"READY 001122334455")
        self.assertEqual(port.sent,b"WCD1 HELLO\n")

    def test_local_usb_accepts_a_server_pairing_code_without_choosing_a_group(self):
        with TemporaryDirectory() as tmp:
            root = Path(tmp)
            vendor = root / 'static/vendor'
            vendor.mkdir(parents=True)
            (vendor / 'qrcode.js').write_text('')
            create(root, 'clock.local', 443)
            profile = root / 'tls/local/pairing.json'
            port = Mock()
            with patch.object(pair, 'build_opener', side_effect=AssertionError('Unexpected admin request')), \
                    patch.object(pair, 'command') as command, patch.object(pair, 'wait_reply'):
                pair.local_pairing(port, profile, pairing_code='ab2345', report=lambda _: None)
            _, payload, outcome = command.call_args.args
            self.assertEqual(outcome, 'PAIR_REVIEW')
            self.assertEqual(json.loads(payload.removeprefix(b'WCD1 PAIR ')), dict(
                url='https://clock.local', group='', code='AB2345', ca=json.loads(profile.read_text())['ca']))
            port.write.assert_called_once_with(b'WCD1 PAIR_CONFIRM\n')

    def test_group_join_survives_lost_response_without_spending_second_seat(self):
        server=managed.ManagedDisplayTest()
        self.addCleanup(server.doCleanups)
        server.setUp()
        group=server.group("桌鐘")
        invite=server.service().create_invite(server.owner,group["id"],1)["code"]
        browser=clock.app.test_client(use_cookies=False)
        joins=[]
        def call(url,path,token="",body=None):
            headers={"X-WebClock-Client":"native-v1"}
            if token:
                headers["Authorization"]="Bearer "+token
            res=browser.open(path,base_url=url,headers=headers,method="GET" if body is None else "POST",json=body)
            self.assertLess(res.status_code,300,(res.status_code,res.json))
            if path.endswith("/join"):
                joins.append(1)
                raise TimeoutError("lost confirmation")
            return res.json
        with TemporaryDirectory() as tmp:
            path=Path(tmp)/"group.json"
            with self.assertRaises(TimeoutError):
                pair.group_token("https://localhost",server.owner,path,lambda:invite,call)
            self.assertEqual(path.stat().st_mode & 0o777,0o600)
            token=pair.group_token("https://localhost",server.owner,path,lambda:self.fail("second invitation"),call)
            self.assertTrue(token)
            self.assertEqual(len(joins),1)
            with self.assertRaises(ValueError):
                pair.group_token("https://localhost","other-owner",path,lambda:"",call)
            self.assertFalse(path.exists())

    def test_pending_bearer_reuses_existing_attempt_after_wrong_code(self):
        server = managed.ManagedDisplayTest()
        self.addCleanup(server.doCleanups)
        server.setUp()
        group = server.group("重試")
        invite = server.service().create_invite(server.owner, group["id"], 1)["code"]
        browser = clock.app.test_client(use_cookies=False)
        attempts = []
        def call(url, path, token="", body=None):
            headers = {"X-WebClock-Client": "native-v1"}
            if token:
                headers["Authorization"] = "Bearer " + token
            res = browser.open(path, base_url=url, headers=headers, json=body,
                               method="POST" if body is not None else "GET")
            if res.status_code >= 400:
                raise pair.HTTPError(url, res.status_code, "test", {}, BytesIO())
            if path.endswith("/prepare"):
                attempts.append(res.json["attempt_id"])
            return res.json
        with TemporaryDirectory() as tmp:
            path = Path(tmp) / "group.json"
            with self.assertRaises(pair.HTTPError) as failure:
                pair.group_token("https://localhost", server.owner, path, lambda: "000000", call)
            failure.exception.close()
            self.assertTrue(pair.group_token("https://localhost", server.owner, path, lambda: invite, call))
            self.assertEqual(len(attempts), 2)
            self.assertEqual(attempts[0], attempts[1])


if __name__ == "__main__":
    unittest.main()
