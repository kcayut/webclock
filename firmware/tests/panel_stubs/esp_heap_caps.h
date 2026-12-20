#pragma once
#include <cassert>
#include <cstdlib>
constexpr unsigned MALLOC_CAP_8BIT = 1, MALLOC_CAP_SPIRAM = 2;
inline bool psram_available = true;
inline void *heap_caps_malloc(size_t length, unsigned flags) {
  assert(length == 15000 && flags == (MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
  return psram_available ? std::malloc(length) : nullptr;
}
inline void heap_caps_free(void *data) { std::free(data); }
