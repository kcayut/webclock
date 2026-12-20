"""Native geometry of the RLCD button and feedback strips."""
import json
from pathlib import Path
import re
import unittest

from PIL import Image, ImageFont

RLCD = Path(__file__).resolve().parents[1] / 'rlcd-clock'
SCREEN = (RLCD / 'screen.yaml').read_text()
LABELS = json.loads(next(line.split(': ', 1)[1] for line in (RLCD / 'clock.yaml').read_text().splitlines()
                         if line.startswith('  label_glyphs: ')))
FONTS = [ImageFont.truetype(str(RLCD / 'NotoSansCJKtc-Medium-subset.otf'), size) for size in (20, 14)]


class DisplayControlsTest(unittest.TestCase):
    def test_guided_button_glyphs(self):
        # Guided recording uses a larger native font if the label fits.
        # The fallback ticker path is covered by test_display_controls.
        source = SCREEN.split('auto draw_button_hints =', 1)[1].split('// The memo list', 1)[0]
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
                    top = 15 - sum(font.getmetrics()) // 2
                    self.assertGreater(top + y0, 4, text)  # Horizontal guide
                    self.assertLessEqual(top + y1, 29, text)  # Status starts at 29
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
        characters = set(''.join(''.join(group) for group in captions)) - {' '}
        with Image.open(RLCD / 'ticker-native.png') as atlas:
            self.assertEqual(atlas.width, 24 * 128)
            for char in characters:
                self.assertIn(char, tiles)
                row, column = divmod(tiles.index(char), 128)
                tile = atlas.crop((column * 24, row * 24, (column + 1) * 24, (row + 1) * 24))
                self.assertGreater(len(tile.getcolors()), 1, char)

    def test_memo_hints_and_feedback(self):
        # Pagination can only be decided after measuring visible memo rows.
        self.assertIn('if (show_button_hints && !(calendar_face && memo_list))', SCREEN)
        self.assertIn('if (show_button_hints) draw_button_hints(pages > 1)', SCREEN)
        self.assertIn('if (tap_left && can_tap_left)', SCREEN)
        feedback = SCREEN.split('if (center_hint || voice_response)', 1)[1].split('constexpr int voice_size', 1)[0]
        for status in ('Listening', '聆聽中', '聴取中', 'Upload failed', '上傳失敗', '送信失敗',
                       'Saved', '已儲存', '保存しました'):
            self.assertIn(status, feedback)
        for strip in (0, 24, 29, 38):
            top = strip + 4
            self.assertLess(top + 20, strip + 28)
            self.assertLessEqual(strip + 28 + 29, 95)
