"""Assemble the board's actual draw fragments without loading secrets or the ESP toolchain."""
from functools import cache
from pathlib import Path
import re
import textwrap

BOARD = Path(__file__).resolve().parents[1] / 'rlcd-clock'


@cache
def screen_source():
    config = (BOARD / 'clock.yaml').read_text()
    pages = dict(re.findall(r'^  (rlcd_draw_\w+): !include (pages/\S+\.yaml)$', config, re.M))
    def expand(match):
        indent, name = match.groups()
        path = BOARD / pages.pop(name)
        marker, body = path.read_text().split('\n', 1)
        if marker != '|-':
            raise ValueError(f'Expected one draw function body in {path}')
        return textwrap.indent(textwrap.dedent(body.rstrip()), indent)
    result = re.sub(r'^( +)\$\{(rlcd_draw_\w+)\}$', expand, (BOARD / 'screen.yaml').read_text(), flags=re.M)
    if pages:
        raise ValueError(f'Unused renderer: {pages}')
    return result
