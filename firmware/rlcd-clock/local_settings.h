#pragma once

#include "clock_tools.h"
#include "muse_ui.h"
#if __has_include("esphome/components/rlcd_muse/muse_transport.h")
#include "esphome/components/rlcd_muse/muse_transport.h"
#else
#include "../components/rlcd_muse/muse_transport.h"
#endif
#include <charconv>

namespace rlcd_settings {
using deskclock::DisplayPrefs;
using deskclock::Language;
using deskclock::Menu;
using deskclock::Text;
using rlcd_tools::localized;

enum Wake : uint8_t { Off, Local, Paired };
// Power saving changes screen and polling cadence, never microphone consent.
inline bool voice_enabled(uint8_t mode) { return mode == Local || mode == Paired; }
inline bool voice_online(uint8_t mode, bool connected) { return mode == Paired && connected; }
inline void voice_mode_key(rlcd_tools::Tools &tools, Menu::Key key, uint8_t &mode) {
  if (key == Menu::Select) {
    tools.field = (tools.field + 1) % (Paired + 1);
    return;
  }
  if (key == Menu::Confirm && tools.field <= Paired) mode = tools.field;
  tools.screen = rlcd_tools::Tools::VoiceSettings;
}
inline const char *wake_label(Language lang, uint8_t wake) {
  if (wake == Paired) return localized(lang, "Send when paired", "配對後傳送", "ペアリング時に送信");
  if (wake == Local) return localized(lang, "Local only", "本機", "端末のみ");
  return localized(lang, "Disable", "停用", "無効");
}
inline const char *web_title(Language lang) {
  return localized(lang, "Set up clock in browser", "用瀏覽器設定桌鐘", "Web で時計を設定");
}
inline const char *phrase_name(Language lang, bool stop, bool personal) {
  if (!personal) return stop ? "Stop" : "Hey Jarvis";
  return stop ? localized(lang, "My stop phrase", "自訂停鈴詞", "自分の停止ワード") :
                localized(lang, "My wake phrase", "自訂喚醒詞", "自分の起動ワード");
}
inline const char *mode_label(Language lang, uint8_t mode) {
  if (mode == 1) return localized(lang, "Text over Wi-Fi", "文字回覆（Wi-Fi）", "テキスト（Wi-Fi）");
  if (mode == 2) return localized(lang, "Live voice", "即時語音", "ライブ音声");
  return localized(lang, "Bluetooth voice", "藍牙語音", "Bluetooth 音声");
}

inline const char *chime_label(Language lang) {
  return localized(lang, "Wake chime", "喚醒提示音", "起動音");
}

struct Preferences {
  Language language{};
  DisplayPrefs display;
  bool wifi_icon = true, environment = true;
  uint16_t pages = Menu::all_pages;
  rlcd_tools::Prefs tools;
  uint8_t wake = Paired, mode = 0, idle = 30;
  rlcd_tools::WorldClock world;
  bool chime = true;
  rlcd_tools::PowerPrefs power{};
  rlcd_home::FacePrefs face{};
};

// The HTTP task reads a frozen snapshot. Only the main loop applies a reviewed draft.
struct Setup {
  enum Kind { None, Settings, Alarm, Token, Sound };
  Preferences current, draft;
  bool paired = false, token_set = false, muse_linked = false, can_restart = true;
  int alarm = 0, minutes = 0;
  int next_alarm = 0, next_minutes = 0;
  uint64_t session = 0;
  Kind kind = None;
  char token[49]{};

  void clear() {
    volatile char *data = token;
    for (size_t i = 0; i < sizeof(token); ++i) data[i] = 0;
    kind = None;
  }

