#include "esphome/core/defines.h"
#ifdef USE_WEBCLOCK_MUSE
#include "local_alarm_store.h"
#include "alarm_history_store.h"
#include "ble_settings.h"
#include "esphome/core/hal.h"
#include "esphome/core/log.h"
#include <mbedtls/platform_util.h>
#include <nvs.h>

namespace esphome::webclock::local {
namespace {
constexpr const char *TAG = "local_alarms";
constexpr size_t MAX_BOOK = 8192;
constexpr const char *BOOK = "slots_v1", *KEY = "app_key", *FIRED = "fired";

struct Storage {
  nvs_handle_t handle{};
  const bool ok = nvs_open_from_partition("webclock", "local_bells", NVS_READWRITE, &handle) == ESP_OK;
  ~Storage() { if (ok) nvs_close(handle); }
  bool put(const char *name, const void *bytes, size_t size) {
    return ok && nvs_set_blob(handle, name, bytes, size) == ESP_OK && nvs_commit(handle) == ESP_OK;
  }
};
}  // namespace

void Store::setup(bool mounted, const std::string &scope) {
  if (!mounted) return;
  scope_ = scope;
  Storage storage;
  if (!storage.ok) return;
  int64_t marker = 0;
  const auto fired = nvs_get_i64(storage.handle, FIRED, &marker);
  if (fired != ESP_OK && fired != ESP_ERR_NVS_NOT_FOUND) return;
  if (!load_history(storage.handle, "fires_v2", rings.history, marker))
    ESP_LOGE(TAG, "Local alarm history unavailable, using last minute only");
  size_t size = 0;
  const auto err = nvs_get_blob(storage.handle, BOOK, nullptr, &size);
  if (err == ESP_ERR_NVS_NOT_FOUND) { ready_ = true; return; }
  // A corrupt or unreadable book is never interpreted as eight deletions.
  if (err != ESP_OK || !size || size > MAX_BOOK) return;
  std::string data(size, '\0');
  JsonDocument doc;
  Book restored;
  if (nvs_get_blob(storage.handle, BOOK, data.data(), &size) != ESP_OK ||
      deserializeJson(doc, data) || !restored.restore(doc)) return;
  book_ = std::move(restored);
  ready_ = true;
}

bool Store::remove(size_t index, uint32_t rev) {
  auto next = std::make_unique<Book>(book_);
  if (!next->remove(index, rev) || !save(*next)) return false;
  rings.voices[index].delay = 0;
  return true;
}

bool Store::adjust(size_t index, uint32_t rev, int minute, bool enabled, bool create) {
  auto next = std::make_unique<Book>(book_);
  return next->adjust(index, rev, minute, enabled, create) && (*next == book_ || save(*next));
}

bool Store::save(const Book &candidate) {
  if (!ready_) return false;
  JsonDocument doc;
  candidate.encode(doc, true);
  std::string encoded;
  if (doc.overflowed() || serializeJson(doc, encoded) != measureJson(doc) || encoded.size() > MAX_BOOK) return false;
  Storage storage;
  if (!storage.put(BOOK, encoded.data(), encoded.size())) return false;
  std::lock_guard lock(mutex_);
  book_ = candidate;
  return true;
}

bool Store::record() {
  Storage storage;
  const bool ok = storage.ok && save_history(storage.handle, "fires_v2", rings.history, FIRED);
  if (!ok) ESP_LOGE(TAG, "Could not save local alarm occurrence");
  return ok;
}

void Store::start_radio() {
  if (!ready_) ESP_LOGE(TAG, "Local alarm storage unavailable");
  Storage storage;
  if (!storage.ok) return;
  uint8_t key[32]{};
  size_t size = sizeof(key);
  if (nvs_get_blob(storage.handle, KEY, key, &size) == ESP_OK && size == sizeof(key)) {
    paired_ = true;
    if (!ble::set_alarm_key(key)) ESP_LOGW(TAG, "BLE alarm service unavailable");
  }
  mbedtls_platform_zeroize(key, sizeof(key));
}

bool Store::authorize(const uint8_t *key) {
  if (!key) return forget(false);
  if (!ready_ || retiring_) return false;
  Storage storage;
  if (!storage.put(KEY, key, 32)) return false;
  paired_ = true;
  return ble::set_alarm_key(key);
}

bool Store::forget(bool from_app) {
  Storage storage;
  if (!storage.ok) return false;
  const auto error = nvs_erase_key(storage.handle, KEY);
  if (error != ESP_ERR_NVS_NOT_FOUND && (error != ESP_OK || nvs_commit(storage.handle) != ESP_OK)) return false;
  paired_ = false;
  // The old peer may read only the final encrypted receipt.
  retiring_ = from_app;
  retired_at_ = millis();
  if (!from_app) ble::set_alarm_key(nullptr);
  return true;
}

bool Store::rebind() {
  if (!rebind_required()) return false;
  auto next = book_;
  next.scope.clear();
  for (auto &slot : next.slots) {
    if (slot.rev == MAX_REV) return false;
    ++slot.rev;
    slot.base = {};
    slot.server_rev = 0;
    slot.server_replaced = slot.conflict = false;
    slot.pending = !slot.value.empty();
  }
  return save(next);
}

bool Store::active() const { return ble::alarm_active(); }

std::unique_ptr<Book> Store::snapshot() {
  std::lock_guard lock(mutex_);
  if (!ready_ || scope_.empty() || rebind_required() || reply_) return {};
  return std::make_unique<Book>(book_);
}

void Store::deliver(std::unique_ptr<Book> sent, JsonDocument &&response) {
  std::lock_guard lock(mutex_);
  reply_.reset(new Reply{std::move(sent), std::move(response)});
  delivered_ = true;
}

std::string Store::command(const std::string &body, bool &sync, bool &changed) {
  JsonDocument request;
  if (!paired_ || deserializeJson(request, body) || !request.is<JsonObject>()) return R"({"status":"invalid"})";
  if (request["op"] == "unlink" && request.size() == 1)
    return forget(true) ? R"({"status":"ok"})" : R"({"status":"storage"})";
  if (!ready_) return R"({"status":"storage"})";
  const char *status = "ok";
  if (request["op"] != "list" || request.size() != 1) {
    auto next = book_;
    status = next.edit(request.as<JsonObjectConst>(), linked());
    if (next != book_) {
      if (!save(next)) status = "storage";
      else { changed = true; sync = true; }
    }
  }
  JsonDocument response;
  response["status"] = status;
  if (rebind_required()) response["rebind"] = true;
  book_.encode(response, false, linked());
  std::string json;
  if (response.overflowed() || serializeJson(response, json) != measureJson(response))
    return R"({"status":"storage"})";
  return json;
}

bool Store::poll(uint32_t now, bool allowed, bool revoked, bool &sync) {
  bool changed = false;
  if (retiring_ && now - retired_at_ >= 5000) {
    ble::set_alarm_key(nullptr);
    retiring_ = false;
  }
  if (delivered_.exchange(false)) {
    std::unique_ptr<Reply> reply;
    {
      std::lock_guard lock(mutex_);
      reply = std::move(reply_);
    }
    if (allowed && reply) {
      auto next = book_;
      if (next.reconcile(*reply->sent, reply->payload)) {
        next.scope = scope_;
        if (next != book_ && save(next)) {
          changed = true;
          for (auto &slot : book_.slots) if (slot.pending && !slot.conflict) sync = true;
        }
      }
    }
  }
  if (revoked && linked() && (!revoke_retry_at_ || int32_t(now - revoke_retry_at_) >= 0)) {
    // A server is only a mirror. Retain the clock's own schedules, remove
    // its sync metadata and never silently export to a different account.
    auto next = book_;
    next.scope.assign(64, '-');
    for (auto &slot : next.slots) {
      slot.server_replaced = slot.conflict = false;
      slot.base = {};
      slot.pending = !slot.value.empty();
      slot.server_rev = 0;
      if (slot.rev < MAX_REV) ++slot.rev;
    }
    if (save(next)) {
      changed = true;
      revoke_retry_at_ = 0;
    } else {
      // Don't hammer a full or failing flash partition every 16 ms.
      revoke_retry_at_ = now + 30000;
    }
  }
  uint32_t ticket;
  std::string body;
  if (paired_ && ble::take_alarm_request(body, ticket))
    ble::reply_alarm(ticket, command(body, sync, changed));
  return changed;
}
}  // namespace esphome::webclock::local
#endif
