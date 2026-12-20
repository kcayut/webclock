"""Exercise the firmware's Muse activity gate and page transition with a silent call."""
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
BOARD = ROOT / 'rlcd-clock'


class MuseIdleTest(unittest.TestCase):
    def test_idle_return(self):
        # Use the same methods and loop branch as the board. Stub only the SDK,
        # hardware activity flags, preferences and time source.
        muse = (BOARD / 'muse.h').read_text()
        config = (BOARD / 'clock.yaml').read_text()
        self.assertEqual(config.count('idle_return.elapsed('), 1)
        methods = muse[muse.index('bool talking() const'):muse.index('const char *caption(int line)')]
        active = muse[muse.index('static bool is_call_active('):muse.index('struct Chunk {')]
        transition = config[config.index('if (muse.idle_return.elapsed('):config.index('const bool muse_page_open =')]
        source = r"""
#include "buttons.h"
#include "muse_ui.h"
#include "muse_transport.h"
#include <cassert>

using deskclock::Menu;
muse_status_t status = MUSE_READY;
muse_call_t current = MUSE_CALL_IDLE;
muse_status_t muse_status() { return status; }
muse_call_t muse_call_state() { return current; }
struct SilentMuse {
  enum { Home, Token } screen = Home;
  bool pressed_{}, talking_{}, playing_{};
  uint32_t reply_until_{};
  bool reply_queued() const { return false; }
  bool live_pending() const { return false; }
  rlcd_muse::IdleReturn idle_return;
  @METHODS@
  @ACTIVE@
};
#define id(name) name
int main() {
  for (auto state : {MUSE_CALL_STARTING, MUSE_CALL_CONNECTING, MUSE_CALL_LIVE}) {
    for (auto muse_idle_minutes : rlcd_muse::IdleReturn::choices) {
      SilentMuse muse;
      Menu menu;
      menu.page = Menu::Muse;
      bool dirty = false, muse_available = true;
      rlcd_buttons::hints_visible = true;
      auto tick = [&](uint32_t now) {
        auto millis = [=] { return now; };
        @TRANSITION@
      };
      const uint32_t limit = (muse_idle_minutes ? muse_idle_minutes : 60) * 60000u;
      current = MUSE_CALL_IDLE;
      tick(0);
      current = state;
      tick(limit + 1);
      assert(menu.page == Menu::Muse && !dirty);
      current = MUSE_CALL_ENDED;
      tick(2 * limit);
      assert(menu.page == Menu::Muse && rlcd_buttons::hints_visible);
      tick(2 * limit + 1);
      assert(menu.page == (muse_idle_minutes ? Menu::Clock : Menu::Muse));
      assert(dirty == bool(muse_idle_minutes) && rlcd_buttons::hints_visible == !dirty);

      menu.page = Menu::Muse;
      menu.set_page_visible(Menu::Clock, false);
      dirty = false;
      tick(4 * limit);
      assert(menu.page == Menu::Muse && !dirty);
    }
  }
}
""".replace('@METHODS@', methods).replace('@ACTIVE@', active).replace('@TRANSITION@', transition)
        with tempfile.TemporaryDirectory() as temp:
            binary = Path(temp) / 'idle'
            includes = [BOARD, ROOT / 'core', ROOT / 'views', ROOT / 'components/rlcd_muse']
            subprocess.run([shutil.which('clang++') or 'g++', '-std=c++20', '-Wall', '-Wextra', '-Werror',
                            *(f'-I{path}' for path in includes), '-x', 'c++', '-', '-o', binary],
                           input=source, text=True, check=True)
            subprocess.run([binary], check=True)
