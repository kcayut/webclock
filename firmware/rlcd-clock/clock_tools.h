#pragma once

#include "local_alarm.h"
#include "menu.h"
#if __has_include("esphome/components/webclock/voice_protocol.h")
#include "esphome/components/webclock/alarm_core.h"
#include "esphome/components/webclock/desk_link.h"
#include "esphome/components/webclock/voice_protocol.h"
#else
#include "alarm_core.h"
#include "desk_link.h"
#include "voice_protocol.h"
#endif
#include <array>
#include <chrono>
#include <cstddef>
#include <optional>

namespace rlcd_tools {

using deskclock::Language;
using deskclock::Menu;

inline int daily_alarm_value(int saved, int legacy) {
  if (deskclock::Editor::valid(saved)) return saved;
  return deskclock::Editor::valid(legacy) ? legacy : 420;
}

inline esphome::webclock::AlarmOccurrence next_desk_alarm(int value, int skip, int last_minute, int64_t now,
                                                          esphome::webclock::AlarmOccurrence remote, int server_skip_minute = 0,
                                                          const esphome::webclock::DailyHistory *history = nullptr) {
  if (now <= 0) return {};
  auto local = deskclock::next_daily_alarm(value, skip, now);
  while (local && (local / 60 == last_minute || local / 60 == server_skip_minute ||
                   (history && history->seen(local, local))))
    local = deskclock::next_daily_alarm(value, skip, local + 1);
  if (local && (!remote.stamp || local < remote.stamp)) return {local, {}};
  return remote;
}

class AlarmChangeNotice {
 public:
  void trigger() { pending_ = true; }

  bool show(uint32_t now) {
    if (pending_) {
      pending_ = false;
      started_ = now;
    }
    return started_ && now - *started_ < 5000;
  }

  bool expire(uint32_t now) {
    if (!started_ || now - *started_ < 5000) return false;
    started_.reset();
    return true;
  }

 private:
  bool pending_{false};
  std::optional<uint32_t> started_;
};
inline AlarmChangeNotice alarm_change_notice;
inline AlarmChangeNotice alarm_write_notice;
inline bool alarm_write_skipped{};

inline const char *localized(Language lang, const char *english, const char *chinese, const char *japanese) {
  return lang == Language::TraditionalChinese ? chinese : lang == Language::Japanese ? japanese : english;
}

struct City {
  const char *english, *chinese, *japanese;
  int standard_minutes;
  enum Season { Fixed, Europe, NorthAmerica, Australia, NewZealand } season = Fixed;

  const char *name(Language lang) const { return localized(lang, english, chinese, japanese); }

  int utc_minutes(int64_t utc) const {
    using namespace std::chrono;
    if (season == Fixed) return standard_minutes;
    const sys_seconds instant{seconds{utc}};
    const auto year = year_month_day{floor<days>(instant)}.year();
    if (season == Europe) {
      const auto start = sys_days{year / March / Sunday[last]} + hours{1};
      const auto end = sys_days{year / October / Sunday[last]} + hours{1};
      return standard_minutes + 60 * (instant >= start && instant < end);
    }
    const auto local = instant + minutes{standard_minutes};
    if (season == NorthAmerica) {
      const auto start = sys_days{year / March / Sunday[2]} + hours{2};
      const auto end = sys_days{year / November / Sunday[1]} + hours{1};
      return standard_minutes + 60 * (local >= start && local < end);
    }
    const auto start = (season == Australia ? sys_days{year / October / Sunday[1]} :
                                              sys_days{year / September / Sunday[last]}) + hours{2};
    const auto end = sys_days{year / April / Sunday[1]} + hours{2};
    return standard_minutes + 60 * (local >= start || local < end);
  }
};

// City indices are saved in preferences. Append new cities without reordering this table.
// shortcut: bundled DST rules for these cities, replace with time-zone updates if rules change.
inline constexpr std::array cities{
    City{"Taipei", "台北", "台北", 480}, City{"Tokyo", "東京", "東京", 540},
    City{"Seoul", "首爾", "ソウル", 540}, City{"Singapore", "新加坡", "シンガポール", 480},
    City{"London", "倫敦", "ロンドン", 0, City::Europe},
    City{"Paris", "巴黎", "パリ", 60, City::Europe},
    City{"New York", "紐約", "ニューヨーク", -300, City::NorthAmerica},
    City{"Los Angeles", "洛杉磯", "ロサンゼルス", -480, City::NorthAmerica},
    City{"UTC", "UTC", "UTC", 0},
    City{"Bangkok", "曼谷", "バンコク", 420}, City{"New Delhi", "新德里", "ニューデリー", 330},
    City{"Kathmandu", "加德滿都", "カトマンズ", 345}, City{"Dhaka", "達卡", "ダッカ", 360},
    City{"Helsinki", "赫爾辛基", "ヘルシンキ", 120, City::Europe},
    City{"Moscow", "莫斯科", "モスクワ", 180}, City{"Dubai", "杜拜", "ドバイ", 240},
    City{"Chicago", "芝加哥", "シカゴ", -360, City::NorthAmerica},
    City{"Denver", "丹佛", "デンバー", -420, City::NorthAmerica},
    City{"Halifax", "哈利法克斯", "ハリファックス", -240, City::NorthAmerica},
    City{"Sao Paulo", "聖保羅", "サンパウロ", -180},
    City{"Honolulu", "檀香山", "ホノルル", -600},
    City{"Anchorage", "安克拉治", "アンカレッジ", -540, City::NorthAmerica},
    City{"Sydney", "雪梨", "シドニー", 600, City::Australia},
    City{"Adelaide", "阿得雷德", "アデレード", 570, City::Australia},
    City{"Auckland", "奧克蘭", "オークランド", 720, City::NewZealand},
    City{"Noumea", "努美阿", "ヌメア", 660}};

struct Prefs {
  static constexpr int MaxDuration = esphome::webclock::voice_timer_max_seconds;
  std::array<uint8_t, 3> city_indices{1, 4, 6};
  uint16_t duration_seconds = 300;

  int duration() const {
    return duration_seconds && duration_seconds <= MaxDuration ? duration_seconds : 300;
  }
};

struct WorldClock {
  static constexpr uint8_t capacity = 6, empty = 255;
  using List = std::array<uint8_t, capacity>;
  // One representative per zone. Existing Seoul and Singapore selections are still readable.
  static constexpr std::array regions{
      List{0, 1, 9, 10, 11, 12}, List{4, 5, 13, 14, 15, 8},
      List{6, 7, 16, 17, 18, 19}, List{20, 21, 22, 23, 24, 25}};
  List slots{};
  uint8_t count = 0;
  uint8_t date = 1, difference = 0;

