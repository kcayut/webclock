# 微雪 4.2 吋 RLCD 桌鐘韌體

適用於 Waveshare ESP32-S3-RLCD-4.2。主畫面橫向顯示 400 × 300 像素的時鐘。各頁的電池、Wi-Fi 和溫濕度共用上方狀態列。電池格數會隨端電壓、充電或負載改變。[原廠板型說明](https://docs.waveshare.com/ESP32-S3-RLCD-4.2)

板載 SHTC3 與 RTC 共用 I²C，溫濕度每分鐘取樣。各頁共用上方狀態列，可在「裝置設定 → 狀態列設定」調整。[狀態列設定](使用手冊.md#狀態列設定) · [原廠硬體配置](https://docs.waveshare.com/ESP32-ESPHome-Tutorials/Example-RLCD-Voice)

在「裝置設定 → 語音設定 → 指令說明」可查看簡短範例。逐頁說法見[繁體中文](使用手冊.md#語音切頁與計時) · [English](../../doc/guides/guide_en.md#rlcd-voice) · [日本語](../../doc/guides/guide_jp.md#rlcd-voice)。

![400 × 300 橫向主畫面，依韌體字模繪製](home.png)

[本板使用手冊與畫面預覽](使用手冊.md) · [400 × 300 版面原始碼](screen.yaml) · [自訂音樂](AUDIO.md)

Muse 語音助理可用手機藍牙配對，並使用桌鐘的麥克風與喇叭。登入與註冊步驟見[使用手冊的 Muse 章節](使用手冊.md#muse-語音助理)。

## USB 刷入

依[韌體環境說明](../README.md)準備 Python 環境。在專案根目錄執行以下命令。以實際 USB 埠取代範例埠，再輸入這台桌鐘的 OTA 密碼。

從舊版首次升級到含語音功能的韌體時，須用 USB 更新分割表。僅連接要升級的桌鐘，從備份到寫入保持同一台裝置連線。在同一個 zsh 工作階段先設定 USB 埠和核對指令。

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

編譯後，指令會在寫入前重新核對備份大小、SHA-256 和晶片的出廠 MAC。任一項失敗即停止，請排除原因後再重試。分段寫入會避開 `nvs` 和 `webclock` 設定分割區。升級時請避免清除整顆 Flash、刷入合併的 `firmware.factory.bin`，或使用會寫入該映像的 ESPHome USB `run` 指令。

```zsh
cp -n firmware/rlcd-clock/secrets.example.yaml firmware/rlcd-clock/secrets.yaml
read -rs 'WEBCLOCK_DESK_OTA_PASSWORD?輸入本機 OTA 密碼：'
export WEBCLOCK_DESK_OTA_PASSWORD
firmware/.venv/bin/esphome compile firmware/rlcd-clock/clock.yaml && (
  rlcd_build=firmware/rlcd-clock/.esphome/build/rlcd-clock/build
  rlcd_check_backup && rlcd_esptool write-flash --flash-size 16MB \
    0x0 "$rlcd_build/bootloader/bootloader.bin" \
    0x8000 "$rlcd_build/partition_table/partition-table.bin" \
    0xd000 "$rlcd_build/ota_data_initial.bin" \
    0x10000 "$rlcd_build/rlcd-clock.bin"
)
```

需要回復時，讓原桌鐘按住 **右鍵** 上電進入下載模式。若已開新終端機，先重做本節第一段的 USB 埠與指令設定，再指定遷移前的備份目錄。核對通過後，從 `0x0` 寫回整顆 Flash，將覆寫目前韌體、分割表與設定。寫入成功後重啟桌鐘。

```zsh
rlcd_backup_dir=/path/to/rlcd-before-voice.BACKUP
rlcd_check_backup && rlcd_esptool write-flash --flash-mode keep --flash-freq keep --flash-size keep \
  0x0 "$rlcd_backup_dir/flash.bin"
```

首次移機實驗已確認保留 NVS。所有 OTA 槽的更新與整顆 Flash 回復仍待驗證。

首次開機使用英文。用 **右鍵** 翻到 **Device settings**，按 **左鍵** 開選單後選 **Language** 更換語言。時鐘頁短按 **左鍵** 可選 **Set time**，鬧鐘頁短按 **左鍵** 可開啟鬧鐘設定。[各頁面的操作](使用手冊.md#切換頁面)

首次配網時，在桌鐘選「裝置設定 → 連線 → 用手機藍牙設定」。用 [WebClock App](../../mobile/README.md#用手機配對桌鐘) 掃碼，可一次完成 Wi-Fi 和伺服器配對。也可在「連線 → Wi-Fi → 用手機設定 Wi-Fi」使用熱點，或透過 USB 配網。完成新版分割表的 USB 升級後，可用相同密碼及 YAML，執行 `esphome run firmware/rlcd-clock/clock.yaml --device <桌鐘區網 IP>` 進行 OTA。[RLCD 使用手冊](使用手冊.md#配網與-usb-配對)

## 語音喚醒與測試

- 未配對 WebClock 也能設定桌鐘。選「裝置設定 → 語音設定 → 用瀏覽器設定桌鐘」，用手機掃碼加入臨時熱點，可選擇喚醒與傳送方式、Muse 模式、SDK token、顯示和計時偏好。送出後須在桌鐘確認。[本機網頁設定](使用手冊.md#本機網頁設定)
- 說 **Hey Jarvis** 或自錄的喚醒詞，等上方黑底提示列顯示「聆聽中」再說指令。配對連線時，裝置從喚醒就開始收音，畫面更新完成後再留約 2.75 秒等你開口。若提示後已偵測到足夠的語音，錄滿至少 2 秒且連續安靜約 1.2 秒就會結束。錄音最長約 8 秒。離線或尚未配對時，提示會跟著本機的喚醒錄音結束。
- 在「裝置設定 → 語音設定」分別錄製[喚醒詞與緊急停鈴詞](使用手冊.md#語音設定)。每個用詞錄三次、試說一次，儲存後可重播。連上配對的 WebClock 時，可選「錄音後上傳伺服器訓練」，也能從管理頁「語音設定 → 自訂詞」錄好後傳至指定桌鐘。使用「配對後傳送」並退出選單，桌鐘會自動接收，必須在桌鐘確認才會取代舊詞。在「語音功能」選「已停用」可關閉喚醒與語音停鈴並保留錄音。響鈴時可直接說停鈴詞，也可連著說「喚醒詞＋停鈴詞」，或說完喚醒詞，等提示音暫停再說停鈴詞。組合可在「停鈴詞 → 測試用詞」試說。只停止當次鬧鐘、倒數或番茄鐘響鈴。
- 透過逐台配對連上 WebClock，在「時鐘設定 → 語音設定」選擇並儲存模型，再啟用辨識方式。收到的桌鐘錄音可在同一頁查看時間、辨識結果和播放。
- 轉錄後可執行「開始番茄鐘」、「暫停碼表」等固定指令。若 Server 已設定模型，也可說「幫我倒數三分半」。桌鐘的「裝置設定 → 語音設定」可查看伺服器、喚醒紀錄和本機錄音。Server 的語音歷史也會顯示執行回報。[桌鐘語音設定](使用手冊.md#語音設定) · [模型設定](../../doc/development/rlcd-voice-actions.md#設定語音模型)
- 語音指令支援中英日三語。也可說「下一頁」、「轉到鬧鐘畫面」，或「幫我設定明天 10:30 的鬧鐘」。Server 設定文字轉語音後，說「現在幾點？」會用桌鐘目前的介面語言報時。[時間、裝置與報時設定](../../doc/development/rlcd-voice-actions.md#時間與目標桌鐘)
- 鬧鐘、倒數及番茄鐘提示或試響期間，桌鐘辨識到 **Hey Jarvis** 會暫停播放約 4 秒，讓你接著說指令。這段時間仍計入原定響鈴時間，到期後就結束。暫停在桌鐘本機處理，斷網時也可使用。
- 響鈴時說 **Hey Jarvis → 停止鬧鐘**，也可說「停止倒數提示音」、「停止番茄鐘提示音」或「停止試響」。沒連網時可說 **Hey Jarvis → Stop**。配網、USB 及手機設定期間會暫停語音。響鈴中的收音及停鈴速度仍須實機驗收。

## 操作與音樂

正對螢幕辨認 **左鍵** 與 **右鍵**。提示收起時，按其中一鍵，螢幕上緣會在對應的按鍵下方顯示操作。提示顯示期間，**左鍵** 短按會開啟該頁設定或移到下一項，長按約 0.7 秒後放開可返回。**右鍵** 短按會翻頁或確認，停手 3 秒後提示收起。**中間的電源鍵** 負責開關機，按住 **右鍵** 上電可進入下載模式。外接 ＋／●／× 三鍵可照原操作使用。

**碼表頁的左鍵直接開始、暫停或繼續**，不用先叫出提示。暫停後長按右鍵，再短按右鍵才會歸零。另見[常用倒數](使用手冊.md#同時使用多組倒數)、[番茄鐘設定](使用手冊.md#番茄鐘的專注與休息)及[世界時鐘排序](使用手冊.md#世界時鐘的城市與排序)。

已啟用的每日鬧鐘可選「跳過下一次」、「恢復響鈴」或「取消鬧鈴」。響鈴時短按 **右鍵** 進入確認，再短按一次停止響鈴。

將自訂音樂存為 FAT32 microSD 根目錄的 `alarm.wav`，插卡並開機後即可作為鬧鈴。音檔格式、轉檔指令和內建提示音的啟用條件見[自訂鬧鈴說明](AUDIO.md)。

## 維護與移植

兩板共用 `core/desk.yaml` 的排程、按鍵、RTC、配對、離線同步。RLCD 使用自己的 [400 × 300 版面](screen.yaml)，EE04 使用 `views/classic-frame.yaml`。兩者共用按需重繪與跑馬燈。每款板在自己的 `clock.yaml` 指定顯示驅動、字級與三鍵接腳；音訊 package 提供 `mix_audio`，依本機響鈴狀態及服務端音量控制輸出。EE04 使用蜂鳴器，本板使用喇叭。RLCD 的 [分割表](partitions.csv) 提供兩個 4 MiB OTA 槽，保留原來的 NVS 位址。EE04 繼續使用共用分割表。

若螢幕畫面上下顛倒，可將本板 `clock.yaml` 的 `display.rotation` 由 `0°` 改為 `180°`。

## 驗證

[既有畫面預覽](screens.png)使用編譯後的字模、RLCD 繪圖程式和合成資料產生。固定介面使用 Noto Sans CJK TC Medium，行事曆和提醒使用依單色面板產生的 24 像素字模。[字型來源](https://github.com/notofonts/noto-cjk/tree/Sans2.004/Sans/OTF/TraditionalChinese) · [OFL 授權](../views/fonts/NotoSansTC-OFL.txt)

更新字型時，可用已安裝 Pillow 和 fontTools 的 Python 執行 `python3 firmware/rlcd-clock/make_fonts.py /path/to/NotoSansCJKtc-Medium.otf`，重新產生介面字型子集、提醒字模與字距表。

本板的 ST7305 驅動固定於已驗證的 Git 提交，首次編譯需要網路。實板驗收時，請核對螢幕方向、文字對比、SHTC3 讀值、溫濕度切換與重開機記憶、三個外接按鍵、配對後雙向同步、拔掉 USB 的電池電壓與離線響鈴，再測喇叭音量及停止操作。[微雪板級文件](https://docs.waveshare.com/ESP32-S3-RLCD-4.2) · [顯示驅動](https://github.com/kylehase/ESPHome-ST7305-RLCD/tree/5a3e9456c94e2eb85280c24e6c2e18b1f7e03406)
