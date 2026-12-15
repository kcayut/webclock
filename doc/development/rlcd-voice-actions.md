# RLCD 語音控制設計

配對後，說 **Hey Jarvis** 或自訂喚醒詞，等「聆聽中」出現後再說指令。語音轉指令支援繁體中文、英文與日文，可操作倒數、番茄鐘、碼表、桌鐘頁面，也可新增鬧鐘、WebClock 行事曆與提醒。配置文字轉語音後可報時。響鈴時同樣可喚醒，再說「停止」、「關掉」等短句。無法連上 WebClock 時仍可用 **Hey Jarvis → Stop**，由桌鐘本機辨識。文生圖與畫面顯示是後續擴充。

## 現有能力與語音操作

| 能力 | 現有韌體行為 | 建議的語音操作 |
| --- | --- | --- |
| 倒數 | 最多三組，每組 1–5,999 秒。離線與翻頁時繼續計時。重開機保留最多六筆常用時間（預設 04:30、12:30）和第 1 組手動設定的時間（預設 5 分鐘）。 | 提供 `timer.start`、`timer.pause`、`timer.resume`、`timer.reset`、`timer.status`。另回報 `timer.multi@1` 的裝置可用編號或名稱指定一組。 |
| 番茄鐘 | 可記住最多六組專注、短休與長休時間，各 1–99 分鐘。前三輪接短休，第四輪接長休。完成時提示並等待開始下一段。重設回第一輪。 | 提供 `pomodoro.start`、`pomodoro.pause`、`pomodoro.resume`、`pomodoro.reset`、`pomodoro.status`。語音沿用裝置選定的時間。 |
| 碼表 | 左鍵直接開始、暫停或繼續，暫停後可重設。離線與翻頁時繼續，重開機歸零。 | 提供 `stopwatch.start`、`stopwatch.pause`、`stopwatch.resume`、`stopwatch.reset`、`stopwatch.status`。 |
| 鬧鐘與提示聲 | 本機每日鬧鐘及 Server 派送鬧鐘。另有倒數及番茄鐘到期聲、試響、microSD `alarm.wav` 與內建鈴聲。 | `sound.stop` 停本次，`alarm.create` 新增收音桌鐘的 Server 排程。 |
| 時鐘與世界時間 | 本機時間、日期、星期、RTC、手動校時、網路或 Server 校時。世界時鐘可選 1–6 個不同時區的城市，調整順序、日期及時差顯示。 | `clock.speak_time` 用裝置目前介面語言播報台北時間。城市選擇與校時維持既有操作。 |
| 行事曆與提醒 | 本機月曆與繁中農曆、節氣。配對後同步行事曆、備忘與提醒輪播。 | `calendar.create` 新增本機 WebClock 行程，`reminder.create` 新增桌鐘提醒。 |
| 溫濕度、電量與連線 | 有溫度、濕度、電池電壓估算和 Wi-Fi 狀態。 | 後續可加 `environment.status`，回傳量測時間與尚無讀值的狀態。 |
| 螢幕、設定與語音 | 400 × 300 單色畫面，有頁面與狀態列設定、三種介面語言、Wi-Fi 設定、配對、Hey Jarvis 與語音測試頁。 | `display.next` 跳過隱藏頁。`display.show_page` 可暫時開啟指定頁，不寫入顯示偏好。`display.confirm` 限一般操作，配對與編輯草稿須按實體鍵確認。 |

