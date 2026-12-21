"""Raster checks for the actual RLCD content regions. Run in the firmware venv."""
import json
import os
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest

from PIL import Image

if __package__:
    from .rlcd_source import BOARD, screen_source
else:
    from rlcd_source import BOARD, screen_source

ROOT = BOARD.parent
HINTS = (0, 24, 28, 29, 38, 52, 66)


def fragments(folder):
    """Extract only complete draw blocks, keeping the board's literals and coordinates."""
    source = screen_source()

    def block(start, stop):
        left = source.index(start)
        return source[left:source.index(stop, left)]

    local = (BOARD / 'local_settings.h').read_text()
    sections = {
        'local_labels': ('namespace rlcd_settings {\nusing rlcd_tools::localized;\n' +
                         local[local.index('enum Wake :'):local.index('// Power saving')] +
                         local[local.index('inline const char *wake_label'):local.index('inline const char *phrase_name')] +
                         local[local.index('inline const char *chime_label'):local.index('\n}', local.index('inline const char *chime_label')) + 2] +
                         '\n}'),
        'settings': (block('auto status_bar_title =', 'const char *wake_name =') +
                     block('auto voice_settings_title =', 'using Update =') +
                     block('auto tool_header =', 'using Timers =') +
                     'auto settings_frame = [&] {\n' +
                     block('const char *history_title =', 'auto line =') +
                     block('const char *training_title =', 'const char *guided_title') +
                     'if (tools.screen == Tools::VoiceSettings) header(voice_settings_title(), Menu::Settings);\n' +
                     block('if (tools.screen == Tools::VoiceSettings) {', 'if (tools.screen == Tools::VoiceMode) {') +
                     block('if (tools.screen == Tools::StatusBar)', 'if (tools.screen == Tools::Pairing)') +
                     block('if (tools.screen == Tools::Wifi) {', 'if (tools.voice_screen() ||') +
                     block('if (menu.page == Menu::Settings &&', 'if (menu.active()) {')
                     .replace('${webclock_version}', '999.999.999') + '};\n'),
        'hint': block('auto hint =', '// The two guides'),
        'common': (block('auto body_y =', 'const int battery =') +
                   block('auto status_width =', 'int status_start =') +
                   block('auto header =', 'auto option =')),
        'alarms': (block('const auto list_title =', 'auto entry =') +
                   'const char *note = nullptr;\n' +
                   block('if (tools.screen == Tools::AlarmDelete)', '} else {\n      const auto &row = rows[selected];') +
                   '}\n' + block('if (tools.alarm_changed)', 'return;')),
        'update': (block('auto centered_line =', 'auto body_text =') +
                   block('if (tools.screen == Tools::Firmware) {', 'if (tools.screen == Tools::About) {')
                   .replace('${webclock_version}', '1.9.8')),
        'calendar': block('const char *empty = memo_view', 'it.filled_rectangle(0, top + 1, sidebar'),
        'muse': (block('auto right_label =', 'if (muse.screen == Muse::Token)') +
                 block('const auto face = muse.face();', 'page_dots();')),
    }
    for name, code in sections.items():
        (folder / f'{name}.inc').write_text(code)


def resources(folder):
    import freetype
    from esphome.components.font import glyph_to_glyphinfo, pt_to_px

    config = (BOARD / 'clock.yaml').read_text().splitlines()
    for name, size in [('label', 30), ('compact_label', 24), ('compact_title', 20),
                       ('portal_url', 14), ('calendar_label', 14)]:
        calendar = name == 'calendar_label'
        key = 'calendar_glyphs' if calendar else 'label_glyphs'
        chars = json.loads(next(line.split(': ', 1)[1] for line in config if line.startswith(f'  {key}: ')))
        font = freetype.Face(str(BOARD / ('calendar-font.otf' if calendar else 'NotoSansCJKtc-Medium-subset.otf')))
        font.set_pixel_sizes(size, 0)
        with (folder / name).open('wb') as output:
            output.write(f'{pt_to_px(font.size.height)}\n'.encode())
            for char in chars:
                g = glyph_to_glyphinfo(char, font, size, 1)
                output.write(f'{g.glyph} {g.advance} {g.offset_x} {g.offset_y} {g.width} {g.height}\n'.encode())
                output.write(bytes(g.bitmap_data))
    for name, file in [('ticker', 'ticker-native'), ('fish', 'muse-fish'), ('friends', 'muse-friends')]:
        with Image.open(BOARD / f'{file}.png') as atlas:
            assert atlas.mode == '1' and not atlas.width % 8
            (folder / f'{name}.pbm').write_bytes(f'P4\n{atlas.width} {atlas.height}\n'.encode() + atlas.tobytes())