  bool decode(std::string_view body) {
    clear();
    // text/plain forms arrive in DOM order. Reject extra, duplicate or missing controls.
    bool valid = true;
    auto field = [&](std::string_view key) -> std::string_view {
      const auto end = body.find("\r\n");
      if (!body.starts_with(key) || end == body.npos || end < key.size()) { valid = false; return {}; }
      auto value = body.substr(key.size(), end - key.size());
      body.remove_prefix(end + 2);
      return value;
    };
    auto number = [&](std::string_view key, int max, int min = 0) {
      const auto value = field(key);
      int n = 0;
      if (value.empty() || value.front() == '-' || value.size() > 5) { valid = false; return 0; }
      const auto end = value.data() + value.size();
      const auto parsed = std::from_chars(value.data(), end, n);
      if (parsed.ec != std::errc{} || parsed.ptr != end || n < min || n > max) { valid = false; return 0; }
      return n;
    };
    if (body.size() >= 640 || body.find('\0') != body.npos || !session ||
        field("session=") != std::to_string(session)) return false;
    const auto group = field("group=");
    if (group == "token" && can_restart) {
      const auto value = field("token=");
      if (!valid || !body.empty() || value.size() != sizeof(token) - 1) return false;
      memcpy(token, value.data(), value.size());
      if (!muse_valid_token(token)) { clear(); return false; }
      kind = Token;
      return true;
    }
    if (group == "alarm" && !paired) {
      const int enabled = number("enabled=", 1);
      const int hour = number("hour=", 23);
      const int minute = number("minute=", 59);
      next_minutes = number("ring=", 60, 1);
      if (!valid || !body.empty()) return false;
      next_alarm = enabled * 1440 + hour * 60 + minute;
      kind = Alarm;
      return true;
    }
    if (group != "settings") return false;
    draft = current;
    draft.wake = number("wake=", Paired);
    if (body.starts_with("chime=")) draft.chime = number("chime=", 1);
    if (body.starts_with("balanced=")) {
      draft.power.balanced = number("balanced=", 1);
      draft.power.normal_seconds = number("normal_sync=", 180);
      draft.power.balanced_seconds = number("balanced_sync=", 180);
      if (!rlcd_tools::PowerPrefs::valid(draft.power.normal_seconds) ||
          !rlcd_tools::PowerPrefs::valid(draft.power.balanced_seconds)) return false;
    }
    draft.mode = number("mode=", 2);
    draft.idle = number("idle=", 60);
    const auto &idle = rlcd_muse::IdleReturn::choices;
    if (std::find(idle.begin(), idle.end(), draft.idle) == idle.end()) return false;
    draft.language = Language(number("lang=", int(Language::Japanese)));
    auto &d = draft.display;
    d.time_style = DisplayPrefs::TimeStyle(number("time=", DisplayPrefs::HideTime));
    d.date_style = DisplayPrefs::DateStyle(number("date=", DisplayPrefs::WeekdayOnly));
    if (body.starts_with("order=")) {
      draft.face.date_first = number("order=", 1);
      draft.face.sizes = number("sizes=", 2);
      draft.face.alarm = number("nextalarm=", 3);
      draft.face.memos = number("ticker=", 1);
      draft.face.motion = number("motion=", 2);
    }
    auto checked = [&](std::string_view entry) {
      if (!body.starts_with(entry)) return false;
      body.remove_prefix(entry.size());
      return true;
    };
    d.battery = checked("battery=1\r\n");
    draft.wifi_icon = checked("wifi=1\r\n");
    draft.environment = checked("environment=1\r\n");
    d.alarms = checked("alarms=1\r\n");
    d.reminders = checked("memos=1\r\n");
    d.calendar = checked("calendar=1\r\n");
    draft.pages = 1u << Menu::Settings;
    for (int i = 0; i < Menu::configurable_pages; ++i) {
      if (checked("p" + std::to_string(i) + "=1\r\n")) draft.pages |= 1u << Menu::configurable_page(i);
    }
    auto &world = draft.world;
    world.count = 0;
    for (unsigned i = 0; i < world.capacity; ++i) {
      const auto city = number("city" + std::to_string(i) + "=", world.empty);
      if (city != world.empty && !world.set(world.count, city)) return false;
    }
    if (!world.count) return false;
    world.date = checked("worlddate=1\r\n");
    world.difference = checked("worlddiff=1\r\n");
    draft.tools.duration_seconds = number("seconds=", rlcd_tools::Prefs::MaxDuration, 1);
    if (!valid || !body.empty()) return false;
    kind = Settings;
    return true;
  }

