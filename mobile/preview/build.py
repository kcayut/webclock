"""Build the offline phone preview from the same assets as both native apps."""
import argparse
from base64 import b64encode
from html import escape
from pathlib import Path
import re

HERE = Path(__file__).resolve().parent
SHARED = HERE.parent / 'shared'


def embed(path):
    return b64encode(path.read_bytes()).decode('ascii')


def build():
    scripts = re.findall(r'<script src="([\w.-]+\.js)"', (SHARED / 'index.html').read_text())
    code = '\n'.join((SHARED / name).read_text() for name in scripts)
    for name in ['icon.png', 'server-download.png']:
        code = code.replace(name, 'data:image/png;base64,' + embed(SHARED / name))
    bridge = """
        window.WC = {postMessage: m => parent.dispatchMobile(JSON.parse(m))};
        if (parent.iosMode) window.webkit = {messageHandlers: {WC: window.WC}};
        document.documentElement.style.colorScheme = parent.colorMode;
        document.addEventListener('pointerdown', () => parent.unlock());
        document.addEventListener('keydown', () => parent.unlock());
        document.addEventListener('click', e => { if (e.target.closest('a')) e.preventDefault(); }, true);
        window.Date = parent.Date;
    """
    doc = ('<!doctype html><html lang="zh-Hant"><meta charset="utf-8">'
           '<meta name="viewport" content="width=device-width,initial-scale=1">'
           '<style>' + (SHARED / 'app.css').read_text() + '</style>'
           '<body><main id="app"></main><script>' + bridge + code + '</script></body></html>')
    sound = HERE.parent / 'android/src/main/res/raw/classic.wav'
    theme = sound.with_name('webclock.wav')
    return ((HERE / 'preview.html').read_text().replace('APPDOC', escape(doc))
            .replace('CLASSIC', embed(sound)).replace('THEME_WAV', embed(theme)))


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('output', type=Path, help='Destination HTML file')
    args = parser.parse_args()
    args.output.write_text(build(), encoding='utf-8')