  static const char *region_name(unsigned index, Language lang) {
    switch (index) {
      case 0: return localized(lang, "Asia", "亞洲", "アジア");
      case 1: return localized(lang, "Europe / Dubai / UTC", "歐洲、杜拜、UTC", "欧州・ドバイ・UTC");
      case 2: return localized(lang, "Americas", "美洲", "南北アメリカ");
      default: return localized(lang, "Pacific", "太平洋", "太平洋");
    }
  }
  uint8_t zone_slot(uint8_t city) const {
    for (unsigned i = 0; i < count; ++i) {
      const auto &a = cities[slots[i]], &b = cities[city];
      if (a.standard_minutes == b.standard_minutes && a.season == b.season) return i;
    }
    return empty;
  }
  uint8_t representative(uint8_t city) const {
    const auto slot = zone_slot(city);
    return slot == empty ? city : slots[slot];
  }
  bool set(uint8_t slot, uint8_t city) {
    if (slot > count || slot >= capacity || city >= cities.size()) return false;
    const auto other = zone_slot(city);
    if (other != empty && other != slot) return false;
    slots[slot] = city;
    if (slot == count) ++count;
    return true;
  }
  void restore(const Prefs &old) {
    const auto saved = slots;
    const auto size = count;
    count = 0;
    if (size <= capacity)
      for (unsigned i = 0; i < size; ++i) set(count, saved[i]);
    if (!count)
      for (auto city : old.city_indices) set(count, city);
    if (!count)
      for (auto city : Prefs{}.city_indices) set(count, city);
    date = !!date;
    difference = !!difference;
  }
  void remove(uint8_t slot) {
    if (count <= 1 || slot >= count) return;
    for (unsigned i = slot + 1; i < count; ++i) slots[i - 1] = slots[i];
    --count;
  }
  void move(uint8_t from, uint8_t to) {
    if (from >= count || to >= count) return;
    while (from != to) {
      const auto next = from < to ? from + 1 : from - 1;
      std::swap(slots[from], slots[next]);
      from = next;
    }
  }
};

// Separate storage keeps the existing city and timer preferences readable.
struct TimerPresets {
  using Minutes = std::array<uint8_t, 3>;  // Focus, short break, long break.
  static constexpr unsigned capacity = 6;
  std::array<uint16_t, capacity> seconds{270, 750};
  std::array<Minutes, capacity> profiles{{{25, 5, 15}, {15, 3, 10}, {50, 10, 30}}};
  uint8_t selected = 0;

  unsigned count(bool focus) const {
    unsigned n = 0;
    while (n < capacity && (focus ? profiles[n][0] : seconds[n])) ++n;
    return n;
  }

  void validate() {
    const TimerPresets defaults;
    for (unsigned i = 0; i < capacity; ++i) {
      if (!seconds[i] || seconds[i] > Prefs::MaxDuration || (i && !seconds[i - 1])) seconds[i] = defaults.seconds[i];
      if ((i && !profiles[i - 1][0]) ||
          std::any_of(profiles[i].begin(), profiles[i].end(), [](auto m) { return !m || m > 99; }))
        profiles[i] = defaults.profiles[i];
    }
    if (selected >= count(true)) selected = 0;
  }
};

// The old ESPHome preference is length-sensitive. Keep its key and layout for migration.
struct LegacyToolSettings {
  std::array<uint16_t, 2> seconds{};
  std::array<TimerPresets::Minutes, 3> profiles{};
  uint8_t selected{};
  WorldClock world;
};
static_assert(sizeof(LegacyToolSettings) == 24 && offsetof(LegacyToolSettings, world) == 14);

struct ToolSettings {
  TimerPresets presets;
  WorldClock world;

  void restore(const Prefs &prefs, const LegacyToolSettings &old) {
    if (!world.count) {  // A saved world always has at least one city.
      world = old.world;
      std::copy(old.seconds.begin(), old.seconds.end(), presets.seconds.begin());
      std::copy(old.profiles.begin(), old.profiles.end(), presets.profiles.begin());
      presets.selected = old.selected;
    }
    world.restore(prefs);
    presets.validate();
  }
};

struct Stopwatch {
  uint64_t saved = 0, changed = 0;
  bool running = false, begun = false;

  bool paused() const { return begun && !running; }
  uint64_t elapsed(uint64_t now) const { return saved + (running && now > changed ? now - changed : 0); }
  void reset(uint64_t now) { *this = {}; changed = now; }
  void toggle(uint64_t now) {
    // A voice action can arrive while a physical edge is still being debounced.
    if (now < changed) return;
    if (running) saved = elapsed(now);
    changed = now;
    begun = true;
    running = !running;
  }
};

struct Countdown {
  enum Phase { Ready, Running, Paused, Finished };
  Phase phase = Ready;
  uint16_t duration_seconds = 0;
  uint64_t remaining = 0, started = 0;

  bool active() const { return phase == Running || phase == Paused; }

  uint64_t left(uint64_t now) const {
    if (phase != Running) return remaining;
    const auto elapsed = now - started;
    return elapsed < remaining ? remaining - elapsed : 0;
  }
  int seconds(uint64_t now, int duration) const {
    return phase == Ready ? duration : static_cast<int>((left(now) + 999) / 1000);
  }
  void toggle(uint64_t now, int duration) {
    if (phase == Running) {
      if (const auto value = left(now)) { remaining = value; phase = Paused; }
      return;
    }
    if (phase != Paused) {
      duration_seconds = duration;
      remaining = duration * 1000;
    }
    started = now;
    phase = Running;
  }
  bool finish(uint64_t now) {
    if (phase != Running || left(now)) return false;
    remaining = 0;
    phase = Finished;
    return true;
  }
};

// Only the manual duration and presets persist. All three countdowns are session state.
struct Timers {
  static constexpr uint8_t capacity = esphome::webclock::timer_slots;
  struct Slot {
    Countdown clock;
    uint16_t preset = 0;
    uint8_t label = 0;
    bool used = false;