  std::string html() const {
    const auto lang = current.language;
    auto t = [lang](const char *en, const char *zh, const char *ja) { return localized(lang, en, zh, ja); };
    auto tr = [lang](Text key) { return deskclock::translate(lang, key); };
    std::string h;
    h.reserve(17000);
    h += "<!doctype html><html lang=";
    h += t("en", "zh-Hant", "ja");
    h += R"HTML(><head><meta charset=utf-8><meta name=viewport content="width=device-width,initial-scale=1">
<title>WebClock RLCD</title><style>
*{box-sizing:border-box}body{margin:0 auto;padding:24px 16px 48px;max-width:34rem;background:#f3f6f5;color:#182c2c;font:1rem/1.5 system-ui}
header{font-weight:700;letter-spacing:.08em;font-size:.82rem;color:#24695d}h1{margin:4px 0;font-size:1.6rem}
p{font-size:.9rem;color:#445755;margin:6px 0 14px}details{background:white;border:1px solid #d3dfdc;border-radius:12px;margin:12px 0;padding:14px}
summary{font-weight:650;cursor:pointer;padding:3px 0}label{display:block;margin-top:12px}
select,input,button{font:inherit;color:inherit;background:white;display:block;width:100%;padding:9px;border:1px solid #91a9a4;border-radius:7px;margin-top:5px}
input[type=checkbox]{display:inline-block;width:20px;height:20px;margin:0 9px 0 0;vertical-align:middle;accent-color:#156354}
.grid{display:grid;grid-template-columns:repeat(auto-fit,minmax(min(12rem,100%),1fr));gap:0 10px}
button{font-weight:600;color:white;background:#156354;border:0;padding:12px;margin:14px 0;cursor:pointer}
</style></head><body><header>WebClock · RLCD</header><h1>)HTML";
    h += web_title(lang);
    h += "</h1>";
    auto note = [&](const char *s) { h += "<p>"; h += s; h += "</p>"; };
    auto section = [&](const char *s, bool open = false) {
      h += open ? "<details open><summary>" : "<details><summary>";
      h += s; h += "</summary>";
    };
    auto form = [&](const char *group) {
      h += "<form action=/device method=post enctype=text/plain autocomplete=off><input type=hidden name=session value=";
      h += std::to_string(session) + "><input type=hidden name=group value=" + group + ">";
    };
    auto submit = [&](const char *title) { h += "<button>"; h += title; h += "</button></form>"; };
    auto select = [&](const std::string &name, const std::string &label) {
      h += "<label>" + label + "<select name=" + name + ">";
    };
    auto choice = [&](int value, int selected, const std::string &name) {
      h += "<option value=" + std::to_string(value) + (selected == value ? " selected>" : ">") + name + "</option>";
    };
    auto toggle = [&](const std::string &name, const char *label, bool on) {
      h += "<label><input type=checkbox name=" + name + " value=1" + (on ? " checked>" : ">") + label + "</label>";
    };
    auto number = [&](const char *name, const char *label, int value, int min, int max) {
      h += "<label>"; h += label; h += "<input type=number inputmode=numeric required name=";
      h += name; h += " min=" + std::to_string(min) + " max=" + std::to_string(max) + " value=" + std::to_string(value) + "></label>";
    };
    note(t("This clock only. Confirm on the clock after sending. The hotspot closes on submission or after 5 minutes.",
           "只設定這台桌鐘。送出後，請在桌鐘確認。熱點會在送出或 5 分鐘後關閉。",
           "ここでの設定はこの時計にだけ反映されます。送信後は時計で内容をご確認ください。設定用の Wi-Fi は送信時に切れます。送信しない場合も 5 分で切れます。"));
    section(t("Alarm sound · microSD", "鬧鐘鈴聲 · microSD", "アラーム音 · microSD"), true);
    note(t("Mono 16 kHz 16-bit PCM WAV, up to 60 s. Confirm replacement on the clock, then select this sound in Alarms.",
           "請插入 microSD，選擇 16 kHz、16 位元單聲道 PCM WAV，最長 60 秒。桌鐘確認覆寫後，再到鬧鐘選用。",
           "microSD を挿入し、16 kHz、16 bit モノラル PCM WAV（最長60秒）を選択。時計で上書きを確認してからアラーム音を選んでください。"));
    h += "<form action=/device method=post enctype=multipart/form-data>";
    select("slot" + std::to_string(session), t("Replace slot", "覆寫位置", "保存先"));
    for (int i = 1; i <= 3; ++i) choice(i, 1, "WAV " + std::to_string(i));
    h += "</select></label><input required type=file name=wav accept='.wav,audio/wav'>";
    submit(t("Send sound only", "只傳送鈴聲", "音声を送信"));
    h += "</details>";
    form("settings");
    section(t("Voice", "語音設定", "音声設定"), true);
    select("wake", t("Wake and send", "喚醒與傳送", "起動と送信"));
    for (int i = Off; i <= Paired; ++i) choice(i, current.wake, wake_label(lang, i));
    h += "</select></label>";
    select("chime", chime_label(lang));
    choice(0, current.chime, tr(Text::Disabled));
    choice(1, current.chime, tr(Text::Enabled));
    h += "</select></label>";
    note(t("Close setup and record the wake and stop phrases separately in Voice settings on the clock. When an alert rings, say the stop phrase alone or after the wake phrase. See Voice commands for examples.",
           "關閉設定後，到桌鐘「語音設定」分別錄製喚醒詞和停鈴詞。響鈴時可直接說停鈴詞，或先說喚醒詞再說停鈴詞。想試試其他指令，請看「指令說明」。",
           "設定を閉じたら、時計の「音声設定」で起動ワードと停止ワードを別々に録音してください。音が鳴ったら、停止ワードだけでも、起動ワードに続けて言っても止められます。ほかの例は「声のかけ方」をご覧ください。"));
    note(t("Local mode keeps wake recordings in RAM and supports Stop during alarms. Sending requires WebClock HTTPS pairing. Hold the left button on Muse to use temporary voice input.",
           "本機模式只在記憶體保留喚醒錄音，響鈴時可喚醒後說 Stop。傳送錄音須先配對 WebClock HTTPS。在 Muse 頁長按左鍵可暫時開啟收音。",
           "「端末のみ」では、呼びかけたときの音声は時計のメモリにだけ残ります。アラームが鳴ったら、起動ワードに続けて「Stop」と言ってみてください。音声を送信するには HTTPS で WebClock とペアリングしてください。Muse は左長押しで一時的に話せます。"));
    h += "</details>";
    section(t("Power and server sync", "電源與伺服器同步", "電源とサーバー同期"), true);
    select("balanced", t("Power mode", "電源模式", "電源モード"));
    choice(0, current.power.balanced, t("Full", "完整", "通常"));
    choice(1, current.power.balanced, t("Balanced", "平衡", "バランス"));
    h += "</select></label>";
    note(t("Both power modes listen for wake words when voice is enabled. Disable voice to save battery and turn off spoken alarm stops.",
           "語音開啟時，兩種電源模式待機都能喚醒。停用語音可省電，也會關閉語音停鈴。",
           "音声が有効なら、どちらの電源モードでも待機中に呼びかけられます。音声をオフにすると節電でき、音声でのアラーム停止も無効になります。"));
    auto sync_options = [&](const char *name, const char *title, int seconds) {
      select(name, title);
      for (auto period : rlcd_tools::PowerPrefs::intervals)
        choice(period, seconds, std::to_string(period) + t(" seconds", " 秒", " 秒"));
      h += "</select></label>";
    };
    sync_options("normal_sync", t("Full sync interval", "完整模式同步間隔", "通常の同期間隔"), current.power.normal_seconds);
    sync_options("balanced_sync", t("Balanced sync interval", "平衡模式同步間隔", "バランスの同期間隔"), current.power.balanced_seconds);
    note(t("Wi-Fi stays connected. These intervals control memos and calendar updates. The clock checks server alarms about every 30 seconds when connected.",
           "Wi-Fi 保持連線。以上間隔適用於備忘與行事曆。連線時，桌鐘約每 30 秒檢查伺服器鬧鐘。",
           "Wi-Fi 接続を維持します。上の間隔はメモと予定の更新に適用されます。接続時は約30秒ごとにサーバーのアラームを確認します。"));
    h += "</details>";
    section("Muse", true);
    note(muse_linked ? t("Muse paired", "Muse 已配對", "Muse ペアリング済み") :
        token_set ? t("Token saved. Check pairing on the Muse page.", "已儲存 token，請在桌鐘的 Muse 頁查看配對狀態。", "トークンを保存しました。時計の Muse 画面でペアリング状態をご確認ください。") :
                    t("Set a Muse SDK token below, then pair in the app.", "請在下方設定 Muse SDK token，再用 App 配對。", "下の欄に Muse SDK トークンを入力してから、アプリでペアリングしてください。"));
    select("mode", t("Preferred mode", "偏好模式", "優先モード"));
    for (int i = 0; i <= 2; ++i) choice(i, current.mode, mode_label(lang, i));
    h += "</select></label>";
    select("idle", t("Return to clock when idle", "閒置返回時鐘", "時計に戻るまでの時間"));
    for (auto n : rlcd_muse::IdleReturn::choices)
      choice(n, current.idle, n ? std::to_string(n) + " " + tr(Text::MinutesUnit) : tr(Text::Disabled));
    h += "</select></label>";
    note(t("The timer starts after your last action or reply. It pauses during calls. Off keeps Muse open.",
           "最後一次操作或回覆結束後開始計時，通話中會暫停。選擇關閉就會停留在 Muse 頁。",
           "最後の操作や応答の終了後に計時し、通話中は一時停止します。オフにすると Muse 画面のままです。"));
    h += "</details>";
    section(tr(Text::Display));
    select("lang", tr(Text::Language));
    for (int i = 0; i < 3; ++i) choice(i, int(lang), deskclock::language_name(Language(i)));
    h += "</select></label>";
    select("time", tr(Text::Time));
    const auto &d = current.display;
    choice(DisplayPrefs::H24, d.time_style, tr(Text::Hours24));
    choice(DisplayPrefs::H12, d.time_style, tr(Text::Hours12));
    choice(DisplayPrefs::HideTime, d.time_style, tr(Text::Hidden));
    h += "</select></label>";
    select("date", tr(Text::Date));
    const auto weekday = tr(Text::Weekday);
    choice(DisplayPrefs::Short, d.date_style == DisplayPrefs::Full ? DisplayPrefs::Short : d.date_style, std::string("M/D + ") + weekday);
    choice(DisplayPrefs::DateOnly, d.date_style, "M/D");
    choice(DisplayPrefs::FullWithWeekday, d.date_style, std::string("Y/M/D + ") + weekday);
    choice(DisplayPrefs::YearDate, d.date_style, "Y/M/D");
    choice(DisplayPrefs::WeekdayOnly, d.date_style, weekday);
    choice(DisplayPrefs::HideDate, d.date_style, tr(Text::Hidden));
    h += "</select></label>";
    const auto &face = current.face;
    select("order", t("Top row", "上排顯示", "上段"));
    choice(0, face.date_first, tr(Text::Time));
    choice(1, face.date_first, tr(Text::Date));
    h += "</select></label>";
    select("sizes", t("Time / date size", "時間 / 日期大小", "時刻 / 日付の大きさ"));
    choice(0, face.sizes, t("Large / small", "大 / 小", "大 / 小"));
    choice(1, face.sizes, t("Small / large", "小 / 大", "小 / 大"));
    choice(2, face.sizes, t("Both medium", "中 / 中", "中 / 中"));
    h += "</select></label>";
    select("nextalarm", t("Next alarm time", "下次鬧鐘時間", "次のアラーム時刻"));
    choice(0, face.alarm, tr(Text::Hidden));
    choice(1, face.alarm, t("Small", "小", "小"));
    choice(2, face.alarm, t("Medium", "中", "中"));
    choice(3, face.alarm, t("Large", "大", "大"));
    h += "</select></label>";
    select("ticker", t("Memos on clock face", "時鐘頁備忘", "時計のメモ"));
    choice(0, face.memos, tr(Text::Hidden));
    choice(1, face.memos, tr(Text::Shown));
    h += "</select></label>";
    select("motion", t("Memo motion", "備忘切換", "メモ切替"));
    choice(0, face.motion, t("Auto", "自動", "自動"));
    choice(1, face.motion, t("Scroll", "連續跑馬", "スクロール"));
    choice(2, face.motion, t("By line", "逐行切換", "行ごと"));
    h += "</select></label><div class=grid>";
    toggle("battery", tr(Text::Battery), d.battery);
    toggle("wifi", t("Wi-Fi icon", "Wi-Fi 圖示", "Wi-Fi アイコン"), current.wifi_icon);
    toggle("environment", tr(Text::Environment), current.environment);
    toggle("alarms", tr(Text::AlarmStatus), d.alarms);
    toggle("memos", tr(Text::Reminders), d.reminders);
    toggle("calendar", tr(Text::Calendar), d.calendar);
    h += "</div></details>";
    section(t("Visible pages", "頁面顯示", "ページ表示"));
    h += "<div class=grid>";
    for (int i = 0; i < Menu::configurable_pages; ++i) {
      auto page = Menu::configurable_page(i);
      toggle("p" + std::to_string(i), rlcd_tools::title(page, lang), current.pages & (1u << page));
    }
    h += "</div></details>";
    section(t("World clock and timer", "世界時鐘與倒數", "世界時計とタイマー"));
    const auto &world = current.world;
    note(t("Choose 1-6 time zones in display order. Empty slots are skipped. Four or more use two columns.",
           "依顯示順序選 1 至 6 個不同時區。空位會略過，四個以上會分成兩欄。",
           "異なる時間帯の都市を表示順に1～6つ選んでください。空欄は飛ばし、4つ以上は2列で表示します。"));
    h += "<div class=grid>";
    for (unsigned slot = 0; slot < world.capacity; ++slot) {
      const auto selected = slot < world.count ? world.slots[slot] : world.empty;
      select("city" + std::to_string(slot), std::string(t("City", "城市", "都市")) + " " + std::to_string(slot + 1));
      choice(world.empty, selected, t("Empty", "不顯示", "表示しない"));
      for (unsigned i = 0; i < world.regions.size(); ++i) {
        h += std::string("<optgroup label=\"") + world.region_name(i, lang) + "\">";
        for (auto city : world.regions[i]) {
          city = world.representative(city);
          choice(city, selected, rlcd_tools::cities[city].name(lang));
        }
        h += "</optgroup>";
      }
      h += "</select></label>";
    }
    h += "</div>";
    toggle("worlddate", t("City date", "顯示當地日期", "現地の日付を表示"), world.date);
    toggle("worlddiff", t("Time difference from this device", "顯示與本機的時差", "端末との時差を表示"), world.difference);
    number("seconds", t("Timer preset (seconds)", "倒數預設時間（秒）", "タイマー初期値（秒）"), current.tools.duration(), 1, rlcd_tools::Prefs::MaxDuration);
    h += "</details>";
    submit(t("Send settings to clock", "送出本機設定", "端末設定を送信"));
    if (!paired) {
      section(tr(Text::DailyAlarm));
      form("alarm");
      select("enabled", tr(Text::Alarm));
      choice(0, alarm >= 1440, tr(Text::Disabled));
      choice(1, alarm >= 1440, tr(Text::Enabled));
      h += "</select></label><div class=grid>";
      number("hour", t("Hour", "時", "時"), alarm / 60 % 24, 0, 23);
      number("minute", t("Minute", "分", "分"), alarm % 60, 0, 59);
      h += "</div>";
      number("ring", t("Ring duration (min)", "響鈴時間（分）", "鳴動時間（分）"), minutes, 1, 60);
      submit(t("Send alarm only", "只送出每日鬧鐘", "アラームだけを送信"));
      h += "</details>";
    }
    section("Muse SDK token");
    if (!can_restart) {
      note(t("Finish or reset the stopwatch, timer or Pomodoro before replacing the token. The clock will restart.",
             "更換 token 會重新啟動桌鐘，請先完成或重設碼表、倒數計時或番茄鐘，再開啟本機網頁。",
             "トークン更新時は再起動します。ストップウォッチ、タイマー、ポモドーロを終了またはリセットしてから再度開いてください。"));
      h += "</details></body></html>";
      return h;
    }
    form("token");
    note(t("Replaces the token and restarts the clock after physical confirmation. Other settings are sent separately.",
           "只更換 SDK token。請在桌鐘確認，儲存後桌鐘會重啟。其他設定請分開送出。",
           "SDK トークンのみ更新します。時計で確認すると再起動します。他の設定は別途送信してください。"));
    h += R"HTML(<label>SDK token<input type=password name=token required pattern="mgst_[A-Za-z0-9_\-]{42}[AEIMQUYcgkosw048]" minlength=48 maxlength=48 autocomplete=new-password autocapitalize=off spellcheck=false></label>)HTML";
    submit(t("Send token only", "只送出 token", "トークンだけを送信"));
    h += "</details></body></html>";
    return h;
  }
};

inline Setup setup;
}  // namespace rlcd_settings
