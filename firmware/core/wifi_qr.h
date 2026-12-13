#pragma once

#include <esp_log.h>
#include <qrcode.h>
#include <string>

namespace rlcd_wifi {
// The encoder logs the entire payload at INFO, including the one-time setup key.
static_assert(CONFIG_LOG_MAXIMUM_LEVEL < ESP_LOG_INFO, "QR setup requires ESP-IDF INFO logs compiled out");

template<class Display, class Color>
bool draw_qr(Display &display, Color ink, Color paper, const std::string &payload, int center, int top, int width,
             int max_version = 4) {
  struct Drawing {
    Display &display;
    Color ink, paper;
    int center, top, width;
  } drawing{display, ink, paper, center, top, width};
  esp_qrcode_config_t config{};
  config.max_qrcode_version = max_version;
  config.qrcode_ecc_level = ESP_QRCODE_ECC_MED;
  config.user_data = &drawing;
  config.display_func_with_cb = [](esp_qrcode_handle_t qr, void *data) {
    auto &drawing = *static_cast<Drawing *>(data);
    const int size = esp_qrcode_get_size(qr);
    const int pixel = drawing.width / (size + 8);
    const int outer = (size + 8) * pixel;
    const int left = drawing.center - (outer + 1) / 2;
    drawing.display.filled_rectangle(left, drawing.top, outer, outer, drawing.paper);
    for (int y = 0; y < size; ++y)
      for (int x = 0; x < size; ++x)
        if (esp_qrcode_get_module(qr, x, y))
          drawing.display.filled_rectangle(left + (x + 4) * pixel, drawing.top + (y + 4) * pixel,
                                           pixel, pixel, drawing.ink);
  };
  return esp_qrcode_generate(&config, payload.c_str()) == ESP_OK;
}

inline std::string wifi_payload(const char *ssid, const std::string &password) {
  return std::string("WIFI:T:WPA;S:") + ssid + ";P:" + password + ";;";
}
}  // namespace rlcd_wifi