    int duration(const Prefs &prefs) const { return preset ? preset : prefs.duration(); }
  };
  std::array<Slot, capacity> slots{};
  uint8_t selected = 0;

  Timers() { slots[0].used = true; }

  static const char *name(uint8_t label, Language lang) {
    switch (label) {
      case 1: return localized(lang, "Noodles", "泡麵", "ラーメン");
      case 2: return localized(lang, "Tea", "泡茶", "お茶");
      case 3: return localized(lang, "Laundry", "洗衣", "洗濯");
      case 4: return localized(lang, "Oven", "烤箱", "オーブン");
      case 5: return localized(lang, "Nap", "午睡", "昼寝");
      default: return localized(lang, "Timer", "倒數", "タイマー");
    }
  }

  std::string title(uint8_t index, Language lang) const {
    return std::to_string(index + 1) + "  " + name(slots[index].label, lang);
  }
  unsigned count() const {
    return std::count_if(slots.begin(), slots.end(), [](const auto &s) { return s.used; });
  }
  uint8_t vacant() const {
    for (uint8_t i = 0; i < capacity; ++i)
      if (!slots[i].used) return i;
    return capacity;
  }
  uint8_t by_label(uint8_t label) const {
    for (uint8_t i = 0; i < capacity; ++i)
      if (slots[i].used && slots[i].label == label) return i;
    return capacity;
  }
  bool label_available(uint8_t label) const {
    return !label || label == slots[selected].label || by_label(label) == capacity;
  }
  uint8_t next_row(uint8_t index) const {
    do {
      index = (index + 1) % (capacity + 1);
    } while (index == capacity ? vacant() == capacity : !slots[index].used);
    return index;
  }
  uint8_t voice_target(const esphome::webclock::VoiceCommand &command) const {
    using namespace esphome::webclock;
    const bool start = command.verb == VoiceVerb::Start;
    if (command.slot > capacity || command.label >= timer_labels.size() ||
        (command.slot && command.label) || (command.additional && (!start || !command.seconds || command.slot || command.label)))
      return capacity;
    if (command.slot) return start || slots[command.slot - 1].used ? command.slot - 1 : capacity;
    if (command.label) {
      const uint8_t match = by_label(command.label);
      if (match != capacity || !start) return match;
      if (count() == 1 && !slots[selected].label && slots[selected].clock.phase == Countdown::Ready) return selected;
      return vacant();
    }
    if (command.additional) return vacant();
    // Never guess which active timer to pause, resume or clear.
    if (count() == 1 && (!start || !slots[selected].clock.active())) return selected;
    if (!start || !command.seconds) return capacity;
    for (const auto &slot : slots)
      if (slot.clock.active() && slot.clock.duration_seconds == command.seconds) return capacity;
    return vacant();
  }
};

struct Pomodoro {
  enum Stage { Focus, ShortBreak, LongBreak };
  static constexpr int Rounds = 4;
  Stage stage = Focus;
  int round = 1;
  Countdown countdown;
  TimerPresets::Minutes minutes = TimerPresets{}.profiles[0];

  int duration() const { return minutes[stage] * 60; }
  bool ready() const { return stage == Focus && round == 1 && countdown.phase == Countdown::Ready; }
  void reset() {
    stage = Focus;
    round = 1;
    countdown = {};
  }
  const char *stage_name(Language lang) const {
    if (stage == Focus) return localized(lang, "Focus", "專注", "集中");
    if (stage == ShortBreak) return localized(lang, "Short break", "短休息", "短い休憩");
    return localized(lang, "Long break", "長休息", "長い休憩");
  }
  bool finish(uint64_t now) {
    if (!countdown.finish(now)) return false;
    if (stage == Focus) stage = round < Rounds ? ShortBreak : LongBreak;
    else {
      round = stage == ShortBreak ? round + 1 : 1;
      stage = Focus;
    }
    countdown = {};
    return true;
  }
};

inline const char *title(Menu::Page page, Language lang) {
  switch (page) {
    case Menu::Clock: return localized(lang, "Clock", "時鐘", "時計");
    case Menu::NextAlarms: return deskclock::translate(lang, deskclock::Text::Alarm);
    case Menu::Week: return deskclock::translate(lang, deskclock::Text::Calendar);
    case Menu::World: return localized(lang, "World clock", "世界時鐘", "世界時計");
    case Menu::Stopwatch: return localized(lang, "Stopwatch", "碼表", "ストップウォッチ");
    case Menu::Timer: return localized(lang, "Timer", "倒數計時", "タイマー");
    case Menu::Pomodoro: return localized(lang, "Pomodoro", "番茄鐘", "ポモドーロ");
    case Menu::Muse: return "Muse";
    default: return localized(lang, "Device settings", "裝置設定", "端末設定");
  }
}

inline const char *language_title(Language lang) {
  return localized(lang, "Language", "語言 (Language)", "言語 (Language)");
}

struct ServiceRows {
  int header_y;
  int top(int row) const { return header_y + 47 + row * ((296 - header_y - 47) / 7); }
};

inline const char *server_download_title(Language lang) {
  return localized(lang, "Download WebClock Server", "下載 WebClock Server", "WebClock Server 入手");
}

struct SupportLink {
  const char *name, *zh_name, *url;
};
inline constexpr SupportLink support_links[] = {
  {"PayPal", "PayPal", "https://www.paypal.com/paypalme/oilstuck"},
  {"Ko-fi", "Ko-fi", "https://ko-fi.com/kcayut"},
  {"O'Pay", "歐付寶", "https://payment.opay.tw/Broadcaster/Donate/6CF8CF9E519E0ED13E244399607ADDD7"},
  {"ECPay", "綠界科技", "https://p.ecpay.com.tw/A2FA21C"},
};

inline const char *test_alarm_label(Language lang) {
  return localized(lang, "Test alarm", "試響", "アラームテスト");
}

// Each mode keeps its own selection. Leave at least two minutes for retrying a
// five-minute alarm lease, without changing authorization or display expiry.
struct PowerPrefs {
  static constexpr std::array<uint8_t, 5> intervals{30, 45, 60, 120, 180};
  uint8_t balanced = 0, normal_seconds = 30, balanced_seconds = 120;

