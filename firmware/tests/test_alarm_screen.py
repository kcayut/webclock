"""Check the 400x300 RLCD alarm screens against the shipped fonts at native size."""
import json
from pathlib import Path
import unittest

from PIL import ImageFont


ROOT = Path(__file__).resolve().parents[1]
RLCD = ROOT / 'rlcd-clock'
LABELS = json.loads(next(line.split(': ', 1)[1] for line in (RLCD / 'clock.yaml').read_text().splitlines()
                         if line.startswith('  label_glyphs: ')))


class AlarmScreenTest(unittest.TestCase):
    def test_history_notice(self):
        face = ImageFont.truetype(str(RLCD / 'NotoSansCJKtc-Medium-subset.otf'), 14)
        screen = (RLCD / 'screen.yaml').read_text()
        self.assertIn('if (!write_failed && show_alarm', screen)
        for text in ('Alarm skipped (log failed)', '鬧鐘未響 (紀錄失敗)', 'アラーム停止 (記録失敗)',
                     'Alarm log failed', '響鈴紀錄失敗', 'アラーム記録失敗'):
            self.assertIn(text, screen)
            self.assertFalse(set(text) - set(LABELS))
            x, y, right, bottom = face.getbbox(text)
            self.assertLessEqual(right - x, 376)
            self.assertLessEqual(bottom - y, 22)
            for center in (214, 252, 258):
                self.assertTrue(0 <= center - 11 and center + 11 < 300)

    def test_native_rows(self):
        screen = (RLCD / 'screen.yaml').read_text()
        self.assertIn('draw_option(158, 52, label.c_str()', screen)
        self.assertIn('timer_alarm ? 201 : 193', screen)
        for title, prefix, suffix, question, stop, confirm in (
                ('Alarm ringing', 'Snooze ', ' min', 'Stop this alarm?', 'Stop alarm', 'Confirm stop'),
                ('鬧鐘響鈴', '再睡 ', ' 分鐘', '停止這次響鈴？', '停止響鈴', '確認停止'),
                ('アラーム鳴動中', '', ' 分後に再開', '今回のアラームを止めますか？', 'アラーム停止', '停止する')):
            def bounds(text, width, height=52):
                self.assertFalse(set(text) - set(LABELS))
                for size in (30, 24, 20):
                    font = ImageFont.truetype(str(RLCD / 'NotoSansCJKtc-Medium-subset.otf'), size)
                    left, top, right, bottom = font.getbbox(text)
                    if right - left <= width and bottom - top <= height:
                        return top, bottom
                self.fail(text)

            for hints in (False, True):
                for voice in (False, True):  # Includes long feedback, errors and listening.
                    for minutes in (5, 10, 15):
                        inset = 29 + 38 * hints + 28 * voice
                        self.assertLess(inset + 41, 158)
                        top, bottom = bounds(prefix + str(minutes) + suffix, 344)
                        self.assertLessEqual(bottom - top, 50)
                        self.assertTrue(158 + 52 < 244 - 11 < 244 + 11 < 300)
                    inset = 29 + 24 * hints + 28 * voice
                    def y(n):
                        return n + inset * (276 - n) // 235
                    top, bottom = bounds(title, 376)
                    self.assertLessEqual(bottom - top, 41)
                    top, bottom = bounds(question, 372)
                    self.assertGreater(y(53) + top, inset + 41)
                    self.assertLess(y(53) + bottom, y(132))
                    for value, start, height in ((stop, 193, 48), (confirm, 132, 52)):
                        top, bottom = bounds(value, 344, y(start + height) - y(start) - 2)
                        self.assertLessEqual(bottom - top, y(start + height) - y(start) - 2)
                    face = ImageFont.truetype(str(ROOT / 'views/fonts/Barlow-Bold.ttf'), 112 if hints or voice else 140)
                    left, top, right, bottom = face.getbbox('88:88')
                    origin = y(117) - sum(face.getmetrics()) // 2
                    self.assertLessEqual(right - left, 400)
                    self.assertGreater(origin + top, inset + 41)
                    self.assertLess(origin + bottom, y(193))
                    self.assertLess(y(241), 277 - 11)
                    self.assertLess(277 + 11, 300)
