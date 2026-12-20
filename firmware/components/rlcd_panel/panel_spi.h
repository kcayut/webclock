#pragma once
#include "esphome/components/spi/spi.h"
#include <driver/spi_master.h>
#include <cstring>

namespace esphome::rlcd_panel {

// The stock write-only SPI API logs errors but returns void. Keep the first
// error until the frame owner consumes it, even if the log queue is full.
class PanelSPI final : public spi::SPIDelegate {
 public:
  PanelSPI(spi_host_device_t bus, uint32_t rate, spi::SPIBitOrder order, spi::SPIMode mode, GPIOPin *cs)
      : SPIDelegate(rate, order, mode, cs) {
    spi_device_interface_config_t config{};
    config.mode = static_cast<uint8_t>(mode);
    config.clock_speed_hz = static_cast<int>(rate);
    config.spics_io_num = -1;
    config.queue_size = 1;
    config.flags = SPI_DEVICE_HALFDUPLEX | SPI_DEVICE_NO_DUMMY;
    if (order == spi::BIT_ORDER_LSB_FIRST) config.flags |= SPI_DEVICE_BIT_LSBFIRST;
    error_ = spi_bus_add_device(bus, &config, &handle_);
  }
  ~PanelSPI() override { if (handle_) spi_bus_remove_device(handle_); }
  static spi::SPIDelegate *inactive() { return NULL_DELEGATE; }
  bool is_ready() override { return handle_ != nullptr; }

  void begin_transaction() override {
    if (error_ != ESP_OK || !handle_) return;
    error_ = spi_device_acquire_bus(handle_, portMAX_DELAY);
    if (error_ != ESP_OK) return;
    acquired_ = true;
    SPIDelegate::begin_transaction();
  }

  void end_transaction() override {
    if (!acquired_) return;
    SPIDelegate::end_transaction();
    spi_device_release_bus(handle_);
    acquired_ = false;
  }

  uint8_t transfer(uint8_t data) override { write_array(&data, 1); return 0; }

  void write_array(const uint8_t *data, size_t size) override {
    if (!acquired_ || error_ != ESP_OK) return;
    spi_transaction_t tx{};
    tx.length = size * 8;
    if (size <= sizeof(tx.tx_data)) {
      tx.flags = SPI_TRANS_USE_TXDATA;
      std::memcpy(tx.tx_data, data, size);
    } else {
      tx.tx_buffer = data;
    }
    error_ = spi_device_polling_transmit(handle_, &tx);
  }

  esp_err_t take_error() {
    const auto code = error_;
    error_ = ESP_OK;
    return code;
  }

 private:
  spi_device_handle_t handle_{};
  esp_err_t error_{};
  bool acquired_{false};
};

}  // namespace esphome::rlcd_panel