  static bool valid(int value) {
    return std::find(intervals.begin(), intervals.end(), value) != intervals.end();
  }
  uint8_t seconds() const {
    const auto s = balanced ? balanced_seconds : normal_seconds;
    return valid(s) ? s : (balanced ? 120 : 30);
  }
  void cycle() {
    auto &s = balanced ? balanced_seconds : normal_seconds;
    auto it = std::find(intervals.begin(), intervals.end(), seconds());
    s = ++it == intervals.end() ? intervals.front() : *it;
  }
};

struct ServerClock {
  uint32_t sync_seconds = 30;
  bool applied = false;
  uint32_t updated = 0;
  bool synced_this_boot = false;

  void mark_applied(uint32_t now) {
    applied = synced_this_boot = true;
    updated = now;
  }

  bool waiting_for_first_sync(bool server_configured, bool wifi_enabled, uint64_t uptime_ms) const {
    return server_configured && wifi_enabled && !synced_this_boot && uptime_ms < 30000;
  }

  bool active(bool connected, uint32_t now) const {
    return applied && connected && now - updated < (sync_seconds + 60) * 1000;
  }
};

inline ServerClock server_clock;
inline esphome::webclock::WifiIcon wifi_icon;

struct Tools {
  enum Screen {
    Closed, Actions, PickCity, EditDuration, GetServer, AlarmActions, AlarmPreview, AlarmList, AlarmDetail, AlarmSound, SlotTime,
    StatusBar, Connection, Wifi, Pairing, LanguageSettings, ServerTime, PageList, PageVisibility, CalendarMemos,
    VoiceSettings, VoiceTrainingMenu, VoiceTraining, VoiceGuide, ServerInfo, VoiceHistory, VoiceWake, VoicePhrase, VoiceMode, About, Firmware,
    TimerList, TimerName, ConfirmTimer, PickPreset, EditPresets, EditTimerPreset, EditFocus,
    WorldList, CityActions, PickRegion, MoveCity, ConfirmCity, AlarmDelete, DisplaySettings, SystemSettings, ServerSettings
  };
  enum AlarmRow { ToggleAlarm, ListEntry, SoundEntry, CancelSnooze };
  enum StatusRow { BatteryStatus, WifiStatus, EnvironmentStatus, AlarmStatus, StatusRowCount };
  enum ConnectionRow { BleEntry, WifiEntry, WebEntry, ServerSettingsEntry, ConnectionRowCount };
  enum ServerRow { PairingEntry, ServerEntry, DownloadEntry, ServerRowCount };
  enum DisplayRow { PagesEntry, StatusEntry, DisplayRowCount };
  enum SystemRow { PowerEntry, IntervalEntry, UpdateEntry, AboutEntry, SystemRowCount };
  enum VoiceRow { VoiceModeEntry, TrainingEntry, VoiceGuideEntry, ChimeEntry, HistoryEntry, VoiceRowCount };
  enum TrainingRow { WakePhraseEntry, StopPhraseEntry, ServerTrainingEntry, ReceiveTrainingEntry, TrainingRowCount };
  static constexpr int voice_guide_pages = 3;
  enum WifiRow { DisconnectEntry, ReconnectEntry, SetupWifiEntry, WifiRowCount };
  enum PairingRow { UsbEntry, PhoneEntry, ManualPairingEntry, UnpairEntry, PairingRowCount };
  enum class LinkAction { None, DisconnectWifi, ReconnectWifi, SetupWifi, TogglePower, CycleInterval, SetupBle, SetupDevice, PairUsb, PairPhone, PairManually, Unpair };
  Screen screen = Closed;
  Menu::Page page = Menu::World;
  Menu::Page visibility_page = Menu::Clock;
  uint8_t row = 0, field = 0, world_slot = 0, region = 0;
  uint8_t pairing_guide_page = 0;
  bool alarm_changed = false;
  uint32_t alarm_view = 0;
  uint32_t sync_requested = 0;
  bool sync_feedback(uint32_t now) const { return sync_requested && now - sync_requested < 2500; }
  size_t memo_page = 0, memo_pages = 0;

  void show_memo_pages(size_t pages) {
    if (memo_page >= pages) memo_page = 0;
    memo_pages = pages;
  }
  Screen preview_parent = AlarmSound;
  uint32_t selected_wake = 0;
  bool wake_replay_failed = false;
  int duration_draft = 0;
  Menu::Page alert_page = Menu::Clock;
  uint32_t alert_started = 0;
  int alert_minute = 0;
  uint64_t preview_started = 0;
  Stopwatch stopwatch;
  Timers timers;
  uint8_t draft_slot = 0, draft_label = 0, alert_slot = 0;
  uint8_t preset_row = 0;
  TimerPresets::Minutes focus_draft{};
  Pomodoro pomodoro;

  bool alert_pending() const { return pending_count != 0; }
  bool has_timer_progress() const {
    return stopwatch.begun || std::any_of(timers.slots.begin(), timers.slots.end(),
                                         [](const auto &s) { return s.clock.active(); }) ||
        !pomodoro.ready();
  }

  esphome::webclock::VoiceResult voice_action(const esphome::webclock::VoiceCommand &command, uint64_t now,
                                             const Prefs &prefs) {
    using namespace esphome::webclock;
    VoiceResult result{VoiceStatus::Applied};
    const auto verb = command.verb;
    if (command.tool == VoiceTool::Stopwatch) {
      if (verb == VoiceVerb::Reset) stopwatch.reset(now);
      else if ((verb == VoiceVerb::Start && !stopwatch.begun) || (verb == VoiceVerb::Pause && stopwatch.running) ||
               (verb == VoiceVerb::Resume && stopwatch.begun && !stopwatch.running)) stopwatch.toggle(now);
      else if (verb != VoiceVerb::Status) result.status = VoiceStatus::InvalidState;
      result.phase = stopwatch.running ? "running" : stopwatch.begun ? "paused" : "ready";
      result.seconds = std::min<uint64_t>(stopwatch.elapsed(now) / 1000, UINT32_MAX);
      return result;
    }
    const bool focus = command.tool == VoiceTool::Pomodoro;
    const auto index = focus ? 0 : timers.voice_target(command);
    if (index >= Timers::capacity) return {VoiceStatus::InvalidState};
    auto &slot = timers.slots[index];
    auto &countdown = focus ? pomodoro.countdown : slot.clock;
    const int duration = focus ? pomodoro.duration() : slot.duration(prefs);
    if (verb == VoiceVerb::Reset) {
      if (focus) pomodoro.reset();
      else countdown = {};
    } else if ((verb == VoiceVerb::Start && (countdown.phase == Countdown::Ready || countdown.phase == Countdown::Finished)) ||
               (verb == VoiceVerb::Pause && countdown.phase == Countdown::Running && countdown.left(now)) ||
               (verb == VoiceVerb::Resume && countdown.phase == Countdown::Paused)) {
      countdown.toggle(now, command.seconds ? command.seconds : duration);
    } else if (verb != VoiceVerb::Status) {
      result.status = VoiceStatus::InvalidState;
    }
    constexpr const char *phases[] = {"ready", "running", "paused", "finished"};
    result.phase = phases[countdown.phase];
    result.seconds = countdown.seconds(now, focus ? pomodoro.duration() : duration);
    if (!focus && result.status == VoiceStatus::Applied) {
      timers.selected = index;
      if (verb == VoiceVerb::Start && (index || command.label || slot.label))
        slot.preset = command.seconds ? command.seconds : duration;
      slot.used = true;
      if (command.label) slot.label = command.label;
    }
    if (focus) {
      constexpr const char *stages[] = {"focus", "short_break", "long_break"};
      result.stage = stages[pomodoro.stage];
      result.round = pomodoro.round;
    }
    return result;
  }
  Menu::Page drawn_timer_page = Menu::Clock;
  uint64_t drawn_timer_seconds = 0;
  uint64_t drawn_stopwatch_at = 0;