計時狀態與按鍵共用，語音不依賴目前所在頁面。同步而來的鬧鐘只在已取得的有效租約內運作，本機每日鬧鐘及計時工具可獨立運作。[RLCD 使用手冊](../../firmware/rlcd-clock/使用手冊.md)、[計時工具](../../firmware/rlcd-clock/clock_tools.h)、[裝置鬧鐘同步](../api/mobile-api.md#裝置同步)

## 裝置如何回報能力

沿用逐台 Bearer 驗證的 `GET/POST /api/v2/device/voice`。韌體透過現有就緒查詢送出 `X-WebClock-Actions`，格式為協議版本、空格、逗號分隔的 `動作@版本`。能力僅在語音交換時使用，保留原本定期回報的頻率與格式。[韌體上傳](../../firmware/components/webclock/webclock.cpp)、[Server 語音路徑](../../webclock/api/voice.py)

1. Server 支援此協議時回 `action_protocol: 1`，桌鐘才在 WAV 請求帶上完整能力、`X-WebClock-Voice-Id` 和正在發聲時的 `X-WebClock-Sound`。缺少協議回應時沿用既有轉錄。
2. Server 的上限是 4 KiB 與 64 個唯一動作。從憑證取得資料所有者與裝置，不將裝置名稱或祕密交給模型。每次使用本次回報與 Server 核准目錄的交集，能力清單不落盤。
3. 新功能增加韌體處理器和 Server 目錄項目。參數單位、範圍、語意和前置狀態由 Server 提供。相容擴充保留動作版本，改變必填參數或既有效果時提升版本。Server 對未知動作及未知動作版本不開放執行。

能力回報示例，清單節錄。

```text
X-WebClock-Actions: 1 timer.start@1,timer.pause@1,timer.multi@1,pomodoro.status@1,stopwatch.pause@1,sound.stop@1
X-WebClock-Voice-Id: 69e3281731e14367bc511a126c455500
X-WebClock-Sound: alarm,timer
```

### 多組倒數

- `timer.multi@1` 是能力標記。裝置須同時回報對應的 `timer.*@1` 動作。只用固定口令取出目標，模型不能選組或增加參數。舊版收到指定組別的要求時，伺服器會拒絕該要求。
- `slot` 是 1–3 的整數。`label` 限 `noodles`、`tea`、`laundry`、`oven`、`nap`。`additional: true` 只適用於有明確秒數的 `timer.start`。三種指定方式互斥。
- 「泡麵倒數三分鐘」給 `{"label":"noodles","duration_seconds":180}`。「暫停第二組倒數」給 `{"slot":2}`。「再倒數三分鐘」給 `{"additional":true,"duration_seconds":180}`。
- 多組並存時，暫停、繼續、重設、查詢都要指定一組。沒有指定的計時要求若與執行中或暫停中的原始時長相同，須明說「再倒數」。不同時長可開新組。沒有空位時保留所有現有倒數。
- 只有裝置知道目前的組別與計時狀態。同時到期時依組號提示，再處理番茄鐘。排程鬧鐘會優先響鈴，結束後接回被中斷的計時提示。

## LLM 如何解析與執行

桌鐘喚醒後以配對憑證上傳 WAV 到 `/api/v2/device/voice`。Server 先轉錄，再依下列順序判斷。

1. 響鈴時只接受對應的停鈴詞。一般狀態先查完整口令，例如「請切換到下一頁」、「開始番茄鐘」、「倒數三分半」或「明天早上七點半叫我起床」。鬧鐘和倒數的數字、單位與時段由 Server 解析，固定口令不需要 LLM。
2. 其他說法必須能對應到單一功能。Server 排除否定、跨裝置、複合或不支援的要求，只提供該台裝置已宣告且 Server 核准的候選操作。Ollama 可以選擇動作或要求重說，不能產生參數。需要填寫時間、秒數或標題時，地端設定只執行查表可辨識的句型。
3. 雲端與 OpenAI 相容模型可回傳結構化參數。Server 檢查欄位、型別、範圍與原話，丟棄未知動作、額外欄位、重複欄位和無法核對的內容。語音不提供任意工具、MCP 寫入憑證或自訂目標。
4. 傳送指令或寫入前重新檢查配對和設定。桌鐘再檢查動作版本、當次錄音編號、參數、時限與目前狀態。管理頁手動上傳只做轉錄。管理者可在「測試與錄音」確認解析來源和執行回報。

[Server 動作目錄](../../webclock/services/voice_actions.py) · [語音 API 測試](../../tests/test_voice.py)

### 時間與目標桌鐘

Server 以收到錄音時的台北時間為基準。未指定日期或早晚的時刻，選最近的未來時間。下午 16:00 說「幫我設定 10:30 的鬧鐘」會設為當天 22:30。「幫我設定明天 10:30 的鬧鐘」會設為隔天 10:30。指定明天或日期且只有 1–12 點時，按早上的時間解讀。若明確指定的時間已過，請重新說出時間。「晚上十二點」有跨日歧義，請說「明天凌晨十二點」或明確指定日期和 00:00。

鬧鐘預設單次。「每天早上七點」、「每週一上午八點」或「工作日上午九點」會採用明示的重複規則。週期指令的 1–12 點要說早晚。日期、週期或目標不確定時，語音紀錄會提示重說。新增本機行程沒有指定結束或長度時預設一小時。定時提醒會在指定時間起於桌鐘顯示。

語音操作只限收音的桌鐘。Server 從通過 HTTPS 驗證的逐台憑證取得裝置與擁有者，模型無法指定目標。要求操作其他桌鐘或全部裝置時不執行。計時器等本機指令在該次請求回覆，排程、行事曆與提醒儲存後由同一台裝置同步。舊韌體輪詢跨裝置倒數的 `/voice/pending` 會收到 `409 not_ready` 並降低輪詢頻率。外部程式透過 MCP 或 Control API 使用原有的獨立授權。

### 自訂詞的訓練與傳送

新版 RLCD 可以在[語音訓練頁](rlcd-voice-training.md)跟著提示逐句錄音、驗證、保存版本並切換。下列是原有的單詞設定流程。

[操作說明](../../firmware/rlcd-clock/使用手冊.md#語音設定)涵蓋本機、管理頁和桌鐘上傳。喚醒詞與緊急停鈴詞分別使用 `wake` 和 `stop`。兩條無線路徑都需要 HTTPS，裝置端只能使用逐台配對憑證，多帳號模式限管理員自己的 RLCD。自訂詞不進入轉錄、語音紀錄、LLM 或裝置指令流程。

- 管理頁在瀏覽器內訓練。選定裝置並按下傳送後，`POST /api/voice/phrases/<kind>/<device_id>` 送出神經模型、前三次的特徵與第一段重播音訊。伺服器核對 CSRF 與裝置修訂，暫存在記憶體，供該裝置透過 `GET /api/v2/device/voice/phrases/<kind>` 取用一次。最長五分鐘，逾期、服務重啟或下載中斷後要重新傳送。
- 使用「配對後傳送」時，裝置透過原有的 `GET /api/v2/device/voice/pending?phrases=1` 查詢，回應只指明有待取的 `wake` 或 `stop`。沒有待取項目時回傳 204。裝置離開選單且閒置時才下載，管理頁顯示的下載請求無法證明已儲存。舊韌體仍須手動接收。
- 裝置選擇「錄音後上傳伺服器訓練」並按鍵確認後，向同一裝置路徑送出 POST。四次錄音各含 16 kHz 收音擷取的特徵和 8 kHz 壓縮音訊。新版桌鐘宣告支援格式 2，伺服器用前三段訓練 MLP，第四段獨立驗證通過後直接回傳模型、前三段特徵和第一段錄音。舊韌體仍使用原有 DTW 流程。請求結束後不留訓練錄音。
- 裝置驗證詞種、尺寸、各次錄音的一致性與另一個用詞的差異。收到資料只進入預覽，按鍵確認才會把辨識資料與重播音訊一起寫入 NVS。每次套用都不改動另一個詞。舊格式仍可載入。

### 設定語音模型

在「時鐘設定 → 語音設定 → 模型設定」分別選擇 STT、LLM、TTS 的服務商和模型，或用「快速套用組合」帶入 OpenAI、DeepSeek 或 Wyoming 搭配 Ollama。名稱可以自行輸入。按「儲存模型」後，使用中的階段立即切換。初次使用還要到下方選「使用上方的轉錄模型」並按「啟用所選模型」。停用語音會保留模型選擇。設為「停用此階段」的 LLM 仍可使用內建口令查表。

網頁設定由管理者儲存在自己的 `voice-settings.json`。多帳號模式限管理員，自用模式請限制管理頁的存取範圍。網頁只接受內建雲端服務與免金鑰的區網位址，API 金鑰保留在伺服器環境變數。區網相容服務的位址可使用根目錄或 `/v1`。恢復個別階段的 JSON 或環境設定時，選「伺服器預設」並儲存。管理頁會顯示各階段的預設服務商或未指定時的行為。使用本機 Whisper 或另外指定 Wyoming 時，頁面會分開列出已儲存的模型和實際轉錄來源。

`GET /api/voice` 回傳有效模型 `models`、網頁覆寫前的 `defaults`、帳號選擇 `selection` 和 `revision`。同源管理頁用 CSRF token 與 `X-Voice-Revision` 呼叫 `POST /api/voice/models`，傳入要覆寫的階段物件，未列的階段使用伺服器預設。`{}` 會清除全部網頁覆寫。舊版設定回傳 409。此操作不會自動啟用錄音或改寫伺服器的模型檔。

#### 網頁上傳與編輯 JSON

在「模型設定」按「編輯 JSON」。編輯器會帶入表單選擇，可直接修改，或按「匯入 JSON 檔」讀取 UTF-8 檔案（上限 8 KB）。選檔後仍可修改，按「上傳並儲存 JSON」才會取代這個帳號的模型選擇。兩種下載範例都可直接匯入。請勿貼上金鑰。網頁只接受內建服務的預設金鑰變數名，儲存時會省略此欄位。若其他頁面先儲存，按「讀取最新設定」可保留草稿和試聽，核對新設定後再手動送出。

「測試與錄音」可用麥克風錄音或選擇瀏覽器可解碼的音檔，最多 30 秒、8 MB。麥克風需要 HTTPS 或 localhost。可先在瀏覽器試聽，按「開始辨識」時才會以 16 kHz、16-bit、單聲道 PCM WAV 送到 `POST /api/voice/test`。轉錄使用目前啟用的服務，雲端服務也會收到音檔。測試不派送指令，也不加入桌鐘的錄音歷史。

#### 指令模擬器

在「語音設定 → 測試與錄音」直接輸入文字，或從辨識結果、裝置錄音帶入。預設只查表。管理者勾選允許 LLM 後，只有查表未命中且符合限制的文字才會交給已設定的模型。模擬不傳送裝置指令、不產生語音回覆、不寫入排程或裝置錄音歷史。

- `GET /api/voice/simulate` 列出目前帳號可管理的已配對 RLCD。模擬和錄音播放均會核對有效配對。
- `POST /api/voice/simulate` 需要同源管理權限、CSRF token 和 `X-Voice-Revision`。例如 `{"text":"暫停第二組倒數","device_id":"","sound":"","use_model":false}`。選填的 `sound` 可為空字串、`alarm`、`timer`、`pomodoro` 或 `preview`。
- 指定裝置時會使用記憶體中最近一次錄音回報的能力。未回報過或未選裝置時標示 `example`，僅供預覽。舊裝置只傳錄音時回 `transcript_only`。預覽成功不表示實機目前可以執行。
- 結果提供原文、查表文字、解析方式、耗時、動作與參數。排程時間以台北時間預覽。錄音紀錄另列轉錄耗時與裝置執行回報。伺服器重啟或清除錄音後，能力紀錄也會清除。

#### 進階伺服器設定

若要使用外部相容端點或自訂金鑰變數，按「編輯 JSON」，下載雲端或地端 JSON 範例。將檔案存為 `voice-providers.json`，放在伺服器的資料目錄，也就是 `settings.json` 所在目錄（預設 `webclock_state/`，可由 `WEBCLOCK_STATE_DIR` 指定）。三個階段可以混用不同服務，例如用 DeepSeek 解讀自然語句並讀出回覆，搭配區網 Wyoming 轉錄。

```json
{
  "llm": {"provider": "deepseek", "model": "deepseek-flash"},
  "stt": {"provider": "wyoming", "url": "tcp://192.168.10.20:10300"},
  "tts": {"provider": "deepseek", "voices": {"zh": "stella"}}
}
```

| 供應商 | 設定方式 |
| --- | --- |
| `openai` | 填 `model`。STT 可用 `gpt-transcribe`。TTS 目前使用舊版 Speech API，其模型預計於 2027 年 1 月 6 日關閉。預設讀取 `OPENAI_API_KEY`。 [停用公告](https://developers.openai.com/api/docs/deprecations) |
| `deepseek` | LLM 填 `model`。STT 與 TTS 填 `provider` 即可，語音模型由供應商決定。TTS 的 `voices` 可選 `stella`（預設）或 `tide`。預設讀取 `DEEPSEEK_API_KEY`。 |
| `openai-compatible` | 填 `base_url`（例如 `http://127.0.0.1:11434/v1`）和服務上的 `model`。依階段使用 `/chat/completions`（須支援 JSON 物件）、`/audio/transcriptions`（須回傳 `text`）或 `/audio/speech`（須回傳 16-bit PCM WAV）。TTS 可用 `voices` 分別指定 `zh`、`en`、`ja` 的音色。無金鑰的 `localhost` 或私有 IP 服務可用 HTTP。Docker 內請填容器可連到的網址。 |
| `ollama` | 僅供 LLM。填 `base_url` 和已安裝的 `model`。使用 localhost 或私有 IP 的根網址，WebClock 會呼叫 `/api/chat`。禁止金鑰與重新導向。 |
| `wyoming` | 僅供 STT 使用。填 `url` 並使用可信任的區網或本機 IP。選填 `language`，可填 `device` 跟隨桌鐘，或固定 `zh`、`en`、`ja`。省略時由辨識服務決定。 |
| `off` | 停用該 JSON 階段。LLM 停用後，桌鐘仍可辨識內建的固定指令。 |

地端範例使用 Wyoming、Ollama 與文字回覆。先在語音主機準備 Wyoming Whisper 和 `qwen2.5:0.5b-instruct`，確認 WebClock Server 能連線。同機執行時可使用以下設定。若分開部署，請使用受保護的區網或通道，將範例中的位址改為 WebClock 可以連到的端點。

```json
{
  "stt": {"provider": "wyoming", "url": "tcp://127.0.0.1:10300", "language": "device"},
  "llm": {"provider": "ollama", "base_url": "http://127.0.0.1:11434", "model": "qwen2.5:0.5b-instruct"},
  "tts": {"provider": "off"}
}
```

只用固定口令時，可把 `llm` 也設成 `{"provider":"off"}`。啟用 Ollama 時，每個 WebClock 處理程序一次只送出一筆推論，要求使用一條執行緒、1,024 個 token 的上下文，閒置兩分鐘後釋放模型。辨識失敗或逾時會停止這次操作。地端範例不會自動將音檔或文字轉送至雲端。

金鑰放在服務環境變數或伺服器的 `.env`。若要自訂變數名稱，在該段加入 `"api_key_env": "MY_VOICE_API_KEY"`。有金鑰的端點必須使用 HTTPS。使用伺服器預設的階段會在下一次語音請求套用 JSON 改動，修改環境變數後需重啟 WebClock。省略 `llm` 或 `tts` 時，WebClock 繼續讀取既有的 `WEBCLOCK_VOICE_LLM_*` 或 `WEBCLOCK_VOICE_TTS_*`。可攜式備份獨立處理使用者資料，遷移語音模型時請一併搬移伺服器的 JSON 和所需環境變數。[環境變數範例](../../.env.example)

在頁面選「伺服器預設」並儲存，啟用上方的轉錄模型，再到「測試與錄音」錄音或選擇音檔驗證。也可繼續選擇本機 Whisper 或手動設定 Wyoming。STT 會收到完整錄音，LLM 會收到轉錄文字及允許的操作，TTS 會收到要播放的回覆文字。報時語言由桌鐘介面語言決定。 [OpenAI 轉錄](https://developers.openai.com/api/docs/guides/speech-to-text) · [OpenAI 語音合成](https://developers.openai.com/api/docs/guides/text-to-speech) · [DeepSeek 轉錄](https://api-docs.deepseek.com/guides/asr/) · [DeepSeek 語音合成](https://api-docs.deepseek.com/guides/tts/)

### 收件提示與執行回覆

桌鐘收到有效指令時會播一聲輕提示音。短錄音未達有效語音門檻，或 Server 未辨識出可執行的指令時，會維持靜音。提示音與回覆語音共用現有音訊輸出，響鈴優先。

支援 `feedback.show@1` 的桌鐘會在語音回應接到 `feedback_id`。桌鐘執行後先回報結果，再用自己的 Bearer 憑證查詢 `GET /api/v2/device/voice/feedback/<id>`。已儲存的排程、行程與提醒可以直接查詢。尚未收到本機動作的執行回報時，查詢回 `202`。

查表與 Ollama 指令使用內建的簡短回覆，不再呼叫 LLM。其他模型解析的指令可由同一模型根據已完成的結果產生一句短回覆。文字顯示在原本的聆聽提示位置。已設定文字轉語音時，桌鐘也會播報這句回覆。模型暫時無法使用時，顯示簡短的本地化提示。報時的文字與語音共用 Server 算出的時間。指令執行與後續收音都不等待回覆產生或播放。

各頁的說法請看[繁體中文](../guides/guide.md#rlcd-voice)、[English](../guides/guide_en.md#rlcd-voice) 或 [日本語](../guides/guide_jp.md#rlcd-voice)。裝置上也可開啟「語音設定 → 指令說明」。

- 切頁可說「下一頁」、Next page 或「次のページへ」。
- 一般確認可說「確定」、Confirm 或「決定」。配對仍須按實體鍵確認。
- 報時可說「現在幾點？」、What time is it? 或「今何時ですか？」。

若轉錄開頭保留了 Hey Jarvis 或常見誤聽 Hey Jebus，查表前會略過一次喚醒詞。原始轉錄、送給模型的文字和提醒內容都會保留。

| 動作範例 | 提供給模型的資訊及桌鐘的執行規則 |
| --- | --- |
| `timer.start` | `duration_seconds` 可省略，若提供須是 1–5,999 的整數。省略時用該組預設時間。「幫我倒數三分半」給 `210`。只從待開始或已結束狀態開始，已運行或暫停的組別不會被覆蓋。 |
| `timer.pause`／`timer.resume`／`timer.reset`／`timer.status` | 可依[多組倒數](#多組倒數)指定目標。暫停保留剩餘秒數，繼續從暫停值運行，重設回到待開始。重送暫停不會切回運行。查詢回傳該組目前狀態與秒數。 |
| `pomodoro.start`／`pomodoro.status` | 無參數。依裝置的常用時間開始目前待啟動階段。「番茄鐘到哪了」查詢 `phase`、`stage`、`round`、`remaining_seconds`。帶分鐘數的番茄鐘指令不執行。請先在裝置的「番茄鐘 → 常用時間」設定各階段分鐘數。 |
| `stopwatch.pause`／`stopwatch.status` | 無參數。暫停保留讀數，查詢回 `phase` 與 `elapsed_ms`。只說「暫停一下」且沒有明確對象時，請使用者說出要暫停的計時工具。 |
| `sound.stop` | 交由固定詞處理。無聲響時回報沒有聲音可停，維持原設定。 |

使用雲端或 OpenAI 相容後端時，Server 把 `timer.start` 等核准的目錄項目交給模型，並用同一份欄位限制驗證輸出。以下節錄送給模型的 `actions`。模型在 JSON 回應中用 `action` 指定 WebClock 的動作 ID。

```json
{
  "timer.start": {
    "description": "開始一組倒數計時。用秒表示時間，省略則用裝置預設。計時中或已暫停時保留原計時。",
    "parameters": {
      "duration_seconds": {"type": "integer", "minimum": 1, "maximum": 5999}
    }
  }
}
```

例句「幫我倒數三分半」直接查表，得到以下結果。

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

### 語音生圖與顯示規劃

「畫一隻戴帽子的貓」可由 LLM 解析成生圖動作與圖片描述。Server 先接受語音請求，再用背景工作呼叫已設定的文生圖服務，圖片完成後才交付。預設送往接收語音的桌鐘，交付前重新核對裝置配對及顯示能力。

Server 依目標面板縮放並轉成可顯示的點陣圖。RLCD 可用 400 × 300 的黑白圖，緊密排列時約 15 KB。韌體收到後在獨立的圖片頁顯示，使用者可按鍵離開。鬧鐘與停鈴畫面保有顯示優先權。[現有 RLCD 顯示設定](../../firmware/rlcd-clock/clock.yaml#L507)

## 不等 LLM 的指令

固定詞與目前發聲來源相符才執行。轉錄路徑只正規化大小寫、全半形、標點與明列的用詞變體，再比對整句。保留否定詞。用來停止當次聲音的語句與永久停用鬧鐘、略過下一次、暫停計時分開。「取消鬧鐘」可能是停鈴或改排程，應請使用者補明確。

| 使用者說法 | `sound.stop` 執行範圍 |
| --- | --- |
| 「停止鬧鐘」、「停鬧鐘」 | 目前在響的本機每日鬧鐘與 App 派送鬧鐘。保留排程和去重紀錄。 |
| 「停止倒數提示音」 | 目前在響的倒數到期提示。保留計時已完成的狀態。 |
| 「停止番茄鐘提示音」 | 目前在響的番茄鐘到期提示。保留已推進的階段，等待使用者啟動。 |
| 「停止試響」 | 結束本次試響並回到鬧鐘選單。 |
| 「停止」、「關掉」、「停鈴」 | 停止此次語音視窗涵蓋的當前聲響。 |
| 「停止提示音」 | 停止倒數、番茄鐘到期提示或試響。 |

統一按鍵及語音的停鈴操作，按鍵仍沿用原本的確認流程。錄到指令時綁定當時的發聲識別碼與來源。執行時只停止仍相符的那一次，保留稍後才開始的聲音與未播放的提示。已停止時回報無變更，不能讓延遲回應停止下一次鬧鐘。[現有按鍵停鈴](../../firmware/core/desk.yaml#L184)、[到期提示佇列](../../firmware/rlcd-clock/clock_tools.h#L245)、[試響截止](../../firmware/rlcd-clock/clock_tools.h#L260)

## 響鈴時收音與延遲

舊韌體在聲響期間暫停麥克風。新的 RLCD 韌體由同一組 I²S 通道同時收音與播放，使用實際送往 DAC 的播放訊號做 ESP-SR 回音消除。桌鐘在 USB 或手機設定期間仍暫停語音。[RLCD 雙工驅動](../../firmware/components/rlcd_audio/rlcd_audio.cpp)、[現有音訊配置](../../firmware/rlcd-clock/audio.yaml)、[ESP32-S3 I²S 全雙工](https://docs.espressif.com/projects/esp-idf/en/stable/esp32s3/api-reference/peripherals/i2s.html#full-duplex)

桌鐘在本機辨識到 **Hey Jarvis** 後，暫停取用這次聲響的待播音訊約 4 秒。日常說話不會觸發暫停。每日鬧鐘、Server 派送鬧鐘、倒數、番茄鐘及試響沿用各自原定的截止時間。若到期時仍在暫停，待播音訊直接清除。實機驗收需測暫停期間到期，以及自訂鈴聲是否會誤觸喚醒詞。

個人停鈴詞可在[裝置設定 → 語音設定](../../firmware/rlcd-clock/使用手冊.md#語音設定)錄製。桌鐘只在本機或伺服器鬧鐘、倒數或番茄鐘響鈴時接受停鈴，跳過試響。可直接說停鈴詞。兩個詞都已設定時，也可連續說「喚醒詞＋停鈴詞」，或先說喚醒詞，等提示音暫停再說停鈴詞。單獨命中喚醒詞只暫停當次播放約 4 秒，原定截止時間不變。這段時間不開啟一般指令錄音，也不啟用英文 Stop 的授權。

連續說時以兩個已存模型分別從句首與句尾判斷，檢查順序及中間有無多餘語音。設定頁的「測試用詞」使用同一組比對條件，結果只更新畫面。實際停鈴會再檢查聲源與當次開始時間，不依賴配對，不送出模型指令，也不播放完成音。聲音比對無法可靠理解否定句，實機驗收要涵蓋同音詞與在兩詞間插入「不」、「不要」等反例。

若真實鬧鐘打斷試說，等原收音期限結束且連續收到 6 幀靜音後，才恢復正式停鈴比對。未響鈴時，普通喚醒後若認出個人停鈴詞，會取消這次指令錄音。錄音達到 8 秒上限但本機仍在比對時，會暫緩上傳。從開始錄音算起達 9 秒仍無結果就放棄這段錄音。

1. 本機使用 `Stop` 關鍵詞。只有發聲且經 Hey Jarvis 喚醒後的短時間內可執行。喚醒當下保存聲響來源和開始時間，避免晚到的辨識停掉下一次鬧鐘。這個視窗獨立於背景的錄音上傳，即使舊請求尚在等待，仍能用英文 `Stop` 停聲。[OHF-Voice Stop 模型](https://github.com/OHF-Voice/micro-wake-word/releases/tag/stop)
2. 已配對並啟用語音上傳時，WebClock Server 在短錄音轉成文字後查固定用語表，命中即在同一個 HTTP 回應送回 `sound.stop`。裝置只處理喚醒當時那次聲響。RLCD 能連到 WebClock 且語音轉錄服務可用時，這條路徑即可運作。WebClock 和轉錄服務都在區網時，外網中斷仍可使用。

優先驗收本機停鈴。暫定在 1 公尺、正常音量和最大音量測試，每個必要聲源在不同播放時點重複取樣，記錄句尾到喇叭停止的延遲，目標 p95 ≤ 0.8 秒。另記錄每種聲源的命中率與樣本數，初始目標 ≥ 95%。逐項涵蓋本機鬧鐘、App 鬧鐘、倒數、番茄鐘、試響，並測自訂 WAV、斷網、音訊起始重疊、同時發聲、背景人聲、「不要停止鬧鐘」和含停鈴詞的自訂錄音。負向樣本出現誤停即重調模型或音訊流程。Server 備援分開量測句尾、STT 完成、裝置收到指令及實際停聲。相容驗收包括新舊韌體與 Server 混搭、撤銷／移組、重送、裝置重啟及模型回傳越界參數。實機量測通過後才能標示支援響鈴中語音停鈴。
