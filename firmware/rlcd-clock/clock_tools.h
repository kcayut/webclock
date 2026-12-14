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
#include <optional>

namespace rlcd_tools {

using deskclock::Language;
using deskclock::Menu;

inline int daily_alarm_value(int saved, int legacy) {
  if (deskclock::Editor::valid(saved)) return saved;
  return deskclock::Editor::valid(legacy) ? legacy : 420;
}

inline esphome::webclock::AlarmOccurrence next_desk_alarm(int value, int skip, int last_minute, int64_t now,
                                                          esphome::webclock::AlarmOccurrence remote, int server_skip_minute = 0) {
  if (now <= 0) return {};
  auto local = deskclock::next_daily_alarm(value, skip, now);
  while (local && (local / 60 == last_minute || local / 60 == server_skip_minute))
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

inline const char *localized(Language lang, const char *english, const char *chinese, const char *japanese) {
  return lang == Language::TraditionalChinese ? chinese : lang == Language::Japanese ? japanese : english;
}

struct City {
  const char *english, *chinese, *japanese;
  int offset;
  enum Season { Fixed, Europe, NorthAmerica } season = Fixed;

  const char *name(Language lang) const { return localized(lang, english, chinese, japanese); }

  int utc_offset(int64_t utc) const {
    using namespace std::chrono;
    if (season == Fixed) return offset;
    const sys_seconds instant{seconds{utc}};
    const auto year = year_month_day{floor<days>(instant)}.year();
    if (season == Europe) {
      const auto start = sys_days{year / March / Sunday[last]} + hours{1};
      const auto end = sys_days{year / October / Sunday[last]} + hours{1};
      return offset + (instant >= start && instant < end);
    }
    const auto start = sys_days{year / March / Sunday[2]} + hours{2 - offset};
    const auto end = sys_days{year / November / Sunday[1]} + hours{1 - offset};
    return offset + (instant >= start && instant < end);
  }
};

// City indices are saved in preferences. Append new cities without reordering this table.
// shortcut: bundled DST rules for these cities, replace with time-zone updates if rules change.
inline constexpr std::array cities{
    City{"Taipei", "台北", "台北", 8}, City{"Tokyo", "東京", "東京", 9},
    City{"Seoul", "首爾", "ソウル", 9}, City{"Singapore", "新加坡", "シンガポール", 8},
    City{"London", "倫敦", "ロンドン", 0, City::Europe},
    City{"Paris", "巴黎", "パリ", 1, City::Europe},
    City{"New York", "紐約", "ニューヨーク", -5, City::NorthAmerica},
    City{"Los Angeles", "洛杉磯", "ロサンゼルス", -8, City::NorthAmerica},
    City{"UTC", "UTC", "UTC", 0}};

struct Prefs {
  static constexpr int MaxDuration = esphome::webclock::voice_timer_max_seconds;
  std::array<uint8_t, 3> city_indices{1, 4, 6};
  uint16_t duration_seconds = 300;

  uint8_t city_index(size_t slot) const {
    return city_indices[slot] < cities.size() ? city_indices[slot] : Prefs{}.city_indices[slot];
  }
  int duration() const {
    return duration_seconds && duration_seconds <= MaxDuration ? duration_seconds : 300;
  }
};

struct Stopwatch {
  uint64_t saved = 0, started = 0;
  bool running = false, begun = false;

  uint64_t elapsed(uint64_t now) const { return saved + (running ? now - started : 0); }
  void toggle(uint64_t now) {
    if (running) saved = elapsed(now);
    else { started = now; begun = true; }
    running = !running;
  }
};

struct Countdown {
  enum Phase { Ready, Running, Paused, Finished };
  Phase phase = Ready;
  uint64_t remaining = 0, started = 0;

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
    if (phase != Paused) remaining = duration * 1000;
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

struct Pomodoro {
  enum Stage { Focus, ShortBreak, LongBreak };
  static constexpr int Rounds = 4;
  Stage stage = Focus;
  int round = 1;
  Countdown countdown;

  int duration() const {
    if (stage == Focus) return 25 * 60;
    return (stage == ShortBreak ? 5 : 15) * 60;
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

struct ServerClock {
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
    return applied && connected && now - updated < 90000;
  }
};

inline ServerClock server_clock;
inline esphome::webclock::WifiIcon wifi_icon;

struct Tools {
  enum Screen {
    Closed, Actions, PickCity, EditDuration, GetServer, AlarmActions, AlarmPreview, RemoteAlarms,
    StatusBar, Connection, Wifi, Pairing, LanguageSettings, ServerTime, PageList, PageVisibility, CalendarMemos,
    VoiceSettings, VoiceGuide, VoiceServer, VoiceHistory, VoiceWake, VoicePhrase, VoiceMode, About
  };
  enum AlarmRow { ToggleAlarm, EditAlarm, TestAlarm, RingDuration, RemoteAlarmEntry, MuteAlarms, AlarmRowCount };
  enum StatusRow { BatteryStatus, WifiStatus, EnvironmentStatus, AlarmStatus, StatusRowCount };
  enum ConnectionRow { BleEntry, WifiEntry, PairingEntry, DownloadEntry, WebEntry, ConnectionRowCount };
  enum VoiceRow { VoiceModeEntry, WakePhraseEntry, StopPhraseEntry, VoiceGuideEntry, ServerEntry, HistoryEntry, VoiceWebEntry, VoiceRowCount };
  static constexpr int voice_guide_pages = 3;
  enum WifiRow { DisconnectEntry, ReconnectEntry, SetupWifiEntry, WifiRowCount };
  enum PairingRow { UsbEntry, PhoneEntry, ManualPairingEntry, UnpairEntry, PairingRowCount };
  enum class LinkAction { None, DisconnectWifi, ReconnectWifi, SetupWifi, SetupBle, SetupDevice, PairUsb, PairPhone, PairManually, Unpair };
  Screen screen = Closed;
  Menu::Page page = Menu::World;
  Menu::Page visibility_page = Menu::Clock;
  uint8_t row = 0, field = 0, selected_city = 0;
  uint8_t pairing_guide_page = 0;
  uint32_t sync_requested = 0;
  bool sync_feedback(uint32_t now) const { return sync_requested && now - sync_requested < 2500; }
  size_t memo_page = 0;
  std::string remote_alarm_id;
  uint32_t selected_wake = 0;
  bool wake_replay_failed = false;
  int duration_draft = 0;
  Menu::Page alert_page = Menu::Clock;
  uint32_t alert_started = 0;
  uint64_t preview_started = 0;
  Stopwatch stopwatch;
  Countdown timer;
  Pomodoro pomodoro;

  bool has_timer_progress() const {
    return stopwatch.begun || timer.phase == Countdown::Running || timer.phase == Countdown::Paused ||
        pomodoro.countdown.phase != Countdown::Ready || pomodoro.round != 1 || pomodoro.stage != Pomodoro::Focus;
  }

  esphome::webclock::VoiceResult voice_action(const esphome::webclock::VoiceCommand &command, uint64_t now,
                                             const Prefs &prefs) {
    using namespace esphome::webclock;
    VoiceResult result{VoiceStatus::Applied};
    const auto verb = command.verb;
    if (command.tool == VoiceTool::Stopwatch) {
      if (verb == VoiceVerb::Reset) stopwatch = {};
      else if ((verb == VoiceVerb::Start && !stopwatch.begun) || (verb == VoiceVerb::Pause && stopwatch.running) ||
               (verb == VoiceVerb::Resume && stopwatch.begun && !stopwatch.running)) stopwatch.toggle(now);
      else if (verb != VoiceVerb::Status) result.status = VoiceStatus::InvalidState;
      result.phase = stopwatch.running ? "running" : stopwatch.begun ? "paused" : "ready";
      result.seconds = std::min<uint64_t>(stopwatch.elapsed(now) / 1000, UINT32_MAX);
      return result;
    }
    const bool focus = command.tool == VoiceTool::Pomodoro;
    auto &countdown = focus ? pomodoro.countdown : timer;
    const int duration = focus ? pomodoro.duration() : prefs.duration();
    if (verb == VoiceVerb::Reset) {
      if (focus) pomodoro = {};
      else timer = {};
    } else if ((verb == VoiceVerb::Start && (countdown.phase == Countdown::Ready || countdown.phase == Countdown::Finished)) ||
               (verb == VoiceVerb::Pause && countdown.phase == Countdown::Running && countdown.left(now)) ||
               (verb == VoiceVerb::Resume && countdown.phase == Countdown::Paused)) {
      countdown.toggle(now, command.seconds ? command.seconds : duration);
    } else if (verb != VoiceVerb::Status) {
      result.status = VoiceStatus::InvalidState;
    }
    constexpr const char *phases[] = {"ready", "running", "paused", "finished"};
    result.phase = phases[countdown.phase];
    result.seconds = countdown.seconds(now, focus ? pomodoro.duration() : prefs.duration());
    if (focus) {
      constexpr const char *stages[] = {"focus", "short_break", "long_break"};
      result.stage = stages[pomodoro.stage];
      result.round = pomodoro.round;
    }
    return result;
  }
  Menu::Page drawn_timer_page = Menu::Clock;
  uint64_t drawn_timer_seconds = 0;

  std::optional<uint64_t> timer_page_seconds(Menu::Page page, uint64_t now, const Prefs &prefs) const {
    switch (page) {
      case Menu::Stopwatch: return stopwatch.elapsed(now) / 1000;
      case Menu::Timer: return timer.seconds(now, prefs.duration());
      case Menu::Pomodoro: return pomodoro.countdown.seconds(now, pomodoro.duration());
      default: return std::nullopt;
    }
  }
  bool timer_page_running(Menu::Page page) const {
    switch (page) {
      case Menu::Stopwatch: return stopwatch.running;
      case Menu::Timer: return timer.phase == Countdown::Running;
      case Menu::Pomodoro: return pomodoro.countdown.phase == Countdown::Running;
      default: return false;
    }
  }

  bool voice_diagnostics() const { return screen == VoiceHistory || screen == VoiceWake; }
  void about_key(Menu::Key key) {
    if (key == Menu::Select) row = (row + 1) % std::size(support_links);
    else screen = Closed;
  }

  bool voice_screen() const {
    return screen == VoiceSettings || screen == VoiceGuide || screen == VoiceServer ||
           screen == VoicePhrase || screen == VoiceMode || voice_diagnostics();
  }

  bool voice_key(Menu::Key key, uint32_t wake, bool has_next) {
    switch (screen) {
      case VoiceSettings:
        if (key == Menu::Back) screen = Closed;
        else if (key == Menu::Select) row = (row + 1) % VoiceRowCount;
        else if (row == WakePhraseEntry || row == StopPhraseEntry) screen = VoicePhrase;
        else if (row == VoiceModeEntry) screen = VoiceMode;
        else if (row != VoiceWebEntry) {
          screen = row == VoiceGuideEntry ? VoiceGuide : row == HistoryEntry ? VoiceHistory : VoiceServer;
          row = 0;
        }
        break;
      case VoiceGuide:
        if (key == Menu::Confirm) row = (row + 1) % voice_guide_pages;
        if (key == Menu::Back) { row = VoiceGuideEntry; screen = VoiceSettings; }
        break;
      case VoiceServer:
        if (key == Menu::Back) { row = ServerEntry; screen = VoiceSettings; }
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
    return screen == Connection || screen == Wifi || screen == Pairing || screen == GetServer;
  }
  static constexpr uint8_t pairing_guide_steps(bool usb, bool ble = false) { return usb || ble ? 3 : 1; }
  void next_pairing_guide(bool usb, bool ble = false) {
    pairing_guide_page = (pairing_guide_page + 1) % (pairing_guide_steps(usb, ble) + 1);
  }
  LinkAction link_key(Menu::Key key, bool paired = false) {
    if (key == Menu::Back) {
      if (screen == Connection) screen = Closed;
      else {
        row = screen == Wifi ? WifiEntry : screen == Pairing ? PairingEntry : DownloadEntry;
        screen = Connection;
      }
    } else if (screen != GetServer) {
      if (key == Menu::Select) {
        const int rows = screen == Connection ? int(ConnectionRowCount) :
                         screen == Wifi ? int(WifiRowCount) : paired ? int(PairingRowCount) : int(UnpairEntry);
        row = (row + 1) % rows;
      } else if (screen == Connection) {
        if (row == BleEntry) return LinkAction::SetupBle;
        if (row == WebEntry) return LinkAction::SetupDevice;
        static constexpr Screen entries[] = {Connection, Wifi, Pairing, GetServer};
        screen = entries[row];
        row = 0;
      } else if (screen == Wifi) {
        constexpr LinkAction actions[] = {LinkAction::DisconnectWifi, LinkAction::ReconnectWifi, LinkAction::SetupWifi};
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
    const bool timer_done = timer.finish(now);
    const bool pomodoro_done = pomodoro.finish(now);
    if (timer_done) queue_alert(Menu::Timer);
    if (pomodoro_done) queue_alert(Menu::Pomodoro);
    return timer_done || pomodoro_done;
  }
  Menu::Page take_alert(bool sounding) {
    if (sounding) return Menu::Clock;
    const auto next = pending_alerts[0];
    pending_alerts[0] = pending_alerts[1];
    pending_alerts[1] = Menu::Clock;
    return next;
  }

  size_t remote_alarm_index(const std::vector<esphome::webclock::Schedule> &rows) const {
    return std::find_if(rows.begin(), rows.end(), [&](const auto &row) { return row.id == remote_alarm_id; }) -
           rows.begin();
  }

  bool finish_preview(uint64_t now, bool sounding) {
    if (screen != AlarmPreview || (!sounding && now - preview_started < 5000)) return false;
    screen = AlarmActions;
    return true;
  }

  unsigned row_count() const {
    if (page == Menu::World) return 3;
    return page == Menu::Timer && (timer.phase == Countdown::Ready || timer.phase == Countdown::Finished) ? 3 : 2;
  }
  const char *action_label(unsigned index, const Prefs &prefs, Language lang) const {
    if (page == Menu::World) return cities[prefs.city_index(index)].name(lang);
    if (index == 1) return localized(lang, "Reset", "重設", "リセット");
    if (index == 2) return localized(lang, "Set duration", "設定時間", "時間設定");
    const auto &countdown = page == Menu::Pomodoro ? pomodoro.countdown : timer;
    const bool running = page == Menu::Stopwatch ? stopwatch.running : countdown.phase == Countdown::Running;
    const bool paused = page == Menu::Stopwatch ? stopwatch.saved > 0 : countdown.phase == Countdown::Paused;
    if (running) return localized(lang, "Pause", "暫停", "一時停止");
    if (paused) return localized(lang, "Resume", "繼續", "再開");
    if (page == Menu::Pomodoro)
      return pomodoro.stage == Pomodoro::Focus ? localized(lang, "Start focus", "開始專注", "集中を開始")
                                               : localized(lang, "Start break", "開始休息", "休憩を開始");
    return localized(lang, "Start", "開始", "開始");
  }

  bool key(const Menu &menu, Menu::Key key, uint64_t now, Prefs &prefs, bool (*toggle_alarm)() = nullptr) {
    if (screen == CalendarMemos) {
      if (key == Menu::Select) ++memo_page;
      else screen = Closed;
      return key != Menu::Confirm;  // Confirm opens the existing calendar preferences.
    }
    if (screen == AlarmPreview) {
      if (key == Menu::Confirm || key == Menu::Back) screen = AlarmActions;
      return true;
    }
    if (screen == AlarmActions) {
      if (key == Menu::Back) screen = Closed;
      else if (key == Menu::Select) row = (row + 1) % AlarmRowCount;
      else if (row == ToggleAlarm) {
        if (toggle_alarm && toggle_alarm()) screen = Closed;
      } else if (row == EditAlarm) {
        screen = Closed;
        return false;  // The desk clock opens its existing daily alarm editor.
      } else if (row == TestAlarm) {
        preview_started = now;
        screen = AlarmPreview;
      }
      return true;
    }
    if (screen == Closed) {
      if (key != Menu::Confirm) return false;
      if (!menu.active() && menu.page == Menu::Week) {
        screen = CalendarMemos;
        memo_page = 0;
        return true;
      }
      if (!menu.active() && menu.page == Menu::NextAlarms) {
        screen = AlarmActions;
        row = ToggleAlarm;
        return true;
      }
      if (menu.active() || menu.page < Menu::World || menu.page > Menu::Pomodoro) return false;
      page = menu.page;
      screen = Actions;
      row = 0;
      return true;
    }

    if (key == Menu::Back) {
      screen = screen == Actions ? Closed : Actions;
      return true;
    }
    if (screen == PickCity) {
      if (key == Menu::Confirm) {
        prefs.city_indices[row] = selected_city;
        screen = Actions;
      } else {
        bool duplicate;
        do {
          selected_city = (selected_city + 1) % cities.size();
          duplicate = false;
          for (size_t slot = 0; slot < prefs.city_indices.size(); ++slot)
            duplicate |= slot != row && prefs.city_index(slot) == selected_city;
        } while (duplicate);
      }
    } else if (screen == EditDuration) {
      if (key == Menu::Select) {
        constexpr int places[] = {600, 60, 10, 1};
        const int place = places[field], base = field == 2 ? 6 : 10;
        duration_draft += ((duration_draft / place + 1) % base == 0 ? 1 - base : 1) * place;
      } else if (field < 3) {
        ++field;
      } else if (duration_draft > 0) {
        prefs.duration_seconds = duration_draft;
        timer = {};
        screen = Actions;
        row = 0;
      }
    } else if (key == Menu::Select) {
      row = (row + 1) % row_count();
    } else if (page == Menu::World) {
      selected_city = prefs.city_index(row);
      screen = PickCity;
    } else if (row == 2) {
      duration_draft = prefs.duration();
      field = 0;
      screen = EditDuration;
    } else {
      if (page == Menu::Stopwatch) {
        if (row == 0) stopwatch.toggle(now);
        else stopwatch = {};
      } else if (page == Menu::Pomodoro) {
        if (row == 0) pomodoro.countdown.toggle(now, pomodoro.duration());
        else pomodoro = {};
      } else {
        if (row == 0) timer.toggle(now, prefs.duration());
        else timer = {};
      }
      screen = Closed;
    }
    return true;
  }

 private:
  std::array<Menu::Page, 2> pending_alerts{Menu::Clock, Menu::Clock};
  void queue_alert(Menu::Page alert) {
    if (pending_alerts[0] == Menu::Clock) pending_alerts[0] = alert;
    else if (pending_alerts[0] != alert) pending_alerts[1] = alert;
  }
};

inline Tools tools;
}  // namespace rlcd_tools