  bool stopwatch_refresh(uint64_t now, bool dirty) const {
    return dirty || (stopwatch.running && now - drawn_stopwatch_at >= 250);
  }

  void stopwatch_reset_prompt() {
    if (!stopwatch.paused()) return;
    page = Menu::Stopwatch;
    row = 1;
    screen = Actions;
  }

  std::optional<uint64_t> timer_page_seconds(Menu::Page page, uint64_t now, const Prefs &prefs) const {
    switch (page) {
      case Menu::Stopwatch: return stopwatch.elapsed(now) / 1000;
      case Menu::Timer: {
        // Use a single running countdown as the display cadence, even for staggered starts.
        for (const auto &s : timers.slots)
          if (s.clock.phase == Countdown::Running) return s.clock.seconds(now, 0);
        const auto &s = timers.slots[timers.selected];
        return s.clock.seconds(now, s.duration(prefs));
      }
      case Menu::Pomodoro: return pomodoro.countdown.seconds(now, pomodoro.duration());
      default: return std::nullopt;
    }
  }
  bool timer_page_running(Menu::Page page) const {
    switch (page) {
      case Menu::Stopwatch: return stopwatch.running;
      case Menu::Timer: return std::any_of(timers.slots.begin(), timers.slots.end(),
          [](const auto &s) { return s.clock.phase == Countdown::Running; });
      case Menu::Pomodoro: return pomodoro.countdown.phase == Countdown::Running;
      default: return false;
    }
  }

  bool voice_diagnostics() const { return screen == VoiceHistory || screen == VoiceWake; }
  void about_key(Menu::Key key) {
    if (key == Menu::Select) row = (row + 1) % std::size(support_links);
    else { screen = SystemSettings; row = AboutEntry; }
  }

  bool voice_hints() const { return screen == VoiceTraining; }

  bool voice_keys_ready() const {
    return screen == VoiceSettings || screen == VoiceTrainingMenu || screen == VoiceTraining || screen == VoicePhrase;
  }

  bool voice_screen() const {
    return screen == VoiceSettings || screen == VoiceTrainingMenu || screen == VoiceTraining || screen == VoiceGuide ||
           screen == VoicePhrase || screen == VoiceMode || voice_diagnostics();
  }

  bool voice_key(Menu::Key key, uint32_t wake, bool has_next) {
    switch (screen) {
      case VoiceSettings:
        if (key == Menu::Back) screen = Closed;
        else if (key == Menu::Select) row = (row + 1) % VoiceRowCount;
        else if (row == TrainingEntry) { row = 0; screen = VoiceTrainingMenu; }
        else if (row == VoiceModeEntry) screen = VoiceMode;
        else if (row == VoiceGuideEntry || row == HistoryEntry) {
          screen = row == VoiceGuideEntry ? VoiceGuide : VoiceHistory;
          row = 0;
        }
        break;
      case VoiceTrainingMenu:
        if (key == Menu::Back) { row = TrainingEntry; screen = VoiceSettings; }
        else if (key == Menu::Select) row = (row + 1) % TrainingRowCount;
        else screen = row == ServerTrainingEntry ? VoiceTraining : VoicePhrase;
        break;
      case VoiceTraining:
        if (key == Menu::Back) screen = VoiceTrainingMenu;
        break;
      case VoiceGuide:
        if (key == Menu::Confirm) row = (row + 1) % voice_guide_pages;
        if (key == Menu::Back) { row = VoiceGuideEntry; screen = VoiceSettings; }
        break;
      case VoiceHistory:
        if (key == Menu::Back) {
          row = HistoryEntry;
          screen = VoiceSettings;
        } else if (key == Menu::Select) {
          row = has_next ? row + 1 : 0;
        } else if (wake) {
          selected_wake = wake;
          wake_replay_failed = false;
          screen = VoiceWake;
        }
        break;
      case VoiceWake:
        if (key == Menu::Confirm) return true;
        if (key == Menu::Back) screen = VoiceHistory;
        break;
      default: break;
    }
    return false;
  }

