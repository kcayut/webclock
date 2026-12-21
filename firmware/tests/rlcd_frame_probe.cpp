// Run the board's drawing fragments with synthetic data and ESPHome's 1-bit glyphs.
// No secrets, network, real clock, or device drivers are used.
#include "display_controls.h"
#include "firmware_release.h"
#include "calendar.h"
#include "alarm_menu.h"
#include "muse_avatars.h"
#include "muse_diagnostics.h"
#include <cassert>
#include <fstream>
#include <iostream>
#include <map>

using deskclock::Language;
using deskclock::Menu;
using deskclock::Text;
using rlcd_tools::Tools;
using rlcd_display::Rows;
using rlcd_muse::ReplyView;
namespace webclock = esphome::webclock;
constexpr bool ink = true, paper = false;

struct Bitmap {
  int width, height;
  std::vector<unsigned char> bits;
  explicit Bitmap(const char *path) {
    std::ifstream in(path, std::ios::binary);
    std::string tag;
    in >> tag >> width >> height;
    assert(tag == "P4" && width % 8 == 0);
    in.get();
    bits.resize(width * height / 8);
    assert(in.read(reinterpret_cast<char *>(bits.data()), bits.size()));
  }
  struct Pixel { bool value; bool is_on() const { return value; } };
  Pixel get_pixel(int x, int y) const {
    assert(x >= 0 && x < width && y >= 0 && y < height);
    return {bool(bits[(y * width + x) / 8] & (0x80 >> (x % 8)))};
  }
};

namespace esphome::font {
struct Font {
  struct Glyph {
    int advance, offset_x, offset_y, width, height;
    std::vector<unsigned char> data;
  };
  std::map<uint32_t, Glyph> glyphs;
  int height;
  explicit Font(const char *path) {
    std::ifstream in(path, std::ios::binary);
    in >> height;
    for (unsigned code; in >> code;) {
      auto &g = glyphs[code];
      in >> g.advance >> g.offset_x >> g.offset_y >> g.width >> g.height;
      in.get();
      g.data.resize((g.width * g.height + 7) / 8);
      assert(in.read(reinterpret_cast<char *>(g.data.data()), g.data.size()));
    }
    assert(!glyphs.empty());
  }
  int get_height() const { return height; }
  const Glyph *find_glyph(uint32_t code) const {
    auto it = glyphs.find(code);
    return it == glyphs.end() ? nullptr : &it->second;
  }
};
}
using esphome::font::Font;
enum class TextAlign { TOP_LEFT, CENTER_LEFT, CENTER_RIGHT, CENTER };

