# RLCD 語音控制設計

配對後，說 **Hey Jarvis** 可讓桌鐘把錄音送給 WebClock。說「開始番茄鐘」等固定語句可直接操作，配置模型後也可說「幫我倒數三分半」。響鈴時同樣可喚醒，再說「停止鬧鐘」等短句，Server 會在轉錄後立即比對。斷網時可說 **Hey Jarvis → Stop**，由桌鐘本機辨識英文關鍵詞。免喚醒、離線中文停鈴與繪圖仍屬擴充設計。

## 現有能力與語音操作

| 能力 | 現有韌體行為 | 建議的語音操作 |
| --- | --- | --- |
| 倒數 | 一組倒數，可開始、暫停、繼續、重設。預設 5 分鐘，可儲存的設定範圍為 1–5,999 秒。到期會響。離線與翻頁時繼續，重開機回到待開始。 | 提供 `timer.start`、`timer.pause`、`timer.resume`、`timer.reset`、`timer.status`。單次口令的時間只套用這一次，保留桌鐘儲存的預設。 |
| 番茄鐘 | 專注 25 分鐘，前三輪之後各休息 5 分鐘，第四輪後休息 15 分鐘。完成時提示並推進至下一階段，需手動開始下一段。重設回第一輪。 | 第一階段提供 `pomodoro.start`、`pomodoro.pause`、`pomodoro.resume`、`pomodoro.reset`、`pomodoro.status`。開始目前階段，不接受自訂分鐘數。 |
| 碼表 | 一組碼表，可開始、暫停、繼續、重設。離線與翻頁時繼續，重開機歸零。 | 第一階段提供 `stopwatch.start`、`stopwatch.pause`、`stopwatch.resume`、`stopwatch.reset`、`stopwatch.status`。 |
| 鬧鐘與提示聲 | 本機每日鬧鐘可啟用、改時間、跳過下一次、恢復、調整響鈴分鐘。HTTPS 配對可接收 App 派送的單次、每日與指定星期鬧鐘。另有倒數及番茄鐘到期聲、試響、microSD `alarm.wav` 與內建鈴聲。 | 第一階段只加入 `sound.stop`。日後讀取本機鬧鐘可增加 `daily_alarm.status`。若要變更每日鬧鐘或 Server 排程，分別沿用本機同步與 Server 既有控制流程。 |
| 時鐘與世界時間 | 本機時間、日期、星期、RTC、手動校時、網路或 Server 校時。世界時鐘從九個城市選三個。 | 後續可加 `clock.status` 與 `display.show_page`。城市選擇與時間設定維持既有操作。 |
| 行事曆與提醒 | 本機月曆與繁中農曆、節氣。配對後依群組同步行事曆、備忘、提醒輪播，並顯示近期派送鬧鐘。 | 可開啟行事曆頁。需要新增行程或提醒時，Server 使用現有控制操作和權限。 |
| 溫濕度、電量與連線 | 有溫度、濕度、電池電壓估算和 Wi-Fi 狀態。 | 後續可加 `environment.status`，回傳量測時間與尚無讀值的狀態。 |
| 螢幕、設定與語音 | 400 × 300 單色畫面，有頁面與狀態列設定、三種介面語言、Wi-Fi 設定、配對、Hey Jarvis 與語音測試頁。 | 後續可加頁面切換及暫時繪圖。配網、配對、更新與憑證維持既有入口。 |