  bool link_screen() const {
    return screen == DisplaySettings || screen == SystemSettings || screen == ServerSettings ||
           screen == Connection || screen == Wifi || screen == Pairing || screen == GetServer || screen == ServerInfo;
  }
  static constexpr uint8_t pairing_guide_steps(bool usb, bool ble = false) { return usb || ble ? 3 : 1; }
  void next_pairing_guide(bool usb, bool ble = false) {
    pairing_guide_page = (pairing_guide_page + 1) % (pairing_guide_steps(usb, ble) + 1);
  }
  LinkAction link_key(Menu::Key key, bool paired = false) {
    if (key == Menu::Back) {
      if (screen == Connection || screen == DisplaySettings || screen == SystemSettings) screen = Closed;
      else if (screen == Wifi || screen == ServerSettings) {
        row = screen == Wifi ? WifiEntry : ServerSettingsEntry;
        screen = Connection;
      } else {
        row = screen == Pairing ? PairingEntry : screen == ServerInfo ? ServerEntry : DownloadEntry;
        screen = ServerSettings;
      }
    } else if (screen == ServerInfo) {
      if (key == Menu::Confirm) row = !row;
    } else if (screen != GetServer) {
      if (key == Menu::Select) {
        const int rows = screen == Connection ? int(ConnectionRowCount) :
                         screen == DisplaySettings ? int(DisplayRowCount) : screen == SystemSettings ? int(SystemRowCount) :
                         screen == ServerSettings ? int(ServerRowCount) : screen == Wifi ? int(WifiRowCount) :
                         paired ? int(PairingRowCount) : int(UnpairEntry);
        row = (row + 1) % rows;
      } else if (screen == Connection) {
        if (row == BleEntry) return LinkAction::SetupBle;
        if (row == WebEntry) return LinkAction::SetupDevice;
        screen = row == WifiEntry ? Wifi : ServerSettings;
        row = 0;
      } else if (screen == ServerSettings) {
        screen = row == PairingEntry ? Pairing : row == ServerEntry ? ServerInfo : GetServer;
        row = 0;
      } else if (screen == DisplaySettings) {
        screen = row == PagesEntry ? PageList : StatusBar;
        row = 0;
      } else if (screen == SystemSettings) {
        if (row == PowerEntry) return LinkAction::TogglePower;
        if (row == IntervalEntry) return LinkAction::CycleInterval;
        screen = row == UpdateEntry ? Firmware : About;
        row = 0;
      } else if (screen == Wifi) {
        constexpr LinkAction actions[] = {LinkAction::DisconnectWifi, LinkAction::ReconnectWifi, LinkAction::SetupWifi};
        static_assert(std::size(actions) == WifiRowCount);
        return actions[row];
      } else {
        if (row == UsbEntry) return LinkAction::PairUsb;
        if (row == PhoneEntry) return LinkAction::PairPhone;
        if (row == ManualPairingEntry) return LinkAction::PairManually;
        if (paired && row == UnpairEntry) return LinkAction::Unpair;
      }
    }
    return LinkAction::None;
  }

  bool finish_timers(uint64_t now) {
    bool timer_done = false;
    for (uint8_t i = 0; i < Timers::capacity; ++i) {
      if (!timers.slots[i].clock.finish(now)) continue;
      timer_done = true;
      queue_alert(Menu::Timer, i);
      if (page == Menu::Timer && timers.selected == i && (screen == Actions || screen == ConfirmTimer))
        screen = Closed;  // A changed list of actions must not inherit a pending selection.
    }
    const bool pomodoro_done = pomodoro.finish(now);
    if (pomodoro_done) queue_alert(Menu::Pomodoro);
    return timer_done || pomodoro_done;
  }
  Menu::Page take_alert(bool sounding) {
    if (sounding || !pending_count) return Menu::Clock;
    const auto next = pending_alerts[0];
    for (unsigned i = 1; i < pending_count; ++i) pending_alerts[i - 1] = pending_alerts[i];
    --pending_count;
    alert_slot = next.slot;
    return next.page;
  }

  bool timer_alert(bool ringing, uint32_t started, int alarm_minute) const {
    return ringing && alert_page != Menu::Clock && started == alert_started && alarm_minute == alert_minute;
  }

  void sync_alert(bool &ringing, uint32_t started, int alarm_minute, bool server) {
    if (alert_page == Menu::Clock) return;
    if (ringing) {
      // A scheduled alarm can take over even in the same millisecond. Resume this prompt after it.
      const bool replaced = !timer_alert(ringing, started, alarm_minute);
      if (!replaced && !server) return;
      if (!replaced) ringing = false;
      if (pending_count < pending_alerts.size()) {
        for (unsigned i = pending_count; i > 0; --i) pending_alerts[i] = pending_alerts[i - 1];
        pending_alerts[0] = {alert_page, alert_slot};
        ++pending_count;
      }
    }
    alert_page = Menu::Clock;
  }

  bool finish_preview(uint64_t now, bool sounding) {
    if (screen != AlarmPreview || (!sounding && now - preview_started < 5000)) return false;
    screen = preview_parent;
    return true;
  }

  enum TimerAction { ToggleTimer, ResetTimer, SetDuration, AddTimer, SetName, RemoveTimer };

  bool editing_world() const {
    return screen == WorldList || screen == CityActions || screen == PickRegion || screen == PickCity ||
           screen == MoveCity || screen == ConfirmCity;
  }

  WorldClock::List city_choices(const WorldClock &world) const {
    WorldClock::List choices;
    choices.fill(WorldClock::empty);
    unsigned i = 0;
    for (auto city : WorldClock::regions[region]) {
      const auto slot = world.zone_slot(city);
      if (slot == WorldClock::empty) choices[i++] = city;
      else if (slot == world_slot) choices[i++] = world.slots[slot];
    }
    return choices;
  }

  unsigned world_rows(const WorldClock &world) const {
    switch (screen) {
      case WorldList: return std::min<unsigned>(world.count + 1, WorldClock::capacity);
      case CityActions: return world.count > 1 ? 3 : 1;
      case PickRegion: return WorldClock::regions.size();
      case PickCity: {
        const auto choices = city_choices(world);
        return std::find(choices.begin(), choices.end(), WorldClock::empty) - choices.begin();
      }
      case MoveCity: return world.count;
      case ConfirmCity: return 1;
      default: return 3;
    }
  }

  void world_key(Menu::Key key, WorldClock &world) {
    if (key == Menu::Select) {
      row = (row + 1) % world_rows(world);
      return;
    }
    if (key == Menu::Back) {
      switch (screen) {
        case WorldList: screen = Actions; row = 0; break;
        case PickCity: screen = PickRegion; row = region; break;
        case MoveCity: screen = CityActions; row = 1; break;
        case ConfirmCity: screen = CityActions; row = 2; break;
        case PickRegion:
          if (world_slot < world.count) { screen = CityActions; row = 0; break; }
          [[fallthrough]];
        case CityActions: screen = WorldList; row = world_slot; break;
        default: screen = Closed; break;
      }
      return;
    }
    switch (screen) {
      case Actions:
        if (row == 0) screen = WorldList;
        else if (row == 1) world.date = !world.date;
        else world.difference = !world.difference;
        break;
      case WorldList:
        world_slot = row;
        screen = row == world.count ? PickRegion : CityActions;
        row = 0;
        break;
      case CityActions:
        screen = row == 0 ? PickRegion : row == 1 ? MoveCity : ConfirmCity;
        row = screen == MoveCity ? world_slot : 0;
        break;
      case PickRegion:
        region = row;
        row = 0;
        screen = PickCity;
        break;
      case PickCity:
        if (world.set(world_slot, city_choices(world)[row])) {
          row = world_slot;
          screen = WorldList;
        }
        break;
      case MoveCity:
        world.move(world_slot, row);
        screen = WorldList;
        break;
      case ConfirmCity:
        world.remove(world_slot);
        row = std::min<int>(world_slot, world.count - 1);
        screen = WorldList;
        break;
      default: break;
    }
  }