class NativeFrames(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        tmp = tempfile.TemporaryDirectory()
        cls.addClassCleanup(tmp.cleanup)
        folder = cls.folder = Path(tmp.name)
        fragments(folder)
        headers = [path.parent for path in (BOARD / '.esphome/build').rglob('ArduinoJson.h')
                   if path.with_suffix('.hpp').is_file()]
        if not headers:
            raise RuntimeError('Compile rlcd-clock/clock.yaml once to fetch ArduinoJson')
        source = Path(__file__).with_name('rlcd_frame_probe.cpp')
        includes = [folder, BOARD, ROOT / 'components/webclock', ROOT / 'core', ROOT / 'views', headers[0]]
        subprocess.run([shutil.which('clang++') or 'g++', '-std=c++20', '-fsanitize=address,undefined',
                        *(f'-I{path}' for path in includes), source, '-o', folder / 'render'], check=True)
        resources(folder)
        subprocess.run([folder / 'render'], cwd=folder, check=True)
        if preview := os.environ.get('WEBCLOCK_RLCD_PREVIEWS'):
            dest = Path(preview)
            dest.mkdir(exist_ok=True, parents=True)
            for frame in folder.glob('[012]-*.pbm'):
                with Image.open(frame) as image:
                    image.save(dest / (frame.stem + '.png'))

    def check_frames(self, check, *names):
        for name in names:
            for lang in range(3):
                for h in HINTS:
                    with self.subTest(page=name, language=lang, hints=h):
                        with Image.open(self.folder / f'{lang}-{h}-{name}.pbm') as im:
                            self.assertEqual(im.size, (400, 300))
                            self.assertEqual(im.mode, '1')
                            self.image = im
                            self.text(10, h, 98, h + 29)
                            if h:
                                self.text(0, 0, 400, h)
                            self.clear(0, h + 28, 400, h + 29)
                            check(name, h)

    def text(self, *box):
        self.assertEqual(self.image.crop(box).getextrema(), (0, 255), box)

    def clear(self, *box):
        self.assertEqual(self.image.crop(box).getextrema(), (255, 255), box)

    def test_settings(self):
        rows = {'settings': (5, 283), 'display': (2, 298), 'system': (4, 298),
                'connections': (4, 248), 'server': (3, 298), 'wifi': (3, 298), 'voice': (5, 298), 'status': (4, 298)}
        def check(name, h):
            count, bottom = rows[name]
            if name == 'status':
                for i in range(4):
                    def y(v):
                        return v + (h + 29) * min(235, max(0, 276 - v)) // 235
                    first, last = y(44 + i * 53), y(92 + i * 53)
                    self.text(25, first + 1, 370, last - 1)
                    self.clear(12, last, 388, last + 1)
                return
            top = h + 73
            step = (bottom - top) // count
            if name in ('display', 'server', 'wifi'):
                step = min(step, 54)
            self.text(43, h + 29, 388, h + 70)
            for row in range(count):
                y = top + row * step
                self.text(23, y + 1, 376, y + step - 3)
                self.clear(12, y + step - 2, 388, y + step)
                self.clear(0, y, 12, y + step)
                self.clear(388, y, 400, y + step)
        self.check_frames(check, *rows)

    def test_update(self):
        self.check_frames(self.check_update, 'checking', 'available', 'timing', 'confirm', 'transfer', 'alarm',
                          'snooze', 'setup', 'power', 'memory', 'save', 'invalid', 'verified')

    def check_update(self, page, h):
        self.text(43, h + 29, 388, h + 70)
        top = h + 74
        details = page in ('available', 'timing', 'confirm')
        step = min(40, (252 - top) // (4 if details else 3))
        count = 4 if details else 3 if page in ('transfer', 'invalid') else 2
        for i in range(count):
            y = top + i * step
            self.text(12, y + 1, 388, y + step - 1)
            self.clear(0, y + step - 1, 400, y + step)
        self.clear(0, 252, 400, 256)
        self.text(12, 256, 388, 278)
        self.clear(0, 278, 400, 300)

    def test_alarms(self):
        self.check_frames(self.check_alarms, 'empty', 'list', 'changed', 'delete', 'save-failure')

    def check_alarms(self, page, h):
        top = h + 74
        step = (258 - top) // 4
        self.text(43, h + 29, 388, top - 4)
        self.clear(0, top - 3, 400, top)
        count = {'empty': 2, 'list': 4, 'changed': 4}.get(page, 3)
        for i in range(count):
            y = top + i * step
            self.text(25, y + 1, 375, y + step - 3)
            self.clear(0, y + step - 2, 400, y + step)
            if page in ('empty', 'list', 'changed'):
                self.text(26, y + 1, 103, y + step - 3)
                self.text(322, y + 1, 373, y + step - 3)
        if page in ('changed', 'delete', 'save-failure'):
            self.text(12, 258, 388, 300)
        self.clear(0, 299, 400, 300)

    def test_memos(self):
        self.check_frames(self.check_memos, 'memos', 'no-memos')

    def check_memos(self, page, h):
        if page == 'no-memos':
            self.text(120, 125, 280, 175)
            return
        top = h + 29
        step = min(32, (272 - top) // 7)
        for i in range(7):
            y = top + i * step
            self.text(9, y + 1, 60, y + step)
            self.text(115, y + 1, 389, y + step)
            self.clear(0, y + step - 1, 400, y + step)
        self.text(150, 272, 250, 300)
        self.clear(389, top + 1, 400, 300)

    def test_muse(self):
        self.check_frames(self.check_muse, 'reply', 'scroll', 'muse-error')

    def check_muse(self, page, h):
        top = h + 80
        self.text(1, top, 89, 240)
        self.clear(89, top, 91, 274)
        self.text(3, 246, 88, 260)
        self.clear(0, 274, 400, 300)
        if page != 'muse-error':
            self.text(91, top, 378, 274)
            if page == 'reply':
                for y in range(top, 274 - 21, 30):
                    self.text(91, y, 378, y + 22)
                    self.clear(91, y + 22, 378, y + 30)
            self.clear(378, top, 385, 274)
            self.text(385, top, 390, 274)
        else:
            for offset, size in [(14, 22), (53, 18), (84, 16)]:
                y = top + offset
                self.text(91, y, 384, y + size)
                self.clear(91, y + size, 400, y + size + 2)
