# 微雪 4.2 吋 RLCD 桌鐘韌體

適用於 Waveshare ESP32-S3-RLCD-4.2。主畫面橫向顯示 400 × 300 像素的時鐘，左上角用圖示顯示估算電量、Wi-Fi 與鬧鐘狀態。電池格數會隨端電壓、充電或負載改變。[原廠板型說明](https://docs.waveshare.com/ESP32-S3-RLCD-4.2)

板載 SHTC3 與 RTC 共用 I²C，溫濕度每分鐘取樣。各頁共用上方狀態列，可在「裝置設定 → 狀態列設定」調整。[狀態列設定](使用手冊.md#狀態列設定) · [原廠硬體配置](https://docs.waveshare.com/ESP32-ESPHome-Tutorials/Example-RLCD-Voice)

![400 × 300 橫向主畫面，依韌體字模繪製](home.png)

[本板使用手冊與八個畫面預覽](使用手冊.md) · [400 × 300 版面原始碼](screen.yaml) · [自訂音樂](AUDIO.md)

## USB 刷入

依[韌體環境說明](../README.md)準備 Python 環境。在專案根目錄執行以下命令，兩次密碼提示分別輸入本機專用的 OTA 與首次配網熱點密碼。以實際 USB 埠取代範例埠。

```sh
cp -n firmware/rlcd-clock/secrets.example.yaml firmware/rlcd-clock/secrets.yaml
read -rs 'WEBCLOCK_DESK_OTA_PASSWORD?輸入本機 OTA 密碼：'
read -rs 'WEBCLOCK_DESK_AP_PASSWORD?輸入本機熱點密碼（至少 8 字元）：'
export WEBCLOCK_DESK_OTA_PASSWORD WEBCLOCK_DESK_AP_PASSWORD
firmware/.venv/bin/esphome run firmware/rlcd-clock/clock.yaml --device /dev/cu.REPLACE_WITH_USB_PORT
```

首次開機使用英文。用 **BOOT** 翻到 **Device settings**，按 **KEY** 開選單後選 **Language** 更換語言。時鐘頁短按 **KEY** 可選 **Set time**，鬧鐘頁短按 **KEY** 可開啟鬧鐘設定。[各頁面的操作](使用手冊.md#切換頁面)

連線時透過 `WebClock-Setup` 或 USB 配網，依[RLCD 使用手冊](使用手冊.md#配網與-usb-配對)進行 USB 配對。後續 OTA 使用相同密碼與 YAML，將 USB 埠換成桌鐘的區網 IP。

## 操作與音樂

提示收起時，按 **KEY** 或 **BOOT** 會叫出提示。提示顯示期間，**KEY** 短按會開啟該頁設定或移到下一項，長按約 0.7 秒後放開可返回。**BOOT** 短按會翻頁或確認，停手 3 秒後提示收起。**PWR** 負責開關機，按住 **BOOT** 上電可進入下載模式。外接 ＋／●／× 三鍵可照原操作使用。

已啟用的每日鬧鐘可選「跳過下一次」、「恢復響鈴」或「取消鬧鈴」。響鈴時短按 **BOOT** 進入確認，再短按一次停止響鈴。

將自訂音樂存為 FAT32 microSD 根目錄的 `alarm.wav`，插卡並開機後即可作為鬧鈴。音檔格式、轉檔指令和內建提示音的啟用條件見[自訂鬧鈴說明](AUDIO.md)。

## 維護與移植

兩板共用 `core/desk.yaml` 的排程、按鍵、RTC、配對、離線同步。RLCD 使用自己的 [400 × 300 版面](screen.yaml)，EE04 使用 `views/classic-frame.yaml`。兩者共用按需重繪與跑馬燈。每款板在自己的 `clock.yaml` 指定顯示驅動、字級與三鍵接腳；音訊 package 提供 `mix_audio`，依本機響鈴狀態及服務端音量控制輸出。EE04 使用蜂鳴器，本板使用喇叭。兩款都由 `core/esp32s3.yaml` 載入相同分割表，升級後維持原有 NVS 與 OTA 位址。

若螢幕畫面上下顛倒，可將本板 `clock.yaml` 的 `display.rotation` 由 `0°` 改為 `180°`。

## 驗證

[八頁畫面預覽](screens.png)使用編譯後的字模、RLCD 繪圖程式和合成資料產生。固定介面使用 Noto Sans CJK TC Medium，行事曆和提醒使用依單色面板產生的 24 像素字模。[字型來源](https://github.com/notofonts/noto-cjk/tree/Sans2.004/Sans/OTF/TraditionalChinese) · [OFL 授權](../views/fonts/NotoSansTC-OFL.txt)

更新字型時，可用已安裝 Pillow 和 fontTools 的 Python 執行 `python3 firmware/rlcd-clock/make_fonts.py /path/to/NotoSansCJKtc-Medium.otf`，重新產生介面字型子集、提醒字模與字距表。

本板的 ST7305 驅動固定於已驗證的 Git 提交，首次編譯需要網路。實板驗收時，請核對螢幕方向、文字對比、SHTC3 讀值、溫濕度切換與重開機記憶、三個外接按鍵、配對後雙向同步、拔掉 USB 的電池電壓與離線響鈴，再測喇叭音量及停止操作。[微雪板級文件](https://docs.waveshare.com/ESP32-S3-RLCD-4.2) · [顯示驅動](https://github.com/kylehase/ESPHome-ST7305-RLCD/tree/5a3e9456c94e2eb85280c24e6c2e18b1f7e03406)
