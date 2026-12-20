"""Native geometry of the RLCD button and feedback strips."""
import json
from pathlib import Path
import re
import unittest

from PIL import Image, ImageFont

if __package__:
    from .rlcd_source import screen_source
else:
    from rlcd_source import screen_source

RLCD = Path(__file__).resolve().parents[1] / 'rlcd-clock'
SCREEN = screen_source()
LABELS = json.loads(next(line.split(': ', 1)[1] for line in (RLCD / 'clock.yaml').read_text().splitlines()
                         if line.startswith('  label_glyphs: ')))
FONTS = [ImageFont.truetype(str(RLCD / 'NotoSansCJKtc-Medium-subset.otf'), size) for size in (14,)]


class DisplayControlsTest(unittest.TestCase):
    def test_guided_button_glyphs(self):
        # Guided recording uses a larger native font if the label fits.
        # The fallback ticker path is covered by test_display_controls.
        source = SCREEN.split('auto draw_button_hints =', 1)[1].split('if (show_button_hints) draw_button_hints();', 1)[0]
        captions = re.findall(r'language\("([^"]*)", "([^"]*)", "([^"]*)"\)', source)
        self.assertGreater(len(captions), 30)
        # Muse and memo labels use the ticker atlas, not these native fonts.
        guided = {'Back', 'Start recording', 'End recording', 'Finish & send', 'Sending', 'Confirm'}
        self.assertLessEqual(guided, {item[0] for item in captions})
        for index, tap in enumerate(('Tap', '短按', '短押し')):
            for columns in captions:
                if columns[0] not in guided:
                    continue
                prefix = ('Hold', '長按', '長押し')[index] if columns[0] == 'Back' else tap
                text = prefix + '  ' + columns[index]
                self.assertFalse(set(text) - set(LABELS), text)
                for font in FONTS:
                    x0, y0, x1, y1 = font.getbbox(text)
                    if x1 - x0 > 176:
                        continue
                    top = 14 - sum(font.getmetrics()) // 2
                    self.assertGreater(top + y0, 4, text)  # Horizontal guide
                    self.assertLessEqual(top + y1, 24, text)  # Status starts at 24
                    for center in (100, 300):
                        self.assertGreaterEqual(center - (x1 - x0 + 1) // 2, 12)
                        self.assertLessEqual(center + (x1 - x0 + 1) // 2, 388)
                    break

    def test_ticker_hint_glyphs(self):
        # Read the same tile ranges as the C++ renderer and inspect the
        # supplied atlas. Both the 12px keys and 20px feedback use it.
        code = (RLCD.parent / 'views/ticker.h').read_text().split('ranges[][2] =')[1].split(';')[0]
        ranges = re.findall(r'\{(0x[0-9a-f]+),(0x[0-9a-f]+)\}', code)
        tiles = [chr(c) for low, high in ranges for c in range(int(low, 16), int(high, 16) + 1)]
        source = SCREEN.split('auto draw_button_hints =', 1)[1].split('constexpr int voice_size', 1)[0]
        captions = re.findall(r'language\("([^"]*)", "([^"]*)", "([^"]*)"\)', source)
        muse = SCREEN.split('if (muse.screen == Muse::Token)')[1].split('const auto &reply = muse.reply_view();')[0]
        captions += re.findall(r'language\("([^"]*)", "([^"]*)", "([^"]*)"\)', muse)
        names = (RLCD / 'muse_avatars.h').read_text().split('names[][3] =')[1].split(';')[0]
        choices = re.findall(r'\{"([^"]*)", "([^"]*)", "([^"]*)"\}', names)
        self.assertEqual(len(choices), 6)
        captions += choices
        diagnostics = (RLCD / 'muse_diagnostics.h').read_text()
        captions += re.findall(r'return \{"[^"]+", "([^"]+)", "([^"]+)", "([^"]+)"', diagnostics)
        characters = set(''.join(''.join(group) for group in captions)) - {' '}
        with Image.open(RLCD / 'ticker-native.png') as atlas:
            self.assertEqual(atlas.width, 24 * 128)
            for char in characters:
                self.assertIn(char, tiles)
                row, column = divmod(tiles.index(char), 128)
                tile = atlas.crop((column * 24, row * 24, (column + 1) * 24, (row + 1) * 24))
                self.assertGreater(len(tile.getcolors()), 1, char)

    def test_muse_sprite_sheets(self):
        # No empty frames or clipped cells, including the compact hint-strip poses.
        for name, columns, rows, heights in (
            ('muse-fish', 28, 20, (64,)),
            ('muse-friends', 25, 2, (160, 122, 94)),
        ):
            with Image.open(RLCD / f'{name}.png') as sheet:
                self.assertEqual(sheet.size, (88 * columns, sum(heights) * rows))
                for col in range(columns):
                    x, y = col * 88, 0
                    for height in heights * rows:
                        cell = sheet.crop((x, y, x + 88, y + height))
                        self.assertEqual(len(cell.getcolors()), 2, (name, x, y))
                        y += height

    def test_muse_pairing_steps(self):
        source = SCREEN.split('// Keep the next physical action')[1].split('const auto face = muse.face();')[0]
        widths = [int(n) for n in re.findall(r'\d+', (RLCD / 'ticker_metrics.h').read_text().split('widths[] = {')[1])]
        def measure(text, size):
            return sum((widths[ord(ch) - 32] * size + 23) // 24 if ' ' <= ch <= '~' else size for ch in text)

        for label in ('短按左鍵  配對手機', '短按左鍵  確認配對', '2  裝置 > 新增裝置'):
            self.assertIn(label, source)
        for line in source.splitlines():
            if 'language(' not in line:
                continue
            size = re.search(r'operator\(\)<(\d+)>', line)
            for text in re.findall(r'"([^"]+)"', line):
                self.assertLessEqual(measure(text, int(size[1]) if size else 22), 360 if size else 342, text)
        for hints in (0, 24, 28, 38, 52, 66):
            top = 80 + hints
            step = min(44, (272 - top) // 4)
            self.assertGreater(step, 24)
            self.assertLess(top + step + 4 + 38, top + 3 * step)
            self.assertLessEqual(top + 3 * step + 20, 272)
            self.assertGreaterEqual((276 - (hints + 29 + 46)) // 5 - 2, 23)

    def test_muse_connection_messages(self):
        source = SCREEN.split('const auto face = muse.face();')[1].split('} else if (muse.live_pending()')[0]
        widths = [int(n) for n in re.findall(r'\d+', (RLCD / 'ticker_metrics.h').read_text().split('widths[] = {')[1])]
        def measure(text, size):
            return sum((widths[ord(ch) - 32] * size + 23) // 24 if ' ' <= ch <= '~' else size for ch in text)

        self.assertNotIn('解除', source)
        self.assertNotIn('Remove', source)
        failures = re.findall(r'return \{"([^"]+)", "([^"]+)", "([^"]+)", "([^"]+)"',
                              (RLCD / 'muse_diagnostics.h').read_text())
        self.assertGreaterEqual(len(failures), 28)
        for event, *titles in failures:
            self.assertLessEqual(measure('4294967s  ' + event, 16), 376)
            for title in titles:
                self.assertLessEqual(measure(title, 22), 293, title)
        self.assertIn('MUSE_LOOKUP_REVOKED', source)
        self.assertIn('MUSE_LOOKUP_DENIED', source)
        for field, labels in re.findall(r'(title|detail|prompt) = language\(([^;]+)\);', source):
            size, limit = {'title': (22, 384 - 91), 'detail': (18, 384 - 91), 'prompt': (12, 88 - 3)}[field]
            for text in re.findall(r'"([^"]+)"', labels):
                self.assertLessEqual(measure(text, size), limit, text)
        for label, state in (('Return to clock', 'Clock hidden'), ('閒置回時鐘', '時鐘頁已隱藏'),
                             ('無操作で時計へ', '時計非表示')):
            self.assertLess(24 + measure(label, 23) + 10, 378 - measure(state, 18))

    def test_memo_hints_and_feedback(self):
        self.assertLess(SCREEN.index('list.measure('), SCREEN.index('frame.hide_left_tap ='))
        self.assertLess(SCREEN.index('frame.hide_left_tap ='), SCREEN.index('frame.layout(syncing)'))
        self.assertLess(SCREEN.index('list.measure('), SCREEN.index('tools.show_memo_pages('))
        self.assertLess(SCREEN.index('tools.show_memo_pages('), SCREEN.index('memo_scroll.begin('))
        self.assertEqual(SCREEN.count('draw_button_hints();'), 1)
        feedback = SCREEN.split('if (center_hint || voice_response)', 1)[1].split('constexpr int voice_size', 1)[0]
        for status in ('Listening', '聆聽中', '聴取中', 'Upload failed', '上傳失敗', '送信失敗',
                       'Saved', '已儲存', '保存しました'):
            self.assertIn(status, feedback)
        for strip in (0, 24, 29, 38):
            top = strip + 4
            self.assertLess(top + 20, strip + 28)
            self.assertLessEqual(strip + 28 + 29, 95)
