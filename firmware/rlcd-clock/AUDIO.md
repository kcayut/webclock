# RLCD 桌鐘自訂鬧鈴

在「鬧鐘 → 鈴聲與時長」可選預設鈴聲及試響。在「鬧鐘清單」選一筆，可改用專屬鈴聲或「跟隨預設」。初始預設為 **WebClock**，每 28 秒循環一次，無須記憶卡。也能選短音、提示音、卡片根目錄的 `alarm.wav` 或 WAV 1 至 3。升級前若只放入檔案而未手動選過，請在「預設鈴聲」選一次 `alarm.wav`。手機原先設定短音的鬧鐘會保留短音，直到在桌鐘改選其他鈴聲。

## 從手機匯入

1. 關機插入 FAT32 microSD，開機後選「鬧鐘 → 鈴聲與時長 → 從手機匯入鈴聲」。用手機掃碼加入 `WebClock-RLCD` 熱點，若網頁沒有自動開啟，請用瀏覽器開啟桌鐘上的網址。
2. 在「鬧鐘鈴聲 · microSD」選 WAV 1 至 3 其中一格與檔案，按「只傳送鈴聲」。檔案須為單聲道 16 kHz、16 位元 PCM WAV，最長 60 秒。電腦上可用以下指令轉檔。

   ```sh
   ffmpeg -i "music.mp3" -t 60 -map 0:a:0 -map_metadata -1 -ac 1 -ar 16000 -c:a pcm_s16le tone.wav
   ```

3. 在桌鐘核對位置，短按右鍵確認覆寫，等待「已儲存」。使用同一格的鬧鐘下次都會播放新檔。匯入不會自動變更預設鈴聲，請選擇對應的 WAV 編號並試響。寫入期間請勿拔卡或斷電。

這三格存於 `/WCTONES/TONE1.WAV` 至 `TONE3.WAV`，對應的 `.TMP` 與 `.BAK` 檔保留給桌鐘復原使用。只有在桌鐘確認匯入後才會寫卡。手機直接傳到桌鐘，無須配對 WebClock Server。

## 直接放入記憶卡

也可以將 `alarm.wav` 放在卡片根目錄，關機插卡再開機。

例如在電腦上用 FFmpeg 將音樂轉成 16 kHz、16 位元、單聲道 PCM WAV。一般長度的歌曲可整首放在卡上。

```sh
ffmpeg -i "music.mp3" -map 0:a:0 -map_metadata -1 -ac 1 -ar 16000 -c:a pcm_s16le alarm.wav
```

macOS 也可用內建的 `afconvert` 轉換，例如把立體聲 WAV 轉成桌鐘可讀的檔案。

```sh
afconvert -f WAVE -d LEI16@16000 -c 1 "music.wav" alarm.wav
```

選擇記憶卡鈴聲後，每次鬧鐘開始時，韌體會比對 WAV 標頭與檔案實際大小，最多預讀前 60 秒到 PSRAM（1.92 MB）。已讀取的片段會在響鈴期間循環播放。確認停鈴或到達該鬧鐘設定的響鈴時長時，會關閉喇叭放大器並停止播放。響鈴時長預設 10 分鐘，包含讀卡時間。無卡、缺檔、格式錯誤、檔案截斷或 3 秒內讀取未完成時，該次改播內建雙音提示。聽到內建提示時，可在序列日誌找 `rlcd_alarm`。遠端設為 `silent` 或音量為 0 時維持靜音。每日鬧鐘可離線運作，已同步到裝置的遠端排程也可離線播放。

換卡後可從「鈴聲與時長」或單筆鬧鐘進入「試響」。會播放所選的鈴聲，讀不到檔案時播放內建雙音。試響約 5 秒，包含讀卡時間。按 ● 或 × 可提早停止，原鬧鐘時間與開關會保留。

## 板級整合