struct Panel {
  struct Box { int x, y, right, bottom; };
  Box clip{0, 0, 400, 300};
  std::array<unsigned char, 15000> bits{};
  void start_clipping(int x, int y, int right, int bottom) { clip = {x, y, right, bottom}; }
  void end_clipping() { clip = {0, 0, 400, 300}; }
  void draw_pixel_at(int x, int y, bool c) {
    assert(x >= 0 && x < 400 && y >= 0 && y < 300);
    if (x < clip.x || y < clip.y || x >= clip.right || y >= clip.bottom) return;
    auto &b = bits[y * 50 + x / 8];
    const auto mask = 0x80 >> (x % 8);
    if (c) b |= mask;
    else b &= ~mask;
  }
  void filled_rectangle(int x, int y, int w, int h, bool c) {
    assert(w > 0 && h > 0);
    for (int j = 0; j < h; ++j) for (int i = 0; i < w; ++i) draw_pixel_at(x + i, y + j, c);
  }
  void vertical_line(int x, int y, int h, bool c) { filled_rectangle(x, y, 1, h, c); }
  void rectangle(int x, int y, int w, int h, bool c) {
    vertical_line(x, y, h, c);
    vertical_line(x + w - 1, y, h, c);
    filled_rectangle(x, y, w, 1, c);
    filled_rectangle(x, y + h - 1, w, 1, c);
  }
  void line(int x, int y, int x2, int y2, bool c) {
    const int n = std::max(std::abs(x2 - x), std::abs(y2 - y));
    for (int i = 0; i <= n; ++i)
      draw_pixel_at(x + (x2 - x) * i / std::max(n, 1), y + (y2 - y) * i / std::max(n, 1), c);
  }
  void circle(int x, int y, int r, bool c, bool filled = false) {
    for (int i = -r; i <= r; ++i) for (int j = -r; j <= r; ++j) {
      const int d = std::lround(std::hypot(i, j));
      if (d == r || (filled && d < r)) draw_pixel_at(x + i, y + j, c);
    }
  }
  void filled_circle(int x, int y, int r, bool c) { circle(x, y, r, c, true); }
  void get_text_bounds(int x, int y, std::string_view text, Font *font, TextAlign align,
                       int *left, int *top, int *w, int *h) {
    int pen = 0, offset = 0;
    for (size_t i = 0; i < text.size();) {
      const auto &g = font->glyphs.at(deskclock::next_char(text, i));
      offset = pen ? std::min(offset, pen + g.offset_x) : g.offset_x;
      pen += g.advance;
    }
    *w = pen - offset;
    *h = font->height;
    *left = x - (align == TextAlign::CENTER ? pen / 2 : align == TextAlign::CENTER_RIGHT ? pen : 0);
    *top = y - (align == TextAlign::TOP_LEFT ? 0 : *h / 2);
  }
  void print(int x, int y, Font *font, bool c, TextAlign align, std::string_view text) {
    int w, h;
    get_text_bounds(x, y, text, font, align, &x, &y, &w, &h);
    for (size_t i = 0; i < text.size();) {
      const auto &g = font->glyphs.at(deskclock::next_char(text, i));
      for (int j = 0; j < g.width * g.height; ++j)
        if (g.data[j / 8] & (0x80 >> (j % 8)))
          draw_pixel_at(x + g.offset_x + j % g.width, y + g.offset_y + j / g.width, c);
      x += g.advance;
    }
  }
  template<class... Args>
  void printf(int x, int y, Font *font, bool c, TextAlign align, const char *format, Args... args) {
    char value[80];
    snprintf(value, sizeof(value), format, args...);
    print(x, y, font, c, align, value);
  }
  void save(const std::string &name) const {
    std::ofstream out(name + ".pbm", std::ios::binary);
    out << "P4\n400 300\n";
    assert(out.write(reinterpret_cast<const char *>(bits.data()), bits.size()));
  }
};

// Reuse the production fragments below. Only the external data sources and
// status readings are synthetic. The tests inspect the resulting bitmap.
struct Muse {
  enum Face { Idle, Listening, Thinking, Speaking, Error };
  rlcd_muse::Avatar avatar = rlcd_muse::Avatar::Fish;
  ReplyView reply;
  bool failed{};
  Face face() const { return failed ? Error : Idle; }
  bool text_mode() const { return true; }
  bool live_mode() const { return false; }
  bool waiting() const { return false; }
  bool live_pending() const { return false; }
  bool shows_avatar(muse_status_t) const { return true; }
  auto link_prompt() const { return rlcd_muse::LinkPrompt::Connected; }
  auto text_status() const { return failed ? MUSE_TEXT_UNAVAILABLE : MUSE_TEXT_READY; }
  auto issue() const { return MUSE_LOOKUP_REVOKED; }
  const ReplyView &reply_view() const { return reply; }
  unsigned frame() const { return 19; }
  const char *caption(int) const { return ""; }
};
bool muse_storage_failed() { return false; }
struct Service {
  bool failed;
  bool desk_save_error() const { return failed; }
  bool has_desk_time_source() const { return true; }
  bool remote_alarms_ready() const { return true; }
};
struct Wifi {
  bool is_connected() const { return true; }
  bool has_sta() const { return true; }
};
struct Link {
  bool restricted() const { return true; }
  bool recent(unsigned) const { return true; }
  uint32_t age(unsigned) const { return UINT32_MAX - 1; }
};
#include "local_labels.inc"
#define id(name) name