  TimerAction timer_action(unsigned index) const {
    if (!index) return ToggleTimer;
    const auto &clock = timers.slots[timers.selected].clock;
    if (index == 1) return clock.active() ? ResetTimer : SetDuration;
    if (clock.phase == Countdown::Finished) {
      if (index == 2) return ResetTimer;
      --index;
    }
    if (timers.count() == 1) return index == 2 ? AddTimer : SetName;
    return index == 2 ? SetName : RemoveTimer;
  }

  unsigned row_count() const {
    if (page == Menu::Timer) return timers.slots[timers.selected].clock.phase == Countdown::Finished ? 5 : 4;
    return 2;
  }
  const char *action_label(unsigned index, Language lang) const {
    if (page == Menu::Timer && index) {
      switch (timer_action(index)) {
        case ResetTimer: return localized(lang, "Reset", "重設", "リセット");
        case SetDuration: return localized(lang, "Set duration", "設定倒數時間", "時間を設定");
        case AddTimer: return add_label(lang);
        case SetName: return localized(lang, "Timer label", "設定倒數名稱", "タイマー名");
        default: return localized(lang, "Remove timer", "移除此組", "このタイマーを削除");
      }
    }
    if (index == 1 && page == Menu::Pomodoro && pomodoro.ready())
      return localized(lang, "Presets", "常用時間", "プリセット");
    if (index == 1) return localized(lang, "Reset", "重設", "リセット");
    const auto &countdown = page == Menu::Pomodoro ? pomodoro.countdown : timers.slots[timers.selected].clock;
    const bool running = page == Menu::Stopwatch ? stopwatch.running : countdown.phase == Countdown::Running;
    const bool paused = page == Menu::Stopwatch ? stopwatch.begun : countdown.phase == Countdown::Paused;
    if (running) return localized(lang, "Pause", "暫停", "一時停止");
    if (paused) return localized(lang, "Resume", "繼續", "再開");
    if (page == Menu::Pomodoro)
      return pomodoro.stage == Pomodoro::Focus ? localized(lang, "Start focus", "開始專注", "集中を開始")
                                               : localized(lang, "Start break", "開始休息", "休憩を開始");
    return localized(lang, "Start", "開始", "開始");
  }

  const char *add_label(Language lang) const {
    static constexpr const char *labels[][3] = {
      {"+ Add timer 1", "+ Add timer 2", "+ Add timer 3"},
      {"+ 新增計時器 1", "+ 新增計時器 2", "+ 新增計時器 3"},
      {"+ タイマー 1 を追加", "+ タイマー 2 を追加", "+ タイマー 3 を追加"}};
    return labels[int(lang)][std::min<int>(2, timers.vacant())];
  }

  void choose_time(uint8_t slot) {
    if (slot >= Timers::capacity || timers.slots[slot].clock.active()) return;
    draft_slot = slot;
    preset_row = 0;
    screen = PickPreset;
  }

  bool choosing_preset() const { return screen == PickPreset || screen == EditPresets; }
  bool editing_time() const { return screen == EditDuration || screen == EditTimerPreset || screen == EditFocus; }
  bool last_digit() const { return field == (screen == EditFocus ? 5 : 3); }

  unsigned preset_rows(const TimerPresets &presets) const {
    const bool focus = page == Menu::Pomodoro;
    const unsigned n = presets.count(focus);
    return screen == EditPresets ? n + (n < TimerPresets::capacity) : n + (focus ? 1 : 2);
  }

  bool reconcile_preset(const TimerPresets &presets) {
    if (preset_row < preset_rows(presets)) return true;
    preset_row = 0;
    return false;
  }

  void preset_key(Menu::Key key, uint64_t now, const Prefs &prefs, TimerPresets &presets) {
    const bool focus = page == Menu::Pomodoro;
    const auto count = presets.count(focus);
    if (!reconcile_preset(presets) && key != Menu::Back) return;
    if (key == Menu::Back) {
      if (screen == EditPresets) {
        screen = PickPreset;
        preset_row = focus ? 0 : preset_rows(presets) - 1;
      } else if (!focus && !timers.slots[draft_slot].used && timers.count() > 1) {
        screen = TimerList;
        row = Timers::capacity;
      } else {
        screen = Actions;
        row = 0;
      }
    } else if (key == Menu::Select) {
      preset_row = (preset_row + 1) % preset_rows(presets);
    } else if (screen == EditPresets) {
      field = 0;
      if (focus) {
        focus_draft = preset_row == count ? pomodoro.minutes : presets.profiles[preset_row];
        screen = EditFocus;
      } else {
        duration_draft = preset_row == count ? prefs.duration() : presets.seconds[preset_row];
        screen = EditTimerPreset;
      }
    } else if (preset_row == (focus ? 0 : preset_rows(presets) - 1)) {
      screen = EditPresets;
      preset_row = focus ? presets.selected : 0;
    } else if (focus) {
      if (!pomodoro.ready()) return;
      presets.selected = preset_row - 1;
      pomodoro.minutes = presets.profiles[presets.selected];
      pomodoro.countdown.toggle(now, pomodoro.duration());
      screen = Closed;
    } else if (!preset_row) {
      duration_draft = timers.slots[draft_slot].duration(prefs);
      field = 0;
      screen = EditDuration;
    } else {
      auto &slot = timers.slots[draft_slot];
      if (slot.clock.active()) return;
      timers.selected = draft_slot;
      slot.used = true;
      slot.preset = presets.seconds[preset_row - 1];
      slot.clock.toggle(now, slot.preset);
      screen = Closed;
    }
  }

