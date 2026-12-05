#pragma once

#include <qrcode.h>
#include <string>

namespace rlcd_wifi {
template<class Display, class Color>
bool draw_qr(Display &display, Color ink, Color paper, const char *ssid, const std::string &password, int top) {
  const std::string payload = std::string("WIFI:T:WPA;S:") + ssid + ";P:" + password + ";;";
  struct Drawing {
    Display &display;
    Color ink, paper;
    int top;
  } drawing{display, ink, paper, top};
  esp_qrcode_config_t config{};
  config.max_qrcode_version = 4;
  config.qrcode_ecc_level = ESP_QRCODE_ECC_MED;
  config.user_data = &drawing;
  config.display_func_with_cb = [](esp_qrcode_handle_t qr, void *data) {
    auto &drawing = *static_cast<Drawing *>(data);
    const int size = esp_qrcode_get_size(qr);
    const int pixel = (269 - drawing.top) / (size + 8);
    const int outer = (size + 8) * pixel;
    const int left = (400 - outer) / 2;
    drawing.display.filled_rectangle(left, drawing.top, outer, outer, drawing.paper);
    for (int y = 0; y < size; ++y)
      for (int x = 0; x < size; ++x)
        if (esp_qrcode_get_module(qr, x, y))
          drawing.display.filled_rectangle(left + (x + 4) * pixel, drawing.top + (y + 4) * pixel,
                                           pixel, pixel, drawing.ink);
  };
  return esp_qrcode_generate(&config, payload.c_str()) == ESP_OK;
}
}  // namespace rlcd_wifi