計時狀態與按鍵共用，語音不依賴目前所在頁面。同步而來的鬧鐘只在已取得的有效租約內運作，本機每日鬧鐘及計時工具可獨立運作。[RLCD 使用手冊](../../firmware/rlcd-clock/使用手冊.md)、[計時工具](../../firmware/rlcd-clock/clock_tools.h)、[裝置鬧鐘同步](../api/mobile-api.md#裝置同步)

## 裝置如何回報能力

沿用逐台 Bearer 驗證的 `GET/POST /api/v2/device/voice`。韌體透過現有就緒查詢送出 `X-WebClock-Actions`，格式為協議版本、空格、逗號分隔的 `動作@版本`。能力僅在語音交換時使用，保留原本定期回報的頻率與格式。[韌體上傳](../../firmware/components/webclock/webclock.cpp#L269)、[Server 語音路徑](../../webclock/api/voice.py#L155)

1. Server 支援此協議時回 `action_protocol: 1`，桌鐘才在 WAV 請求帶上完整能力、`X-WebClock-Voice-Id` 和正在發聲時的 `X-WebClock-Sound`。缺少協議回應時沿用既有轉錄。
2. Server 的上限是 4 KiB 與 64 個唯一動作。從憑證取得資料所有者與裝置，不將裝置名稱或祕密交給模型。每次使用本次回報與 Server 核准目錄的交集，能力清單不落盤。
3. 新功能增加韌體處理器和 Server 目錄項目。參數單位、範圍、語意和前置狀態由 Server 提供。相容擴充保留動作版本，改變必填參數或既有效果時提升版本。Server 對未知動作及未知動作版本不開放執行。

能力回報示例，清單節錄。

```text
X-WebClock-Actions: 1 timer.start@1,pomodoro.status@1,stopwatch.pause@1,sound.stop@1
X-WebClock-Voice-Id: 69e3281731e14367bc511a126c455500
X-WebClock-Sound: alarm,timer
```

## LLM 如何解析與執行

一般指令沿用 `Hey Jarvis → WAV → /api/v2/device/voice → STT`。Server 優先比對停鈴的固定說法，再接受「開始番茄鐘」、「暫停碼表」、「查詢倒數」等固定指令。其餘自然語句可由已設定的 LLM 解析。模型只取得核准的動作定義及轉錄文字，每次回傳一個 `call`、`clarify` 或 `unsupported`。韌體再次驗證參數及當下狀態。管理頁的手動音檔測試維持轉錄用途。[Server 動作目錄](../../webclock/services/voice_actions.py)、[語音 API 測試](../../tests/test_voice.py)

### 啟用自然語句解析

先在「系統 → 語音設定」啟用錄音辨識，再於 Server 的 `.env` 設定以下兩項並重啟服務。使用 Docker 時填容器可連到的模型網址。此端點會收到文字和動作定義。若需要 API 金鑰，使用 `WEBCLOCK_VOICE_LLM_API_KEY` 並使用 HTTPS。

```dotenv
WEBCLOCK_VOICE_LLM_URL=http://127.0.0.1:11434/v1/chat/completions
WEBCLOCK_VOICE_LLM_MODEL=填入已安裝的模型名稱
```

| 動作範例 | 提供給模型的資訊及桌鐘的執行規則 |
| --- | --- |
| `timer.start` | `duration_seconds` 可省略，若提供須是 1–5,999 的整數。省略時用桌鐘已存的預設值。「幫我倒數三分半」給 `210`。只從待開始或已結束狀態開始，已運行或暫停時保留原倒數並回報。 |
| `timer.pause`／`timer.resume`／`timer.reset` | 無參數。暫停保留剩餘秒數，繼續從暫停值運行，重設回到待開始。開始、暫停與繼續有明確前置狀態，重送不會把暫停切回運行。桌鐘收到指令時若已到期，先以到期狀態處理。 |
| `pomodoro.start`／`pomodoro.status` | 無參數。開始目前待啟動階段。「番茄鐘到哪了」查詢 `phase`、`stage`、`round`、`remaining_seconds`。明確要求「做一個二十分鐘番茄鐘」時說明固定時段，讓使用者決定是否改用一般倒數。 |
| `stopwatch.pause`／`stopwatch.status` | 無參數。暫停保留讀數，查詢回 `phase` 與 `elapsed_ms`。只說「暫停一下」且沒有明確對象時，請使用者說出要暫停的計時工具。 |
| `sound.stop` | 交由固定詞處理。無聲響時回報沒有聲音可停，維持原設定。 |

Server 可把以下 `timer.start` 目錄項目交給模型，並用同一份欄位限制驗證輸出。`action` 是 WebClock 的動作 ID，模型供應商可透過結構化輸出或固定名稱的工具回傳它。

```json
{
  "action": "timer.start",
  "description": "開始本桌鐘的倒數計時。用秒表示時間，省略則用裝置預設。計時中或已暫停時不覆蓋。範例：倒數三分半是 210 秒。",
  "parameters": {
    "type": "object",
    "properties": {"duration_seconds": {"type": "integer", "minimum": 1, "maximum": 5999}},
    "additionalProperties": false
  }
}
```

例句「幫我倒數三分半」的模型輸出。

```json
{"kind":"call","action":"timer.start","arguments":{"duration_seconds":210}}
```

Server 完成參數及授權檢查後，沿用同一個 HTTP 回應加上 `command`，不等待定期狀態回報。

```json
{
  "text": "幫我倒數三分半",
  "command": {
    "id": "f4b5c91e093d457298e1aab26fb6067d",
    "voice_id": "69e3281731e14367bc511a126c455500",
    "action": "timer.start",
    "version": 1,
    "arguments": {"duration_seconds": 210}
  }
}
```

- Server 在等待 STT 或 LLM 後重查配對授權與語音設定。韌體只接收仍在等待的語音 ID 及已知的動作版本，再交回主迴圈。自送出開始計時，停鈴備援最多 8 秒，一般指令最多 12 秒。Server 在記憶體暫時保留語音 ID，拒絕重送；桌鐘重開機即清除等待中的指令。
- 裝置執行後用同一 Bearer `POST /api/v2/device/voice/result` 回報 `id`、`status` 及可適用的 `phase`、`seconds`、`stage`、`round`。狀態有 `applied`、`invalid_state`、`expired`。Server 核對簽發時的裝置配對範圍。「語音設定」的錄音歷史會分別顯示等待回報與已執行。

### 螢幕繪圖擴充

日後可新增 `display.overlay` 與 `display.clear_overlay`。`display.overlay` 接受有限的 `text`、`line`、`rect` 圖元及顯示秒數。先支援本機可用字型、黑白色與整數座標，讓 Server 依裝置目錄提供的安全區域、圖元數與時間上限驗證，韌體畫入獨立暫時圖層。到期、切頁或響鈴時移除，保留停鈴畫面和原本的頁面操作。可先以 16 個圖元、1–30 秒為上限進行原型驗收。[現有 RLCD 顯示設定](../../firmware/rlcd-clock/clock.yaml#L431)

## 不等 LLM 的指令

固定詞與目前發聲來源相符才執行。轉錄路徑只正規化大小寫、全半形、標點與明列的用詞變體，再比對整句。保留否定詞。用來停止當次聲音的語句與永久停用鬧鐘、略過下一次、暫停計時分開。「取消鬧鐘」可能是停鈴或改排程，應請使用者補明確。

| 使用者說法 | `sound.stop` 執行範圍 |
| --- | --- |
| 「停止鬧鐘」、「停鬧鐘」 | 目前在響的本機每日鬧鐘與 App 派送鬧鐘。保留排程和去重紀錄。 |
| 「停止倒數提示音」 | 目前在響的倒數到期提示。保留計時已完成的狀態。 |
| 「停止番茄鐘提示音」 | 目前在響的番茄鐘到期提示。保留已推進的階段，等待使用者啟動。 |
| 「停止試響」 | 結束本次試響並回到鬧鐘選單。 |
| 「停鈴」、「停止提示音」 | 「停鈴」停止此次語音視窗涵蓋的當前聲響。「停止提示音」可停止倒數、番茄鐘到期提示或試響。 |

統一按鍵及語音的停鈴操作，按鍵仍沿用原本的確認流程。錄到指令時綁定當時的發聲識別碼與來源。執行時只停止仍相符的那一次，保留稍後才開始的聲音與未播放的提示。已停止時回報無變更，不能讓延遲回應停止下一次鬧鐘。[現有按鍵停鈴](../../firmware/core/desk.yaml#L184)、[到期提示佇列](../../firmware/rlcd-clock/clock_tools.h#L245)、[試響截止](../../firmware/rlcd-clock/clock_tools.h#L260)

## 響鈴時收音與延遲

舊韌體在聲響期間暫停麥克風。新的 RLCD 韌體由同一組 I²S 通道同時收音與播放，使用實際送往 DAC 的播放訊號做 ESP-SR 回音消除，喚醒後短暫降低鈴聲音量以便聽清楚。桌鐘在 USB 或手機設定期間仍暫停語音。[RLCD 雙工驅動](../../firmware/components/rlcd_audio/rlcd_audio.cpp)、[現有音訊配置](../../firmware/rlcd-clock/audio.yaml)、[ESP32-S3 I²S 全雙工](https://docs.espressif.com/projects/esp-idf/en/stable/esp32s3/api-reference/peripherals/i2s.html#full-duplex)

1. 本機使用 `Stop` 關鍵詞。只有發聲且經 Hey Jarvis 喚醒後的短時間內可執行。喚醒當下保存聲響來源和開始時間，避免晚到的辨識停掉下一次鬧鐘。這個視窗獨立於背景的錄音上傳，即使舊請求尚在等待，仍能用英文 `Stop` 停聲。[OHF-Voice Stop 模型](https://github.com/OHF-Voice/micro-wake-word/releases/tag/stop)
2. 已配對並啟用語音上傳時，響鈴中的中文指令會在短錄音轉錄後整句比對，命中即回 `sound.stop`。這條路徑依賴網路與 STT，使用者也可直接按鍵停鈴。裝置只處理喚醒當時那次聲響。
3. 免喚醒的中文本機辨識還需另一個適合裝置的模型。加入前須能分辨真人指令與自訂鈴聲，也要確認模型大小及裝置即時處理能力。[Espressif MultiNet](https://docs.espressif.com/projects/esp-sr/en/latest/esp32s3/speech_command_recognition/README.html)

優先驗收本機停鈴。暫定在 1 公尺、正常音量和最大音量測試，每個必要聲源在不同播放時點重複取樣，記錄句尾到喇叭停止的延遲，目標 p95 ≤ 0.8 秒。另記錄每種聲源的命中率與樣本數，初始目標 ≥ 95%。逐項涵蓋本機鬧鐘、App 鬧鐘、倒數、番茄鐘、試響，並測自訂 WAV、斷網、音訊起始重疊、同時發聲、背景人聲、「不要停止鬧鐘」和含停鈴詞的自訂錄音。負向樣本出現誤停即重調模型或音訊流程。Server 備援分開量測句尾、STT 完成、裝置收到指令及實際停聲。相容驗收包括新舊韌體與 Server 混搭、撤銷／移組、重送、裝置重啟及模型回傳越界參數。實機量測通過後才能標示支援響鈴中語音停鈴。
