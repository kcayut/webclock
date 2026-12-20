"""400 x 300 RLCD bounds for BLE enrollment, removal and server transfer."""
from pathlib import Path
import re
import unittest

from PIL import ImageFont

if __package__:
    from .rlcd_source import screen_source
else:
    from rlcd_source import screen_source

RLCD = Path(__file__).resolve().parents[1] / "rlcd-clock"
SCREEN = screen_source()
PORTAL = (RLCD.parent / "core/phone_portal.h").read_text()
METRICS = (RLCD / "ticker_metrics.h").read_text().split("ascii_widths[] = {")[1].split("}")[0]
ASCII = list(map(int, re.findall(r"\d+", METRICS)))
HINTS = (0, 24, 28, 29, 38, 52, 66)


def advance(text, size):
    return sum(((ASCII[ord(c) - 32] if ' ' <= c <= '~' else 24) * size + 23) // 24 for c in text)


def translations(source):
    return re.findall(r'(?:language\(|text\(lang, |pick\()"([^"]*)", "([^"]*)", "([^"]*)"\)', source)


class AlarmAccessTest(unittest.TestCase):
    def test_all_actions(self):
        review = SCREEN.split('portal.alarm_action() != Action::None')[1].split('const auto *status')[0]
        self.assertIn('std::max(0, header_y + 46 - 112)', review)
        self.assertIn('12, y + shift, ink', review)
        self.assertIn('fit_message<20>(value, 376)', review)
        rows = list(map(int, re.findall(r'line\((\d+),', review)))
        self.assertEqual(rows, [112, 150, 188, 112, 156, 112, 156, 231])
        labels = translations(review)
        self.assertEqual(len(labels), 9)
        for i, variants in enumerate(labels):
            for text in variants:
                if i == 1:
                    text += '  WA' + max('0123456789ABCDEF', key=lambda c: advance(c, 20)) * 6
                self.assertLessEqual(advance(text, 20), 376)
        for hints in HINTS:
            header = hints + 29
            shift = max(0, header + 46 - 112)
            for page in (rows[:3], rows[3:5], rows[5:7]):
                bottom = header + 41
                for y in page + rows[-1:]:
                    self.assertGreater(y + shift, bottom)
                    bottom = y + shift + 19
                self.assertLess(bottom, 300)

    def test_qr_and_result(self):
        panel = SCREEN.split('const bool revoke = service.local_alarms.paired()')[1].split('pairing_guide_hint();')[0]
        self.assertIn('actions ? 104 : 200', panel)
        self.assertIn('std::min(266 - top, actions ? 184 : 376)', panel)
        self.assertIn('fit_message<16>(text, 180), 208, y', panel)
        tips = list(map(int, re.findall(r'tip\((\d+),', panel)))
        self.assertEqual(len(tips), 4)
        self.assertTrue(all(a + 16 < b for a, b in zip(tips, tips[1:])))
        for variants in translations(panel)[:4]:
            for text in variants:
                self.assertLessEqual(advance(text, 16), 180)
        result = PORTAL.split('if (stage == BleResult) {')[1].split('if (ble_review())')[0]
        error = (RLCD.parent / "core/ui_language.h").read_text().split('case Text::AlarmNotSaved:')[1].splitlines()[0]
        states = translations(result + error)
        self.assertEqual(len(states), 3)
        face = ImageFont.truetype(str(RLCD / 'NotoSansCJKtc-Medium-subset.otf'), 20)
        for hints in HINTS:
            top = hints + 29 + 42
            for center, limit, edge in ((104, 184, 208), (200, 376, 388)):
                width = min(266 - top, limit)
                self.assertGreaterEqual(center - width / 2, 12)
                self.assertLessEqual(center + width / 2, edge)
                self.assertLessEqual(top + width, 266)
            self.assertGreaterEqual(tips[0], top - 42)
            self.assertLess(tips[-1] + 16, 266)
            for variants in states:
                for text in variants:
                    self.assertLessEqual(sum(round(face.getlength(c)) for c in text), 376)
                    _, y0, _, y1 = face.getbbox(text)
                    y = hints + 29 + 59 - sum(face.getmetrics()) // 2
                    self.assertGreater(y + y0, hints + 29 + 41)
                    self.assertLess(y + y1, 258)