  void edit_time_key(Menu::Key key, Prefs &prefs, TimerPresets &presets) {
    if (key == Menu::Back) {
      screen = screen == EditDuration ? PickPreset : EditPresets;
      return;
    }
    const bool focus = screen == EditFocus;
    if (key == Menu::Select) {
      constexpr int places[] = {600, 60, 10, 1};
      const int place = focus ? (field % 2 ? 1 : 10) : places[field];
      const int base = !focus && field == 2 ? 6 : 10;
      const int value = focus ? focus_draft[field / 2] : duration_draft;
      const int next = value + ((value / place + 1) % base == 0 ? 1 - base : 1) * place;
      if (focus) focus_draft[field / 2] = next;
      else duration_draft = next;
      return;
    }
    if (focus && field % 2 && !focus_draft[field / 2]) return;
    if (!last_digit()) { ++field; return; }
    if (focus) {
      presets.profiles[preset_row] = focus_draft;
      if (presets.selected == preset_row) pomodoro.minutes = focus_draft;
    } else if (!duration_draft) return;
    else if (screen == EditTimerPreset) presets.seconds[preset_row] = duration_draft;
    else {
      auto &slot = timers.slots[draft_slot];
      if (slot.clock.active()) return;
      timers.selected = draft_slot;
      slot.used = true;
      slot.clock = {};
      slot.preset = draft_slot == 0 ? 0 : duration_draft;
      if (draft_slot == 0) prefs.duration_seconds = duration_draft;
      screen = Actions;
      row = 0;
      return;
    }
    ++preset_row;  // First row is an action, not a saved duration.
    screen = PickPreset;
  }

  void timer_key(Menu::Key key, uint64_t now, Prefs &prefs) {
    auto &current = timers.slots[timers.selected];
    if (screen == TimerList) {
      if (key == Menu::Back) screen = Closed;
      else if (key == Menu::Select) row = timers.next_row(row);
      else if (row == Timers::capacity) choose_time(timers.vacant());
      else {
        timers.selected = row;
        row = 0;
        screen = Actions;
      }
    } else if (screen == TimerName) {
      if (key == Menu::Select) {
        do {
          draft_label = (draft_label + 1) % esphome::webclock::timer_labels.size();
        } while (!timers.label_available(draft_label));
      } else {
        if (key == Menu::Confirm) current.label = draft_label;
        row = 0;
        screen = Actions;
      }
    } else if (screen == ConfirmTimer) {
      if (key == Menu::Back) screen = Actions;
      else if (key == Menu::Confirm) {
        if (timer_action(row) == RemoveTimer) {
          current = {};
          for (uint8_t i = 0; i < Timers::capacity; ++i)
            if (timers.slots[i].used) { timers.selected = i; break; }
        } else current.clock = {};
        screen = Closed;
      }
    } else if (key == Menu::Back) {
      if (timers.count() == 1) screen = Closed;
      else { screen = TimerList; row = timers.selected; }
    } else if (key == Menu::Select) {
      row = (row + 1) % row_count();
    } else {
      switch (timer_action(row)) {
        case ToggleTimer:
          current.clock.toggle(now, current.duration(prefs));
          screen = Closed;
          break;
        case ResetTimer:
          if (current.clock.active()) screen = ConfirmTimer;
          else { current.clock = {}; screen = Closed; }
          break;
        case SetDuration: choose_time(timers.selected); break;
        case AddTimer: choose_time(timers.vacant()); break;
        case SetName: draft_label = current.label; screen = TimerName; break;
        case RemoveTimer: screen = ConfirmTimer; break;
      }
    }
  }

  bool key(const Menu &menu, Menu::Key key, uint64_t now, Prefs &prefs, ToolSettings &settings) {
    if (screen == CalendarMemos) {
      if (key == Menu::Select) {
        if (memo_pages > 1) memo_page = (memo_page + 1) % memo_pages;
      } else screen = Closed;
      return key != Menu::Confirm;  // Confirm opens the existing calendar preferences.
    }
    if (screen == AlarmPreview) {
      if (key == Menu::Confirm || key == Menu::Back) screen = preview_parent;
      return true;
    }
    if (screen == Closed) {
      if (key != Menu::Confirm) return false;
      if (!menu.active() && menu.page == Menu::Week) {
        screen = CalendarMemos;
        memo_page = memo_pages = 0;
        return true;
      }
      if (!menu.active() && menu.page == Menu::NextAlarms) {
        screen = AlarmActions;
        ++alarm_view;
        alarm_changed = false;
        row = ToggleAlarm;
        return true;
      }
      if (menu.active() || menu.page < Menu::World || menu.page > Menu::Pomodoro) return false;
      page = menu.page;
      screen = page == Menu::Timer && timers.count() > 1 ? TimerList : Actions;
      row = screen == TimerList ? timers.selected : 0;
      return true;
    }

    if (page == Menu::World && (screen == Actions || editing_world())) {
      world_key(key, settings.world);
      return true;
    }
    auto &presets = settings.presets;
    if (choosing_preset()) {
      preset_key(key, now, prefs, presets);
      return true;
    }
    if (editing_time()) {
      edit_time_key(key, prefs, presets);
      return true;
    }
    if (page == Menu::Timer && (screen == TimerList || screen == Actions || screen == TimerName || screen == ConfirmTimer)) {
      timer_key(key, now, prefs);
      return true;
    }
    if (key == Menu::Back) {
      screen = screen == Actions ? Closed : Actions;
      return true;
    }
    if (key == Menu::Select) {
      row = (row + 1) % row_count();
    } else {
      if (page == Menu::Stopwatch) {
        if (row == 0) stopwatch.toggle(now);
        else stopwatch.reset(now);
      } else if (page == Menu::Pomodoro) {
        if (row == 0) pomodoro.countdown.toggle(now, pomodoro.duration());
        else if (pomodoro.ready()) {
          preset_row = 0;
          screen = PickPreset;
          return true;
        } else pomodoro.reset();
      }
      screen = Closed;
    }
    return true;
  }

 private:
  struct Alert { Menu::Page page; uint8_t slot; };
  // One outstanding expiry per countdown, plus the independent Pomodoro.
  std::array<Alert, Timers::capacity + 1> pending_alerts{};
  unsigned pending_count = 0;
  void queue_alert(Menu::Page page, uint8_t slot = 0) {
    if (pending_count < pending_alerts.size()) pending_alerts[pending_count++] = {page, slot};
  }
};

inline Tools tools;
}  // namespace rlcd_tools
