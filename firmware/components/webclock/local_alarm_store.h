#pragma once

#include "local_alarms.h"
#include <atomic>
#include <memory>
#include <mutex>

namespace esphome::webclock::local {

class Store {
 public:
  void setup(bool mounted, const std::string &scope);
  void start_radio();
  bool authorize(const uint8_t *key);
  bool storage_ready() const { return ready_; }
  bool paired() const { return paired_; }
  bool rebind_required() const { return ready_ && !scope_.empty() && !book_.scope.empty() && scope_ != book_.scope; }
  bool rebind();
  bool linked() const { return ready_ && !scope_.empty() && scope_ == book_.scope; }
  bool active() const;
  const Book &book() const { return book_; }
  Rings rings;
  uint32_t duration{600000};

  // Only the main task reads or applies live alarms. The network worker
  // exchanges immutable snapshots and never blocks ringing on an HTTP call.
  std::unique_ptr<Book> snapshot();
  void deliver(std::unique_ptr<Book> sent, JsonDocument &&response);
  bool poll(uint32_t now, bool allowed, bool revoked, bool &sync);
  bool record();
  bool remove(size_t index, uint32_t rev);
  bool adjust(size_t index, uint32_t rev, int minute, bool enabled, bool create);

 private:
  struct Reply {
    std::unique_ptr<Book> sent;
    JsonDocument payload;
  };
  bool save(const Book &candidate);
  bool forget(bool from_app);
  std::string command(const std::string &body, bool &sync, bool &changed);
  Book book_;
  std::string scope_;
  std::mutex mutex_;
  std::unique_ptr<Reply> reply_;
  std::atomic<bool> delivered_{false};
  bool ready_{false}, paired_{false}, retiring_{false};
  uint32_t retired_at_{0};
  uint32_t revoke_retry_at_{0};
};

}  // namespace esphome::webclock::local
