"""Native-size bounds for the RLCD Wi-Fi and power controls."""
import json
from pathlib import Path
import re
import unittest

from PIL import ImageFont

if __package__:
    from .rlcd_source import screen_source
else:
    from rlcd_source import screen_source

RLCD = Path(__file__).resolve().parents[1] / 'rlcd-clock'
SCREEN = screen_source()
GLYPHS = json.loads(next(line.split(': ', 1)[1] for line in (RLCD / 'clock.yaml').read_text().splitlines()
                        if line.startswith('  label_glyphs: ')))


class PowerScreenTest(unittest.TestCase):
    def test_clock_uses_full_frames(self):
        config = (RLCD / 'clock.yaml').read_text()
        display = config.split('  - platform: rlcd_panel', 1)[1].split('\n\n', 1)[0]
        self.assertIn('    partial_updates: false', display.splitlines())

    def test_native_bounds(self):
        panel = SCREEN.split('if (tools.screen == Tools::Wifi) {')[1].split('    return;')[0]
        self.assertIn('header("Wi-Fi", Menu::Settings, true, status)', panel)
        self.assertIn('Rows grid(settings_top, 298, Tools::WifiRowCount, 54)', panel)
        panel += SCREEN.split('if (tools.screen == Tools::SystemSettings) {')[1].split('    return;')[0]
        self.assertIn('page_layout.settings(Tools::SystemRowCount).step', panel)
        self.assertIn('step - 3', panel)
        strings = re.findall(r'language\("([^"]*)", "([^"]*)", "([^"]*)"\)', panel)
        self.assertEqual(len(strings), 15)
        font = ImageFont.truetype(str(RLCD / 'NotoSansCJKtc-Medium-subset.otf'), 20)
        title = font.font_variant(size=24)

        def width(face, text):
            self.assertFalse(set(text) - set(GLYPHS))
            return sum(round(face.getlength(c)) for c in text)

        for labels in zip(*strings):
            for status in labels[:5]:
                self.assertLessEqual(43 + width(title, 'Wi-Fi') + 17 + width(font, status), 388)
                _, top, _, bottom = font.getbbox(status)
                origin = 21 - sum(font.getmetrics()) // 2
                self.assertGreaterEqual(origin + top, 0)
                self.assertLess(origin + bottom, 41)
            for hints in (0, 24, 28, 29, 38, 52, 66):
                first = 29 + hints + 44
                step = min((298 - first) // 4, 54)
                height = step - 3
                # All localized states of disconnect, reconnect, setup, power and sync.
                states = [('',), ('',), ('',), labels[12:14],
                          tuple(str(n) + labels[14] for n in (30, 45, 60, 120, 180))]
                for row, names in enumerate((labels[5:7], labels[7:9], labels[9:10], labels[10:11], labels[11:12])):
                    y = first + (row if row < 3 else row - 3) * step
                    self.assertLess(y + height, 300)
                    for name in names:
                        _, top, _, bottom = font.getbbox(name)
                        self.assertLessEqual(bottom - top, height - 2)
                        for state in states[row]:
                            self.assertLessEqual(width(font, name) + (width(font, state) + 12 if state else 0), 344)
                            if state:
                                _, top, _, bottom = font.getbbox(state)
                                line = sum(font.getmetrics())
                                origin = height // 2 - (2 if height < line else 0) - line // 2
                                self.assertGreaterEqual(origin + top, 1)
                                self.assertLessEqual(origin + bottom, height - 1)