- `clock.yaml` 在 `packages` 載入 `audio: !include audio.yaml`。共用核心提供 `ringing` 與 `service_clock.ring_volume()`，後者在遠端鬧鐘停止或靜音時回傳 0。核心在每日鬧鐘狀態改變、遠端狀態／輸出改變及確認停鈴時呼叫 `mix_audio`。
- 使用 ESPHome 2026.9.1、ESP-IDF、八線 PSRAM、啟用電源管理。I²C 由板級 YAML 設定 SDA GPIO13、SCL GPIO14，ES8311 位址為 `0x18`。I²S 輸出至 ES8311 的 DIN 為 GPIO8，BCLK GPIO9、MCLK GPIO16、LRCLK GPIO45。GPIO46 高電位啟用喇叭放大器，開機預設關閉。GPIO45 和 GPIO46 使用原板線路，避免加裝改變開機電位的上拉或下拉。 [微雪 ESPHome 板級設定](https://docs.waveshare.com/ESP32-ESPHome-Tutorials/Example-RLCD-Voice#61-speaker-button-triggered-ringtone)
- 原板 microSD 使用一位元 SDMMC，CLK GPIO38、CMD GPIO21、D0 GPIO39。播放時以唯讀方式開檔，掛載失敗時不會格式化卡片。 [微雪 microSD 範例](https://github.com/waveshareteam/ESP32-S3-RLCD-4.2/blob/main/examples/esp-idf/06_SD_Card/components/port_bsp/sdcard_bsp.h)

## 音訊待機與耗電驗收

主迴圈依收音、播放及排空狀態控制 I²S。麥克風需要 TX 提供共享時鐘。只播放時關閉 RX 並讓 ES7210 待機。最後一次播放停止後先等 128 毫秒排空，再於沒有收音要求時關閉 TX、讓 ES8311 類比電路待機，並鎖住 GPIO16 的輸出電位。板上 AV3V3 仍有供電。喚醒時先解除 GPIO16 保持，再恢復通道和音訊晶片。參考 [ES7210 電源序列](https://github.com/espressif/esp-audio-dev/blob/main/esp_codec_dev/device/es7210/es7210.c)、[ES8311 電源暫存器](https://github.com/espressif/esp-adf/blob/release/v2.x/components/esp_codec_dev/device/es8311/es8311.c)及 [GPIO 保持](https://docs.espressif.com/projects/esp-idf/en/stable/esp32s3/api-reference/peripherals/gpio.html)。

實機請在電池端量測，移除 USB，固定路由器、訊號、畫面與伺服器資料。完整與平衡模式都要測試。啟用語音時，確認待機超過 30 秒後仍能用內建和自訂喚醒詞叫醒桌鐘。「本機」不得傳送錄音，「配對後傳送」應能在連線時執行指令。停用語音且沒有播放時，確認 GPIO9、GPIO45、GPIO16 無脈衝，GPIO46 保持低電位。連續切換後再測鬧鐘首音、語音停鈴、按鍵停鈴、Muse 長按、訓練及重新上電。確認語音停用時只瀏覽 Muse 不會收音，長按說話後可暫時啟用，閒置一分鐘後會關閉。另測無網路與同步失敗，檢查本機鬧鐘、遠端租約及重連後的更新。

評估 Wi-Fi 斷線時，先量測連線閒置與關閉 Wi-Fi 的平均電流差 ΔI，再把一次重新連線、取得 IP、TLS 與同步消耗的電量扣除維持連線時相同同步的電量，得到額外電量 ΔQ。以相同時間窗和電池端量測，ΔQ 用 mA·s，ΔI 用 mA。若 ΔI 大於零，週期長於 ΔQ / ΔI 秒才有節電空間。應比較多次重連，含弱訊號與重試。未量測前維持連線。

## 驗證

在專案根目錄編譯並執行主機端測試。測試涵蓋短曲、60 秒界線、三分鐘長曲、前 60 秒完整但尾端截斷的長曲、奇數長度中繼資料區塊及錯誤取樣格式。

```sh
c++ -std=c++20 -Wall -Wextra -Werror firmware/rlcd-clock/test_alarm_wav.cpp -o /tmp/rlcd-alarm-wav-test
/tmp/rlcd-alarm-wav-test
```

實板驗收時，依序放入短曲、三分鐘長曲和截斷的 WAV，再測無卡與空卡。確認斷網時每日鬧鐘會循環播放短曲，長曲會循環播放前 60 秒，到設定的響鈴時長便停止。確認手動停鈴可立即關閉喇叭。先同步一組有聲與一組 `silent` 的遠端排程，再離線測試兩者。最後更換卡上音樂，確認重新開機後可直接播放新檔。