int main() {
  Font large("label"), medium("compact_label"), small("compact_title"), tiny("portal_url"), calendar("calendar_label");
  auto *label = &large, *compact_label = &medium, *compact_title = &small, *portal_url = &tiny, *calendar_label = &calendar;
  Bitmap tiles("ticker.pbm"), fish("fish.pbm"), friends("friends.pbm");
  auto *ticker_atlas = &tiles, *muse_fish = &fish, *muse_friends = &friends;
  for (auto lang : {Language::English, Language::TraditionalChinese, Language::Japanese}) {
    auto language = [&](const char *en, const char *zh, const char *ja) { return rlcd_tools::localized(lang, en, zh, ja); };
    auto tr = [&](Text key) { return deskclock::translate(lang, key); };
    std::string longest;
    for (int i = 0; i < 64; ++i) longest += language("Wiggle ", "星期五的鬧鐘", "金曜日のアラーム");
    for (int mode = 0; mode < 7; ++mode) {
      using rlcd_buttons::Context;
      const rlcd_display::Frame f{.controls = Context::Menu, .settings = mode == 6,
          .voice = bool(mode % 2), .timed_visible = mode >= 2, .hide_left_tap = mode == 2 || mode == 3};
      const auto page_layout = f.layout(false);
      const int hint_height = page_layout.hint_height, header_y = page_layout.header_y();
      const std::string prefix = std::to_string(int(lang)) + "-" + std::to_string(hint_height) + "-";
      Panel it;
      const bool device_settings = f.settings, home_clock = false;
      const bool word_training = false, two_hint_rows = f.two_rows(), center_hint = false;
      Tools tools;
      if (hint_height) it.filled_rectangle(0, 0, 400, hint_height, ink);
      if (f.visible()) {
        #include "hint.inc"
        if (f.tap_left()) hint(100, f.top(), language("Tap  Next item", "短按  下一項", "短押し  次へ"));
        hint(100, f.top() + (f.tap_left() ? f.step() : 0), language("Hold  Back", "長按  返回", "長押し  戻る"));
        hint(300, f.top(), language("Tap  Confirm", "短按  確認", "短押し  決定"));
      }
      if (f.voice) {
        const auto text = rlcd_home::fit_message<20>(longest, 376);
        assert(text.ends_with("…"));
        rlcd_home::draw_clipped<20>(it, tiles, text, (400 - rlcd_home::message_width<20>(text)) / 2,
                                    f.button_height() + 4, paper);
      }
      it.print(12, page_layout.status_y(), compact_title, ink, TextAlign::CENTER_LEFT, "23:59");
      const Panel base = it;
      deskclock::DisplayPrefs prefs;
      prefs.time_style = deskclock::DisplayPrefs::H12;
      uint32_t frame_time = 5000;
      Service service{};
      #include "common.inc"
      {
        Menu menu;
        menu.pages_enabled = true;
        menu.page = Menu::Settings;
        menu.open_page();
        menu.item = Menu::Connection;
        Link link;
        Wifi desk_wifi;
        bool wifi_enabled = true, wifi_on = true, wifi_connected = false, show_wifi = true, show_environment = false;
        uint32_t uptime = 1234;
        rlcd_tools::PowerPrefs power_prefs{};
        const auto wake_mode = rlcd_settings::Paired;
        const bool wake_chime = true;
        auto option = [&](int top, const char *s, bool selected, const char *value) {
          draw_option(body_y(top), body_y(top + 48) - body_y(top), s, selected, value, true);
        };
        #include "settings.inc"
        for (auto [name, screen] : std::initializer_list<std::pair<const char *, Tools::Screen>>{
            {"settings", Tools::Closed}, {"voice", Tools::VoiceSettings}, {"status", Tools::StatusBar}, {"display", Tools::DisplaySettings}, {"system", Tools::SystemSettings},
            {"connections", Tools::Connection}, {"server", Tools::ServerSettings}, {"wifi", Tools::Wifi}}) {
          it = base;
          tools.screen = screen;
          settings_frame();
          it.save(prefix + name);
        }
      }
      for (std::string kind : {"list", "empty", "changed", "delete", "save-failure"}) {
        it = base;
        service.failed = kind == "save-failure";
        tools.alarm_changed = kind == "changed";
        tools.screen = service.failed || kind == "delete" ? Tools::AlarmDelete : Tools::AlarmList;
        std::vector<rlcd_tools::AlarmItem> rows{{"daily", tr(Text::DailyAlarm), 1439, true}};
        if (kind == "empty")
          rows.push_back({"s0", language("+ Add alarm", "+ 新增鬧鐘", "+ アラーム追加"), 420, false, 0, 0, false, true});
        else for (int i = 0; i < 8; ++i)
          rows.push_back({"s" + std::to_string(i), longest, 1439, true, i});
        const size_t selected = tools.screen == Tools::AlarmDelete ? 8 : tools.alarm_changed ? 0 : 1;
        #include "alarms.inc"
        it.save(prefix + kind);
      }
      tools.screen = Tools::Firmware;
      using Update = rlcd_update::State;
      auto settings_label = [&](Menu::Item) { return language("Check for updates", "檢查更新", "更新を確認"); };
      struct {
        Update state;
        bool restored = false;
        unsigned percent = 99;
        rlcd_update::Release release;
      } firmware{};
      firmware.release.version = "999.999.999";
      const std::pair<const char *, Update> updates[] = {
        {"checking", Update::Checking}, {"available", Update::Available},
        {"timing", Update::Available}, {"confirm", Update::Confirm},
        {"transfer", Update::Transfer}, {"alarm", Update::WaitAlarm}, {"snooze", Update::WaitSnooze},
        {"setup", Update::WaitSetup}, {"power", Update::WaitPower}, {"memory", Update::NoMemory},
        {"save", Update::SaveError}, {"invalid", Update::Invalid}, {"verified", Update::Verified}
      };
      for (auto [name, state] : updates) {
        it = base;
        firmware.state = state;
        if (std::string_view(name) == "timing") tools.stopwatch.toggle(1);
        [&] {
          #define USE_OTA_VERSION
          #include "update.inc"
          #undef USE_OTA_VERSION
        }();
        it.save(prefix + name);
      }
      tools.screen = Tools::CalendarMemos;
      for (int count : {0, 56}) {
        it = base;
        const int top = header_y;
        it.line(0, top, 399, top, ink);
        struct { int year = 2026; } now;
        webclock::DeskTicker content;
        content.agenda.view = 3;
        content.agenda.rows.resize(count, {"2026-12-31", "23:59", longest});
        rlcd_calendar::MemoList list;
        rlcd_calendar::MemoScroll memo_scroll;
        list.measure(content, 1, true, true, false, true, false);
        const auto &memos = list.memos;
        const bool memo_view = true, memo_list = true, syncing = false;
        [&] {
          #include "calendar.inc"
        }();
        it.save(prefix + (count ? "memos" : "no-memos"));
      }
      for (std::string kind : {"reply", "scroll", "muse-error"}) {
        it = base;
        Muse muse;
        muse.failed = kind == "muse-error";
        frame_time = kind == "scroll" ? 5000 : 1;
        muse.reply.set(longest.c_str(), true, 1);
        const auto status = MUSE_READY;
        const auto call = MUSE_CALL_IDLE;
        const bool live = false;
        const auto &atlas = tiles;
        Wifi desk_wifi;
        header("Muse", Menu::Muse);
        #include "muse.inc"
        it.save(prefix + kind);
      }
    }
  }
}
