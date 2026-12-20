"""Check the 400x300 RLCD alarm screens against the shipped fonts at native size."""
import json
from pathlib import Path
import unittest

from PIL import ImageFont


if __package__:
    from .rlcd_source import screen_source
else:
    from rlcd_source import screen_source

ROOT = Path(__file__).resolve().parents[1]
RLCD = ROOT / 'rlcd-clock'
LABELS = json.loads(next(line.split(': ', 1)[1] for line in (RLCD / 'clock.yaml').read_text().splitlines()
                         if line.startswith('  label_glyphs: ')))


class AlarmScreenTest(unittest.TestCase):
    def test_history_notice(self):
        face = ImageFont.truetype(str(RLCD / 'NotoSansCJKtc-Medium-subset.otf'), 14)
        screen = screen_source()
        self.assertLess(screen.index('} else if (write_failed)'), screen.index('} else if (show_alarm)'))
        for text in ('Alarm skipped (log failed)', '鬧鐘未響 (紀錄失敗)', 'アラーム停止 (記録失敗)',
                     'Alarm log failed', '響鈴紀錄失敗', 'アラーム記録失敗'):
            self.assertIn(text, screen)
            self.assertFalse(set(text) - set(LABELS))
            x, y, right, bottom = face.getbbox(text)
            self.assertLessEqual(right - x, 376)
            self.assertLessEqual(bottom - y, 22)
            for center in (214, 252, 258):
                self.assertTrue(0 <= center - 11 and center + 11 < 300)

    def test_alarm_settings_and_timer_header(self):
        screen = screen_source()
        self.assertRegex(screen, r'tools\.page, true,\s+side\.c_str\(\)')
        labels = screen + (ROOT / 'core/ui_language.h').read_text() + (RLCD / 'alarm_menu.h').read_text()
        self.assertIn('timers.title(target, lang)', screen)
        fonts = {size: ImageFont.truetype(str(RLCD / 'NotoSansCJKtc-Medium-subset.otf'), size)
                 for size in (14, 20, 24, 30)}

        def width(text, size):
            self.assertFalse(set(text) - set(LABELS))
            # The panel advances each glyph individually without kerning.
            return sum(round(fonts[size].getlength(ch)) for ch in text)

        for title, names in (('プリセット編集', ('タイマー', 'ラーメン', 'オーブン')),
                             ('Edit presets', ('Timer', 'Laundry', 'Noodles')),
                             ('編輯常用時間', ('倒數', '泡麵', '烤箱'))):
            start = 43 + width(title, 24) + 17
            for name in names:
                side = f'3  {name}  2/2'
                size = 20 if start + width(side, 20) <= 388 else 14
                self.assertLessEqual(start + width(side, size), 388, side)
        for extra in (0, 24, 28, 38, 52, 66):
            top = 29 + extra + 45
            height = min(52, (258 - top) // 4) - 2
            self.assertLessEqual(top + 4 * (height + 2), 258)
            for name, state in (('+ 新增鬧鐘', '8/8'), ('+ Add alarm', '8/8'), ('+ アラーム追加', '8/8'),
                                ('取消所有貪睡', '23:59'), ('Cancel all snoozes', '23:59'),
                                ('全スヌーズ解除', '23:59'), ('アラーム時刻を設定', '読取専用'),
                                ('從手機匯入鈴聲', ''), ('Import from phone', ''), ('スマホから取込', ''),
                                ('預設鈴聲', 'alarm.wav'), ('Default sound', 'alarm.wav'), ('既定音', 'alarm.wav')):
                self.assertIn(name, labels)
                available = 344 - (12 + width(state, 20) if state else 0)
                self.assertTrue(any(width(name, size) <= available and
                                    fonts[size].getbbox(name)[3] - fonts[size].getbbox(name)[1] <= height - 2
                                    for size in (30, 24, 20)), (name, extra))
                if state:
                    self.assertLessEqual(fonts[20].getbbox(state)[3] - fonts[20].getbbox(state)[1], height - 2)

    def test_delete_confirmation(self):
        screen = screen_source()
        fonts = {size: ImageFont.truetype(str(RLCD / 'NotoSansCJKtc-Medium-subset.otf'), size)
                 for size in (14, 20, 24, 30)}
        def width(text, size):
            self.assertFalse(set(text) - set(LABELS))
            return sum(round(fonts[size].getlength(ch)) for ch in text)
        for title, cancel, delete, warning in (
                ('Delete alarm', 'Cancel', 'Confirm delete', 'Cannot be undone'),
                ('刪除鬧鐘', '取消', '確定刪除', '刪除後無法復原'),
                ('アラーム削除', 'キャンセル', '削除する', '元に戻せません')):
            for text in (title, cancel, delete, warning):
                self.assertIn(text, screen)
            self.assertLessEqual(43 + width(title, 30) + 17 + width('8  23:59', 14), 388)
            self.assertLessEqual(width(warning, 20), 376)
            for hints in (0, 24, 28, 38, 52, 66):
                top = 29 + hints + 45
                step = (258 - top) // 4
                self.assertGreaterEqual(step, 24)
                for label in (cancel, delete, title):
                    self.assertTrue(any(width(label, size) <= 344 and
                                        fonts[size].getbbox(label)[3] - fonts[size].getbbox(label)[1] <= step - 4
                                        for size in (30, 24, 20)))
                self.assertLess(top + step * 3, 258)

    def test_alarm_list_columns(self):
        screen = screen_source()
        self.assertIn('if (height >= 32) render.operator()<30>(id(label))', screen)
        self.assertIn('else render.operator()<24>(id(compact_label))', screen)
        fonts = {size: ImageFont.truetype(str(RLCD / 'NotoSansCJKtc-Medium-subset.otf'), size)
                 for size in (20, 24, 30)}

        def width(text, size):
            self.assertFalse(set(text) - set(LABELS))
            return sum(round(fonts[size].getlength(ch)) for ch in text)

        for hints in (0, 24, 28, 38, 52, 66):
            height = (258 - (29 + hints + 45)) // 4 - 2
            size = 30 if height >= 32 else 24
            for add, states, period in (
                    ('+ Add alarm', ('On', 'Off', 'Read only'), '11:59 PM'),
                    ('+ 新增鬧鐘', ('已啟用', '已停用', '唯讀'), '下午 11:59'),
                    ('+ アラーム追加', ('有効', '無効', '読取専用'), '午後 11:59')):
                self.assertLessEqual(width(add, size) + 12 + width('8/8', 20), 344)
                self.assertLessEqual(size, height - 2)
                for state in states:
                    for time in ('23:59', period):
                        remaining = 344 - width(state, 20) - width(time, size) - 24
                        # Reserve the slot number, one CJK character and ellipsis.
                        self.assertGreaterEqual(remaining, size * 3 + 4, (state, time, size))

    def test_native_rows(self):
        screen = screen_source()
        self.assertIn('draw_option(158, 52, label.c_str()', screen)
        self.assertIn('timer_alarm ? 201 : 193', screen)
        for title, prefix, suffix, question, stop, confirm in (
                ('Alarm ringing', 'Snooze ', ' min', 'Stop this alarm?', 'Stop alarm', 'Confirm stop'),
                ('鬧鐘響鈴', '貪睡 ', ' 分鐘', '停止這次響鈴？', '停止響鈴', '確認停止'),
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
