# 微雪 4.2 吋 RLCD 桌鐘韌體

適用於 Waveshare ESP32-S3-RLCD-4.2。主畫面橫向顯示 400 × 300 像素的時鐘。各頁的電池、Wi-Fi 和溫濕度共用上方狀態列。電池格數會隨端電壓、充電或負載改變。[原廠板型說明](https://docs.waveshare.com/ESP32-S3-RLCD-4.2)

板載 SHTC3 與 RTC 共用 I²C，溫濕度在完整模式每分鐘取樣，平衡模式每 5 分鐘取樣。參見[電源模式與同步間隔](使用手冊.md#電源模式與同步間隔)。各頁共用上方狀態列，可在「裝置設定 → 顯示設定 → 狀態列設定」調整。[狀態列設定](使用手冊.md#狀態列設定) · [原廠硬體配置](https://docs.waveshare.com/ESP32-ESPHome-Tutorials/Example-RLCD-Voice)

在「裝置設定 → 語音設定 → 指令說明」可查看簡短範例。逐頁說法見[繁體中文](使用手冊.md#語音切頁與計時) · [English](../../doc/guides/guide_en.md#rlcd-voice) · [日本語](../../doc/guides/guide_jp.md#rlcd-voice)。

![400 × 300 橫向主畫面，依韌體字模繪製](home.png)

[本板使用手冊與畫面預覽](使用手冊.md) · [400 × 300 版面原始碼](screen.yaml) · [自訂音樂](AUDIO.md)

Muse 語音助理可用手機藍牙配對，並使用桌鐘的麥克風與喇叭。登入與註冊步驟見[使用手冊的 Muse 章節](使用手冊.md#muse-語音助理)。

## 裝置更新

選「裝置設定 → 電源與更新 → 檢查更新」可直接查詢 [GitHub 最新正式版](https://github.com/kcayut/webclock/releases/latest)。只需 Wi-Fi 和正確時間，無須配對。裝置會檢查機型、版本、P-256 簽章、大小和 SHA-256，確認備用槽的內容並寫入最新設定後才切換。常用時間保留，進行中或暫停的計時會重設。新版需持續運作約一分鐘，且顯示器、鬧鐘資料及 Muse 儲存狀態檢查通過，才會確認這次開機。[按鍵與失敗處理](使用手冊.md#檢查更新)

兩個應用程式槽各 6 MiB。由 4 MiB 雙槽升級時，須先用 USB 更新分割表一次。以後下載只寫入非使用中的槽。回復機制保護應用程式，無法復原損毀的分割表、開機程式或已改寫的設定。保留完整 USB 備份。

## USB 刷入

依[韌體環境說明](../README.md)準備 Python 環境。在專案根目錄執行以下命令。以實際 USB 埠取代範例埠，再輸入這台桌鐘的 OTA 密碼。

僅連接要升級的桌鐘，從備份到寫入保持同一台裝置連線並持續供電。在同一個 zsh 工作階段先設定 USB 埠和核對指令。

```zsh
rlcd_port=/dev/cu.REPLACE_WITH_USB_PORT
rlcd_esptool() {
  firmware/.venv/bin/python -m esptool --chip esp32s3 --port "$rlcd_port" "$@"
}
rlcd_chip_mac() {
  local output mac pattern='^([0-9a-f]{2}:){5}[0-9a-f]{2}$'
  output=$(rlcd_esptool read-mac) || return 1
  mac=$(printf '%s\n' "$output" | awk '$1 == "MAC:" {print tolower($2)}' | sort -u)
  [[ "$mac" =~ $pattern ]] && printf '%s\n' "$mac"
}
rlcd_check_backup() {
  local mac
  [[ -n "$rlcd_backup_dir" && -f "$rlcd_backup_dir/flash.bin" ]] &&
    [[ $(wc -c < "$rlcd_backup_dir/flash.bin") -eq 16777216 ]] &&
    (cd "$rlcd_backup_dir" && shasum -a 256 -c flash.sha256) &&
    mac=$(rlcd_chip_mac) &&
    [[ "$mac" == "$(<"$rlcd_backup_dir/chip.mac")" ]]
}
```

確認 Flash 容量為 16 MiB，再從 `0x0` 讀出完整的 16,777,216 位元組。讀取前後須是同一顆 ESP32-S3。看到「備份已核對」才繼續，請記下備份目錄並將整個目錄留在本機，備份包含配網與配對資料。

```zsh
rlcd_backup_dir=$(mktemp -d "$HOME/rlcd-before-voice.XXXXXXXX") && (
  umask 077
  setopt PIPE_FAIL
  rlcd_esptool flash-id | grep -E '^[[:space:]]*Detected flash size:[[:space:]]*16MB[[:space:]]*$' &&
  chip_mac=$(rlcd_chip_mac) &&
  rlcd_esptool read-flash 0x0 0x1000000 "$rlcd_backup_dir/flash.bin" &&
  [[ $(wc -c < "$rlcd_backup_dir/flash.bin") -eq 16777216 ]] &&
  [[ "$(rlcd_chip_mac)" == "$chip_mac" ]] &&
  (cd "$rlcd_backup_dir" &&
    printf '%s\n' "$chip_mac" > chip.mac &&
    shasum -a 256 flash.bin chip.mac > flash.sha256 &&
    shasum -a 256 -c flash.sha256) &&
  printf '備份已核對：%s\n' "$rlcd_backup_dir"
)
```

沿用原本的 `secrets.yaml` 和密碼。編譯成功後，依裝置現況選擇以下一種方式。

```zsh
cp -n firmware/rlcd-clock/secrets.example.yaml firmware/rlcd-clock/secrets.yaml
read -rs 'WEBCLOCK_DESK_OTA_PASSWORD?輸入本機 OTA 密碼：'
export WEBCLOCK_DESK_OTA_PASSWORD
rlcd_build=firmware/rlcd-clock/.esphome/build/rlcd-clock/build
rlcd_table=$rlcd_build/partition_table/partition-table.bin
firmware/.venv/bin/esphome compile firmware/rlcd-clock/clock.yaml
```

### 從 4 MiB 雙槽升級

適用於已有語音功能、原生 ESPHome 密碼 OTA 及支援回復的開機程式。下列命令核對完整備份、兩份啟動紀錄、舊版開機程式和新舊分割表，只寫 `0x8000`。保留兩個槽的起點、啟動紀錄與設定。若核對失敗，先停止並查明原因。

```zsh
rlcd_check_backup &&
  firmware/.venv/bin/python tools/rlcd_layout.py "$rlcd_backup_dir/flash.bin" "$rlcd_table" &&
  rlcd_esptool write-flash --flash-mode keep --flash-freq keep --flash-size keep 0x8000 "$rlcd_table" &&
  rlcd_esptool verify-flash 0x8000 "$rlcd_table"
```

確認原韌體重啟並正常連線一分鐘後，以裝置的實際區網 IP 進行第一次 OTA。確認新版可正常開機後，再使用裝置上的「檢查更新」。

```zsh
read 'rlcd_ip?輸入裝置區網 IP：'
[[ -n "$rlcd_ip" ]] && firmware/.venv/bin/esphome upload firmware/rlcd-clock/clock.yaml --device "$rlcd_ip" --ota-platform esphome
```

### 首次安裝或舊版移機

僅供確定需要重建開機程式和啟動紀錄的舊版使用。此流程會重設開機槽並寫入 app0。先完成上方備份、設定密碼和編譯步驟，略過只更新分割表的命令。請勿清除整顆 Flash 或寫入合併的 `firmware.factory.bin`。

```zsh
(
  rlcd_check_backup && rlcd_esptool write-flash --flash-size 16MB \
    0x0 "$rlcd_build/bootloader/bootloader.bin" \
    0x8000 "$rlcd_build/partition_table/partition-table.bin" \
    0xd000 "$rlcd_build/ota_data_initial.bin" \
    0x10000 "$rlcd_build/rlcd-clock.bin"
)
```

### USB 回復

若無法正常開機，讓原桌鐘按住 **右鍵** 上電進入下載模式。若已開新終端機，先重做本節第一段的 USB 埠與指令設定，再指定遷移前的備份目錄。核對通過後，從 `0x0` 寫回整顆 Flash，將覆寫目前韌體、分割表與設定。寫入成功後重啟桌鐘。

```zsh
rlcd_backup_dir=/path/to/rlcd-before-voice.BACKUP
rlcd_check_backup && rlcd_esptool write-flash --flash-mode keep --flash-freq keep --flash-size keep \
  0x0 "$rlcd_backup_dir/flash.bin"
```

### 產生公開更新檔

從要發布的已提交版本執行下列指令，輸出目錄必須尚未建立。工具以 `HEAD` 的韌體原始碼及空白設定隔離編譯 `github.yaml`，比對裝置公鑰後才簽章。預設簽章私鑰存放於 `~/.config/webclock/rlcd-release-p256.pem`，只允許本人讀寫。另行離線備份私鑰，避免已安裝的裝置無法驗證後續更新。

```zsh
firmware/.venv/bin/python tools/build_rlcd_update.py --output "$HOME/rlcd-$(cat VERSION)"
```

工具只產生 `webclock-rlcd-v1.txt` 和 `webclock-rlcd.bin`，不會上傳。將兩者附加到同版號的 GitHub 正式 Release（標籤 `vX.Y.Z`）後，較舊版本即可在裝置上檢查。請勿公開 `clock.yaml` 的本機編譯映像、完整 Flash 備份、私鑰或 `secrets.yaml`。通用版關閉原生 ESPHome 密碼上傳，保留已儲存的配對。使用編譯時固定伺服器憑證的裝置，請繼續使用自己的編譯版本。

## 首次使用

首次開機使用英文。用 **右鍵** 翻到 **Device settings**，按 **左鍵** 開選單後選 **Language** 更換語言。時鐘頁短按 **左鍵** 可選 **Set time**，鬧鐘頁短按 **左鍵** 可開啟鬧鐘設定。[各頁面的操作](使用手冊.md#切換頁面)

首次配網時，在桌鐘選「裝置設定 → 連線與配對 → 用手機藍牙設定」。用 [WebClock App](../../mobile/README.md#用手機配對桌鐘) 掃碼，可一次完成 Wi-Fi 和伺服器配對。也可在「連線與配對 → Wi-Fi → 用手機設定 Wi-Fi」使用熱點，或透過 USB 配網。完成新版分割表的 USB 升級後，可用相同密碼及 YAML，執行 `esphome run firmware/rlcd-clock/clock.yaml --device <桌鐘區網 IP>` 進行 OTA。[RLCD 使用手冊](使用手冊.md#配網與-usb-配對)

## 語音喚醒與測試

- 未配對 WebClock 也能設定桌鐘。選「裝置設定 → 連線與配對 → 用瀏覽器設定桌鐘」，用手機掃碼加入臨時熱點，可選擇喚醒與傳送方式、Muse 模式、SDK token、顯示和計時偏好。送出後須在桌鐘確認。[本機網頁設定](使用手冊.md#本機網頁設定)
- 說 **Hey Jarvis** 或自錄的喚醒詞，等上方黑底提示列顯示「聆聽中」再說指令。配對連線時，裝置從喚醒就開始收音，畫面更新完成後再留約 2.75 秒等你開口。若提示後已偵測到足夠的語音，錄滿至少 2 秒且連續安靜約 1.2 秒就會結束。錄音最長約 8 秒。離線或尚未配對時，提示會跟著本機的喚醒錄音結束。
- 在「裝置設定 → 語音設定」分別錄製[喚醒詞與緊急停鈴詞](使用手冊.md#語音設定)。每個用詞錄三次、試說一次，儲存後可重播。連上配對的 WebClock 時，可選「錄音後上傳伺服器訓練」，也能從管理頁「語音設定 → 自訂詞」錄好後傳至指定桌鐘。使用「配對後傳送」並退出選單，桌鐘會自動接收，必須在桌鐘確認才會取代舊詞。在「語音功能」選「已停用」可關閉喚醒與語音停鈴並保留錄音。響鈴時可直接說停鈴詞，也可連著說「喚醒詞＋停鈴詞」，或說完喚醒詞，等提示音暫停再說停鈴詞。組合可在「停鈴詞 → 測試用詞」試說。只停止當次鬧鐘、倒數或番茄鐘響鈴。
- 透過逐台配對連上 WebClock，在「時鐘設定 → 語音設定」選擇並儲存模型，再啟用辨識方式。收到的桌鐘錄音可在同一頁查看時間、辨識結果和播放。
- 轉錄後可執行「開始番茄鐘」、「暫停碼表」等固定指令。若 Server 已設定模型，也可說「幫我倒數三分半」。桌鐘的「裝置設定 → 語音設定」可查看喚醒紀錄和本機錄音。Server 的語音歷史也會顯示執行回報。[桌鐘語音設定](使用手冊.md#語音設定) · [模型設定](../../doc/development/rlcd-voice-actions.md#設定語音模型)
- 語音指令支援中英日三語。也可說「下一頁」、「轉到鬧鐘畫面」，或「幫我設定明天 10:30 的鬧鐘」。Server 設定文字轉語音後，說「現在幾點？」會用桌鐘目前的介面語言報時。[時間、裝置與報時設定](../../doc/development/rlcd-voice-actions.md#時間與目標桌鐘)
- 鬧鐘、倒數及番茄鐘提示或試響期間，桌鐘辨識到 **Hey Jarvis** 會暫停播放約 4 秒，讓你接著說指令。這段時間仍計入原定響鈴時間，到期後就結束。暫停在桌鐘本機處理，斷網時也可使用。
- 響鈴時說 **Hey Jarvis → 停止鬧鐘**，也可說「停止倒數提示音」、「停止番茄鐘提示音」或「停止試響」。沒連網時可說 **Hey Jarvis → Stop**。配網、USB 及手機設定期間會暫停語音。響鈴中的收音及停鈴速度仍須實機驗收。

## 操作與音樂

正對螢幕辨認 **左鍵** 與 **右鍵**。提示收起時，按其中一鍵，螢幕上緣會在對應的按鍵下方顯示操作。提示顯示期間，**左鍵** 短按會開啟該頁設定或移到下一項，長按約 0.7 秒後放開可返回。**右鍵** 短按會翻頁或確認，停手 3 秒後提示收起。**中間的電源鍵** 負責開關機，按住 **右鍵** 上電可進入下載模式。外接 ＋／●／× 三鍵可照原操作使用。

**碼表頁的左鍵直接開始、暫停或繼續**，不用先叫出提示。暫停後長按右鍵，再短按右鍵才會歸零。另見[常用倒數](使用手冊.md#同時使用多組倒數)、[番茄鐘設定](使用手冊.md#番茄鐘的專注與休息)及[世界時鐘排序](使用手冊.md#世界時鐘的城市與排序)。

已啟用的每日鬧鐘可選「跳過下一次」、「恢復響鈴」或「取消鬧鈴」。響鈴時短按 **右鍵** 進入確認，再短按一次停止響鈴。

將自訂音樂存為 FAT32 microSD 根目錄的 `alarm.wav`，插卡並開機後在「鬧鐘 → 鈴聲與時長」選 `alarm.wav`。預設的 WebClock 鈴聲不需要記憶卡。音檔格式、轉檔指令和內建提示音的啟用條件見[自訂鬧鈴說明](AUDIO.md)。

## 維護與移植

兩板共用 `core/desk.yaml` 的排程、按鍵、RTC、配對、離線同步。RLCD 使用自己的 [400 × 300 版面](screen.yaml)，EE04 使用 `views/classic-frame.yaml`。兩者共用按需重繪。RLCD 的[首頁訊息](home.h)在平衡模式閒置時改為分頁。[閒置策略](idle_power.h)讓主迴圈從 16 ms 放慢到 50 ms、100 ms，保留 ESP-IDF 80～240 MHz 動態調頻。[面板驅動](../components/rlcd_panel/)依照 [ST7305 §7.11](https://files.waveshare.com/wiki/common/ST_7305_V0_2.pdf#page=53) 切換功耗，低功耗時只寫顯示記憶體。每款板在自己的 `clock.yaml` 指定顯示驅動、字級與三鍵接腳；音訊 package 提供 `mix_audio`，依本機響鈴狀態及服務端音量控制輸出。EE04 使用蜂鳴器，本板使用喇叭。RLCD 的 [分割表](partitions.csv) 提供兩個 4 MiB OTA 槽，保留原來的 NVS 位址。EE04 繼續使用共用分割表。

若螢幕畫面上下顛倒，可將本板 `clock.yaml` 的 `display.rotation` 由 `0°` 改為 `180°`。

### 桌鐘排程與顯示傳輸

各功能的時間基準、連線失敗行為及驗收步驟見[韌體時序與實機驗收](TIMING.md)。顯示預設使用全畫面更新（`partial_updates: false`）。主迴圈產生畫面，由單一背景工作傳送。傳送期間的重繪要求會合併，完成後再畫最新狀態。當 PSRAM 可用時會保留前一張畫面，相同畫面可略過傳輸。換頁、面板功耗切換及距上次全畫面傳輸滿一分鐘後的下次重繪會完整重送。

`partial_updates: true` 僅供實驗，改用連續完整的控制器記憶體列。舊版縮小欄位範圍時曾發生時間重疊，請在實機驗收完成前維持預設值。

## 驗證

完成本板編譯後，從專案根目錄執行 `firmware/.venv/bin/python -m unittest firmware/tests/test_rlcd_frames.py`。測試會以主機 C++ 編譯器、ESPHome 字模及本板圖集，在 400 × 300 單色畫布上檢查更新頁、鬧鐘清單、刪除確認、全部備忘與 Muse 回覆和錯誤訊息。狀態列和按鍵提示使用合成資料，檢查範圍不含真實按鍵時序與面板傳輸。設定環境變數 `WEBCLOCK_RLCD_PREVIEWS` 可將受測區域的預覽圖輸出到指定目錄。檔名開頭的 0、1、2 依序代表英文、繁中、日文，第二個數字是提示區高度。

[既有畫面預覽](screens.png)使用編譯後的字模、RLCD 繪圖程式和合成資料產生。固定介面使用 Noto Sans CJK TC Medium，行事曆和提醒使用依單色面板產生的 24 像素字模。[字型來源](https://github.com/notofonts/noto-cjk/tree/Sans2.004/Sans/OTF/TraditionalChinese) · [OFL 授權](../views/fonts/NotoSansTC-OFL.txt)

更新流程可用 `firmware/.venv/bin/python -m unittest firmware/tests/test_rlcd_update.py` 檢查。主機測試用合成的下載結果、儲存區與重啟狀態，涵蓋取消後再進入、低電量、等待貪睡、儲存失敗、常用時間與計時進度的差別、試開機與回滾。實機仍需分別驗證下載時的可用記憶體、寫入備用分割區、重啟校時及實際響鈴。

更新字型時，可用已安裝 Pillow 和 fontTools 的 Python 執行 `python3 firmware/rlcd-clock/make_fonts.py /path/to/NotoSansCJKtc-Medium.otf`，重新產生介面字型子集、提醒字模與字距表。

本板的 ST7305 驅動固定於已驗證的 Git 提交，首次編譯需要網路。實板驗收時，請核對螢幕方向、文字對比、SHTC3 讀值、溫濕度切換與重開機記憶、三個外接按鍵、配對後雙向同步、拔掉 USB 的電池電壓與離線響鈴，再測喇叭音量及停止操作。[微雪板級文件](https://docs.waveshare.com/ESP32-S3-RLCD-4.2) · [顯示驅動](https://github.com/kylehase/ESPHome-ST7305-RLCD/tree/5a3e9456c94e2eb85280c24e6c2e18b1f7e03406)
