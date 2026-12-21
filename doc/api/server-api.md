# WebClock Server：集中管理與裝置 API

手機或其他個人管理用戶端請參閱 [Mobile API 與離線同步](mobile-api.md)。

程式寫入入口：管理頁「程式存取」(`/integrations`) 核發個別憑證，Home Assistant、AI 與裝置透過 `/api/v1/control/*` 建立／修改鬧鐘及本地事件、設定顯示區間與指定群組／裝置。self 保留區網管理方式，程式仍須憑證；managed 由登入帳號核發自己範圍內的憑證，預設 HTTPS；主機可明確允許內網 HTTP（見[連線設定](../operations/accounts-and-https.md#https)）。顯示配對不自動取得寫入權限。完整契約與例子見[程式寫入 API](control-api.md)。不含音檔上傳。

## B0–B4 管理、群組與受管裝置（2026-10-06）

已提供管理員登入／登出、owner、群組 CRUD、六碼邀請、原子裝置加入、依身份下發的顯示／鬧鐘，以及後台群組面板。既有安裝仍為 `self`；`managed` 由主機端明確啟用。裝置可自行退出，管理員可移組、停用／恢復或刪除個別授權。操作方式見[使用指南](../guides/guide.md)，持久 schema 與更新／還原邊界見 [B0–B1 契約](../development/b0-b1-contract.md)。

`GET /api/time` 只回校時。`GET /api/time?memos=1` 另回 `public_memos`，只含當下可見的公開備忘 `text` 與 `time`，不含對象、帳號、設定、行事曆、私人內容或未來備忘。managed 的 `/api/status` 將這些公開備忘放在 `events`，`next_event` 為 `null`。舊 `/api/v1/device/*` 回 403，`/api/v1/browser-alarms` 回 401。管理登入不能替代裝置憑證。非私人 `/api/health` 提供 `managed_device_schema: 3`、`managed_devices_ready: true`，表示新端點已實作，不表示正式模式切換或實機驗收已完成。以下舊 schema 2 裝置 API 均以 self 模式為前提，現有 ESP codec 不會自動支援 schema 3。

self 模式的 `GET /api/status` 只回傳非預設的鬧鐘效果設定。未回傳 `settings.alarm_flash` 時使用 `pulse`，未回傳 `settings.alarm_vibration` 時使用 `false`。

### 群組管理 API

managed 要管理 session；兩種模式的寫入都要 CSRF。`/schedules#devices` 提供相同操作。

| 路徑 | 方法與用途 |
| --- | --- |
| `/api/v1/groups` | GET 列表；POST 新增，內容選擇預設空 |
| `/api/v1/groups/initialize` | POST 明確建立預設群組並帶入既有內容 |
| `/api/v1/groups/<id>` | GET；PATCH 名稱、啟用狀態、顯示覆寫與內容；DELETE 無成員群組 |
| `/api/v1/groups/catalog` | GET 顯示預設與三類可選內容的 ID／名稱，不含私人來源 URL |
| `/api/v1/groups/<id>/members` | GET 成員授權與安全的觀察欄位，不含憑證 |
| `/api/v1/groups/<id>/invite` | POST 產生或重產；GET 狀態；DELETE 關閉 |
| `/api/management/language` | POST `{"language":"zh-TW"}`，只改瀏覽器 session 的後台語言 |

群組 `display_overrides` 未提供的欄位繼承全域設定，含 `night` 內的逐欄繼承；`false` 與 `0` 是有效覆寫。`content` 包含 `calendar_source_ids`、`manual_note_ids`、`schedule_ids`，並可選填 `calendar_targets`；空陣列代表不選取，文字提醒 ID 保留正整數。群組的顯示語言與後台語言分開。全域顯示語言仍由 `/api/control` 的 `language` 更新。

群組 GET／列表／保存回應附 `revision`，涵蓋群組內容與目前有效顯示設定。PATCH 可加 `revision`；版本不同回 409 `group_settings_changed`，不寫入。全體設定使用 `GET /api/control` 取得 `{settings, revision}`，POST 既有設定物件並帶 `If-Match: "<revision>"`；不符回 409 `settings_changed`，成功回最新 `settings`／`revision`。管理介面固定帶版本，同頁全體設定保存依序送出；未帶版本的舊維護 CLI／API 保留無條件更新相容行為。這些不透明雜湊是目前狀態的比較值，不是變更歷史。

顯示設定另含 `clock_style`，白名單為 `classic`、`flip`、`segment`。缺欄位時使用 `classic`；寫入未知字串、`null`、物件、陣列、布林或數字回 400，不默默改存 `classic`。已移除的 `glass`、`orbit`、`paper` 只作為舊資料與備份的遷移來源，讀取時映射 `classic`，新寫入回 400。群組與裝置的 `display_overrides` 可省略此欄位表示繼承；還原繼承是刪除覆寫，不是寫回 `classic`。另有 `clock_theme`，白名單為 `auto`、`dark`、`light`；`auto` 依樣式使用既有預設（三款皆深色），明確值套用到所有樣式。未知值回 400，缺欄位時使用 `auto`。兩欄都參與既有顯示設定 revision、備份與還原，並依「裝置 → 群組 → 全體預設」計算。

`calendar_targets` 是 `{source_id, uid, scope, recurrence_id}` 物件的陣列，可選 `title` 作顯示標籤；`scope` 為 `series` 或 `occurrence`。系列及非週期行程的 `recurrence_id` 為空字串；週期單次使用原始 `RECURRENCE-ID` 追蹤改期。整個來源仍以 `calendar_source_ids` 選取，沒有排除例外時，正規化會移除被來源或系列涵蓋的重複選取；有排除例外時保留必要的個別覆寫；來源／系列全選包括未來行程。舊資料缺少 `calendar_targets` 或值為 `[]` 均相容；PATCH 未傳的清單保持原值。已選目標不因超出目錄的 366 天範圍而清除。

每群一組六碼，600 秒有效、預設 5 台（1–100），全站最多 100 台裝置。明文只在產碼 POST 回一次；GET、持久檔及成員列表不回明文。重產／關閉不改成員。過期、額滿、關閉或停用群組不能加入。加入相關限制為每來源 10 次／60 秒、全站 100 次／60 秒，429 附 `Retry-After`。

### Schema 3 裝置 API

Home Assistant 的安裝與卡片操作見 [Home Assistant 指南](../home-assistant.md)。

| 路徑 | 方法與用途 |
| --- | --- |
| `/api/v2/device/join/prepare` | POST `{}`，建立或重用 10 分鐘加入嘗試；回 `attempt_id`／`expires_at`，並設定待加入 Cookie |
| `/api/v2/device/identity` | GET 確認 Cookie 往返；`pending` 嘗試不含 group，`active` 回 `{status: "active", identity, group: {id, name}}` |
| `/api/v2/device/join` | POST `{"attempt_id":"…","code":"ABC234"}`；原子扣額並加入，首次 201、同一已提交嘗試重試 200 |
| `/api/v2/device/leave` | POST `{}`，僅限 Cookie 與同源 CSRF；移除自身授權與觀察記錄，200 回 `{status: "left"}` 並清除同路徑 Cookie |
| `/api/v2/device/display` | GET 單台／群組有效設定、已選事件與下一個事件 |
| `/api/v2/device/browser-alarms` | GET 已選鬧鐘及計算結果 |
| `/api/v2/device/status` | POST 名稱、能力、revision 與指令 ACK；身份由憑證決定，不接受自填 `id`／`group_id` |

瀏覽器先完成 prepare → identity Cookie 確認，再送 join。待加入秘密成功後成為同一裝置憑證，避免遺失成功回應時重複扣額；code 不寫入 URL 或瀏覽器儲存。`webclock_device` 是 host-only、HttpOnly、SameSite=Lax、路徑 `/api/v2/device` 的 Cookie，managed 預設要求 HTTPS；主機明確啟用內網 HTTP 時也可使用。HTTPS Cookie 使用 Secure，HTTP Cookie 不設 Secure，其餘授權限制相同。上述瀏覽器 prepare／join／leave 不接受 Bearer；其他裝置端點接受獨立裝置 Bearer，不能使用管理 session 或舊共用 `DEVICE_API_TOKEN`。Cookie 寫入須同來源與 CSRF；有效裝置 Bearer 通過認證後可免 Cookie CSRF，但仍檢查 Origin，不開放跨來源讀取。

<a id="retention"></a>
### 切換模式時保留已取得的副本

網頁時鐘和原生顯示裝置使用原有裝置憑證，手機使用[手機憑證](mobile-api.md#連線暫停與恢復)。舊版用戶端仍可依原契約讀取有效的私人內容。一般斷線照原有租約處理，不能自行轉為保留狀態。

1. 支援保留的顯示端在 `display` 與 `browser-alarms` 請求加上 `X-WebClock-Retention: 1`，取得 `retention_revision`。只保留行事曆（`kind=calendar`）及私人備忘（`kind=reminder` 且 `audience=paired`），依 `visible_until` 到期移除，`null` 表示沒有指定終止時間。公開備忘不寫入私人副本。
2. `GET /api/v2/device/retention` 回傳 `state`、`revision`、`owner_id`、`device_id`、`keep`、`public_memos`、`server_timestamp`。登入 Cookie 或其他裝置的權限不能代用。裝置身分、伺服器、憑證和使用者須符合本機副本。手機以 `client_id` 代替 `device_id`。
3. `active` 允許正常授權範圍內的操作。收到 `403 sync_paused` 或 `403 sync_revoked`，即停止私人讀寫並查詢決定。只有 `paused` 可依 `keep` 篩選已下載內容。若 `public_memos` 為真，顯示端可另外讀取 `GET /api/time?memos=1`。`revoked` 要清除這組授權的副本和待送操作。
4. `POST /api/v2/device/retention` 提交 `state`、最新的 `revision` 和非空的 `counts`。只回報已套用的類別與筆數，包含 `display`（0 或 1）、`memos`、`calendar`、`alarms`、`ringtones`。不支援的欄位可省略。之前回報有資料而本次要求清除的類別須明確回報 0。儲存或移除失敗時保留待確認狀態，稍後重試。
5. 成功回傳 `{"status":"acknowledged"}`。決定已變更回 `409 retention_changed`，須重新取得決定。確認撤銷後舊憑證不再能查詢，需重新配對。副本筆數由用戶端回報，伺服器無法驗證裝置儲存媒體或第三方備份。

### 非瀏覽器加入（Home Assistant）

| 路徑 | 方法與用途 |
| --- | --- |
| `/api/v2/device/token/prepare` | POST `{}`，回 `attempt_id`、`expires_at`、`token`。首次為 201，重用待配對 token 為 200。若改用另一組配對碼，可帶原 Bearer 和 `{"restart":true}` 換一個待配對嘗試。已完成的配對不可用此方式替換。不設定 Cookie。 |
| `/api/v2/device/token/join` | POST `{"attempt_id":"…","code":"A7K9M2"}`，帶待加入 `Authorization: Bearer <token>`；沿用同一原子加入交易，首次 201、同一成功嘗試重試 200 |
| `/api/v2/device/token/leave` | POST `{}`，帶自身 Bearer 憑證；200 `{status:"left"}`，停用時仍可退出 |

三個端點須為 JSON 並帶 `X-WebClock-Client: native-v1`；拒絕 Cookie、Origin、Referer 與任何 Sec-Fetch-* 瀏覽器標頭，且不提供 CORS。通過專用原生傳輸檢查後，僅這三個 POST 免 Cookie CSRF；該標頭本身不是授權。managed 預設要求 HTTPS，明確啟用內網 HTTP 時亦可；prepare 只核發無權限的短期秘密，join 必須同時提供匹配的秘密、嘗試 ID 及有效加入碼，沿用名額、到期與限速規則。資料只保存憑證摘要，所有 token 端點回應 `no-store`，不得記錄請求 body／Authorization 或回應秘密。

成功後以同一 token 讀既有 display、browser-alarms、identity 並 POST status；不得把 token 當成管理 session 或以任意 device ID 接管裝置。HA 將秘密保存於整合設定，不放卡片設定／sensor 屬性，重試保留同一加入嘗試；收到重試衝突才明確重開加入流程。HA 每 15 秒取得完整授權快照，核對 identity 及三種 revision，並沿用最短租約期限；第一版不使用 304 快取，Server 現有 ETag 契約保留不變。

自行退出與管理端個別刪除授權會移除指定裝置的授權、已完成加入嘗試與 `devices.json` 觀察記錄，管理列表不再顯示該裝置，並釋放全站 100 台上限中的名額。舊憑證與舊加入重試永久失效；API 立即拒絕，離線端仍依最長 300 秒租約處理。其他成員、群組與本機提醒保留；原邀請已用額度不退還。群組停用後仍可退出；成功後可重新 prepare，使用新邀請以新身份加入。保存失敗回 500（自行退出為 `storage_failure`），不清 Cookie，也不宣稱成功；若觀察記錄已刪除而授權保存失敗，原授權仍有效，觀察記錄由下次 status 重建，不保證跨檔原子回復。停用與移組保留裝置憑證及觀察記錄；撤銷後不能直接恢復。

display／browser-alarms 回 `schema_version: 3`、`identity`、`config_revision`、`schedule_revision`、`holiday_revision`、Unix 毫秒 `server_timestamp` 與最長 300 秒的 `lease`。身份含 owner／device／group、憑證世代、指派 revision 與 `identity_revision`。每次回應（含 304）前重新確認目前授權與內容範圍；I/O 期間範圍變更回 409 `display_scope_changed`，不送出舊內容。ETag 回應使用 `private, no-cache`、`Vary: Cookie, Authorization`，304 以 `X-WebClock-Server-Timestamp`、`X-WebClock-Lease-Expires-At`、`X-WebClock-Identity-Revision` 續期；加入／身份回應為 `no-store`。

一般私人快取依裝置身分隔離。收到 `403 sync_paused` 時，立即停止舊授權並依[保留決定](#retention)處理。其他 401／403、身分變更或租期到期會清除私人事件與網頁鬧鐘。單純的網路錯誤只能沿用尚未過期的本次資料。鬧鐘依 `Asia/Taipei` 計算，顯示時區另依群組設定；聯動來源缺失會排除相應鬧鐘，不退回每天響鈴。此流程未提供 ESP 的七天離線觸發清單，也不代表舊 iPad、鎖屏音訊或硬體已驗收。

**繁體中文** · [English](server-api_en.md) · [日本語](server-api_jp.md) · [回到 README](../../README.md)

本專案負責管理排程、台灣工作日資料、裝置登錄、同步版本及最後回報，並讓自架時鐘頁執行網頁鬧鐘。
`/schedules` 編輯與預覽鬧鐘排程，時鐘頁 `/` 播放內建音色並顯示紅邊提示；`/admin` 分開管理顯示設定、訂閱行事曆與文字提醒。

EE04 電子紙桌鐘支援本機每日鬧鐘、RTC 保時、配對後同步鬧鐘與行事曆顯示。編譯、刷機與實機驗收見[韌體指南](../../firmware/ee04-clock/README.md)。 RLCD 全反射桌鐘的畫面、按鍵與配對流程見 [RLCD 使用手冊](../../firmware/rlcd-clock/使用手冊.md)。
裝置使用 HTTP/JSON API 接入，不需要匯入這個專案的 Python 模組。

自用模式仍是單一管理空間，**舊裝置 API 共用同一組排程與日曆**。新 schema 3 裝置依已認證身份取得單台／群組的有效內容指派。帳密模式下，管理員與一般成員各自管理自己的資料和裝置。

### 項目群組指派與顯示區間

`GET /api/v1/groups/assignments` 提供目前管理者的群組與文字提醒／排程指派；行事曆項目的指派隨 `GET /api/calendar/display-items` 回傳。`PUT /api/v1/groups/assignments` 接受 `item`（`{kind:"manual_note",id}`、`{kind:"schedule",id}` 或 `{kind:"calendar",target}`）及 `group_ids`，以一次原子保存更新目前管理者的所有相關群組；空清單取消全部指派。`all:true` 指保存當下全部現有群組，不自動包含未來建立的群組。系列可用 `keep_partial_group_ids` 保留未操作的部分指派，不能與選中的群組重疊。未知／其他管理者的群組或無效項目會整批拒絕。

每筆 assignment 包含 `revision`；PUT 可提交讀取時的 `revision`，不符回 409 `assignment_changed`。`GET /api/v1/groups/assignments?item=<URL編碼JSON>` 回 `{groups, assignment}`，供單項重新載入。版本涵蓋目前群組名單與該項有效指派；行事曆也涵蓋相關系列／單次授予與排除，避免部分選取仍顯示相同卻覆蓋了新例外。無關項目的修改不阻擋此項保存。群組整體編輯的版本同樣會受到逐項指派變更影響。未帶版本的舊呼叫仍相容；目前管理 UI 固定帶版本，409 後不自動重送。

群組 `content.calendar_exclusions` 可選填，使用與 `calendar_targets` 相同的識別欄位；缺省等同空陣列。單次排除、單次選取、系列排除、系列選取、整份來源依序決定顯示授權。取消繼承而來的單次行程只建立該項例外，不會移除整份來源或未來行程；對整個系列設定全部／不選取會覆蓋該系列的單次例外。鬧鐘來源授權仍獨立。

`/api/calendar` 的 PATCH 另接受完整 `calendar_targets` 清單，每個目標可帶 `display_window`：缺省或 `{mode:"day"}` 為當日；`{mode:"relative",before_minutes:180,end:"day_end"}` 提前三小時顯示，亦可選 `event_end`；`before_minutes` 為 0–525600 的整數。單次行程可用 `{mode:"absolute",start:"2026-10-06T08:00",end:"2026-10-07T10:00"}`。區間以管理顯示時區計算，包含開始、不包含結束；系列按每次實際發生時間計算，單次規則優先。這些設定不修改原行程時間或鬧鐘。

`GET /api/calendar/display-items` 回傳已選行程、安全來源名稱、實際時間、有效顯示區間、群組指派與缺席狀態，依完整時間排序；明確選取的系列集中為一張卡，單次例外另列。私人來源 URL 不下發；讀取失敗回 503，不能當作空選取。主機備份包含這些設定，管理頁 version 1 JSON 匯出仍只包含 settings 與 notes。


### 備忘的傳送對象

備忘沿用 `manual_notes.json` 及管理表單。POST `/add` 新增、`/schedule/<id>` 編輯、`/toggle/<id>` 暫停或恢復、`/delete/<id>` 刪除。管理認證與 CSRF 規則不變。修改對象時須傳回管理表單的 `note_revision`。過期的編輯或暫停操作回 409。

- `audience=paired` 是新表單預設值，依帳號即時比對所有有效裝置，包含未分組與後來加入的裝置。
- `audience=public` 可供這台 Server 的所有時鐘讀取。只有 self 主要使用者及 managed 啟用中的管理員能發布。兩種廣泛傳送都儲存明確的空 `targets`，不接受同時指定 ID。
- `audience=selected` 使用重複的 `target_group_ids` 和 `target_device_ids` 欄位，只儲存 `targets`。明確空清單代表不傳送。沒有 `targets` 的舊備忘才沿用原先的內容指派和 self 顯示設定。

儲存的 note 可加 `targets: {group_ids: [], device_ids: []}`。兩個 ID 陣列各最多 100 筆，ID 為 1–128 字元的 ASCII `[A-Za-z0-9_-]`，保存時去重；指定群組或指定裝置任一命中即可，但仍須通過目前裝置／群組授權。指定對象的提醒不會成為伺服器 local 行事曆來源，也不列入群組內容的可指派清單。日期、range／daily、星期與 enabled 都使用管理時區判定，與鬧鐘的 `Asia/Taipei` 規則分開。

`GET /api/v2/device/display` 會把符合對象的提醒放入一般 `events`。

桌鐘可在此端點與 self 模式的 `GET /api/status` 加上 `X-WebClock-Event-Kinds: 1`，取得 `events[].kind`（`reminder` 或 `calendar`）。未要求時沿用原格式。指定群組或單台裝置的提醒只透過相符的裝置身分傳送；每台桌鐘可在本機選擇要顯示的類別。

表單拒絕不存在或其他 owner 的目標。`/api/backup` 的 version 1 `notes` 保留 `audience` 與 `targets`，匯入會核對發布權限。完整主機備份保留原資料，歷史還原照舊撤銷裝置憑證。

## 啟動與目錄

沿用 `python app.py`、Docker Compose 或既有 systemd 服務。在 `/admin` 進入鬧鐘管理，或直接開啟 `/schedules`。

```text
app.py / setup.sh / update_clock.py  部署相容入口
webclock/
  app.py                     既有網頁時鐘、設定、行事曆與啟動
  api/
    __init__.py              共用存取檢查、錯誤回應與路由註冊
    management.py            管理頁與排程／裝置管理 API
    device.py                self 模式 schema 2 裝置 API
    managed_device.py        schema 3 加入、身份、群組顯示與回報
    groups.py                群組、邀請、內容目錄與成員管理 API
  services/
    schedule_service.py      排程驗證、儲存、下一次時間計算
    holiday_service.py       台灣工作日判斷與日曆匯出
    device_service.py        裝置登錄、狀態、同步要求與確認
    device_access_service.py 群組、邀請、加入嘗試與獨立裝置授權
    storage.py               原子 JSON 儲存
  translations/              網頁文案
  data/taiwan_calendar.json  唯讀日曆與來源
templates/                   自架版 HTML
static/                      網頁 CSS / JS
scripts/                     安裝與更新
tests/                       Server、API 與網頁回歸測試
doc/                         架構與 API 契約
firmware/                    桌鐘韌體與測試
webclock_state/              私人執行資料，不進 Git
  calendar.json              多來源行事曆網址、名稱及顯示選擇
  settings.json
  manual_notes.json
  schedules.json
  devices.json              裝置觀察與同步狀態
  auth.json                 管理員身份、session 與秘密
  device-access.json        群組、邀請、裝置授權與加入嘗試
```

根目錄保留相容入口與公開時鐘檔案。GitHub Pages 仍只發布公開時鐘；管理頁、API、私人行事曆與裝置資料不進公開離線快取。

## 排程與工作日

新增排程的最低內容為 `name`、`time`。Server 會產生 `id`，並預設 `type=alarm`、每天、啟用。`browser_sound` 控制網頁音色；`skip_holidays` 是獨立於 `rule` 的假日過濾欄位。

```json
{
  "id": "work_alarm",
  "name": "上班提醒",
  "type": "alarm",
  "time": "07:30",
  "rule": {"weekdays": [1, 2, 3, 4, 5]},
  "skip_holidays": true,
  "browser_sound": "bell",
  "browser_volume": 100,
  "enabled": true,
  "skipped_occurrences": []
}
```

- `type`：只接受 `alarm`；其他已淘汰的排程類型會拒絕，讀取舊資料時會自動移除。
- `rule` 擇一：`{}` 每天、`{"weekdays":[1,3,5]}`、`{"workday_only":true}`、`{"holiday_only":true}`、`{"dates":["2026-10-03"]}`。
- `skip_holidays`：可在每天、星期或指定日期規則上過濾假日。補班日仍是工作日；`holiday_only=true` 同時 `skip_holidays=true` 會回 400。
- `browser_sound`：`bell`、`beep`、`digital`、`chime`、`melody`、`pulse`、`sonar`、`synthwave`、`jazz`、`metal`、`birds`、`rooster`、`school_bell`、`wake_zh`、`wake_en`、`wake_ja` 或 `silent`。這是網頁專用音色，和舊硬體 `sound` 欄位分開；`silent` 保留視覺提示。`digital` 播放晨光鋼琴，`pulse` 播放林間木琴，`sonar` 播放海港晨霧，`synthwave` 播放霓虹節拍，`jazz` 播放咖啡館爵士，`metal` 播放鋼鐵浪潮。其餘新增音色依序為清晨鳥鳴、公雞啼叫、開學鐘聲，以及中、英、日語起床語音。舊排程的 `clap` 會使用 `bell`。
- 管理端可用選填的 `custom_sound` 指定已儲存的自訂片段 ID。瀏覽器依排程授權讀取片段，無法播放時使用 `browser_sound`。
- `browser_volume`：每個鬧鐘獨立的網頁音量，整數 0–100；新舊排程未提供時均預設 100。0 只顯示提醒，試聽與實際響鈴共用此設定；實際音量仍受裝置音量影響，不沿用舊硬體 `volume`。
- `ring_duration_minutes` 可省略。支援此欄位的網頁與桌鐘使用 1–60 的整數分鐘數，缺少欄位時預設 10 分鐘。
- 星期採 ISO：星期一 `1` 至星期日 `7`。與舊手動提醒 API 的 `0–6` 不同。
- 排程固定採 `Asia/Taipei`，與大字時鐘的顯示時區分開。
- `skipped_occurrences` 是含時區的完整時間；跳過下一次仍保留排程 `enabled=true`，管理畫面在原定響鈴時間過後恢復啟用顯示。已有尚未到期的略過時間時，不可再跳過另一日期；略過預覽、修改及跳過 API 回 400 `Occurrence already skipped; wait for resume`。
- 管理 API 的 `next_occurrence`、`next_event` 為預覽結果，不是已執行記錄或事件佇列。

鬧鐘可選填 `calendar_link`，未提供或 `null` 時維持固定時間規則：

```json
{"calendar_link":{"mode":"event","source_ids":["local","work"],"offset_minutes":15}}
```

- `event`：依所選來源的有時間行程，提前 `offset_minutes`（0–1440）響鈴；全天事項略過。
- `day`：當天所選來源有行程時，以排程的 `time` 響鈴；`offset_minutes` 為 0。全天及跨日行程也算，結束時間不包含在內。
- `source_ids` 是來源的穩定 ID；`local` 代表 `/admin` 管理的伺服器本地提醒，不是時鐘面板的瀏覽器本機提醒。任一選中來源符合即可，與顯示選擇獨立。
- 可選填 `target` 指定行程：`{"source_id":"work","uid":"meeting","scope":"occurrence","recurrence_id":"2026-09-30T02:30:00+00:00","title":"每週例會"}`。`scope=occurrence` 只跟該次，`scope=series` 跟整個重複系列；未提供 `target` 時跟隨所選來源的全部行程。
- 選取識別值取自下述行程目錄 API。單次行程與整個系列的 `recurrence_id` 為空字串；重複行程的單次使用原始 `RECURRENCE-ID`，改期仍沿用該值。`title` 僅供顯示，改期、取消及響鈴時間以同步後的行事曆資料為準；訂閱快取最長 5 分鐘。
- 行事曆聯動鬧鐘不使用額外的重複或假日過濾；`rule` 會正規化為空物件，`skip_holidays` 固定為 `false`。預覽查詢未來 366 天，依行程模式保留秒精度，`skipped_occurrences` 也保留完整時間。
- 沒有日期或固定時段的常駐本地文字不參與聯動。來源移除或讀取失敗不退回每日鬧鐘，也不使用過期訂閱資料。
- 聯動由伺服器計算，供網頁鬧鐘使用；既有 schema 2 裝置排程回應會排除聯動鬧鐘，避免舊硬體將新條件誤當成每日響鈴。

日曆目前涵蓋 **2023-01-01 至 2027-12-31**，依政府行政機關辦公日曆判斷，不代表所有公司的出勤規則，也不包含颱風停班或個人輪班。超出範圍回 `unknown`；工作日、假日及「跳過假日」規則不猜測下一次時間，未啟用假日過濾的每天、星期及指定日期仍可計算。日曆目前隨 Server 資料檔更新，尚未自動下載未來年度資料。

## 管理 API

API 接受 JSON，預期錯誤以 `{"error":"..."}` 回應（已匹配的 API 路由）。資料驗證錯誤為 400、不存在為 404、儲存 I/O 失敗為 500；單檔寫入失敗不覆蓋該檔原資料；裝置退出／撤權的跨檔失敗邊界見上文。另有認證、Content-Type、大小及 HTTP 方法錯誤，見下方錯誤表。請求上限 1 MiB。

本文件涵蓋排程、行事曆聯動及裝置同步；舊時鐘的設定／提醒 API 另依[使用指南](../guides/guide.md)操作。以下 URL 均相對於自行架設的 Server，不是公開 GitHub Pages 時鐘。

| 路徑 | 方法與用途 |
| --- | --- |
| `/api/v1/schedules` | GET 排程、下一次事件、Server 時間、今日日期與日曆範圍；POST 新增 |
| `/api/calendar` | GET/POST 行事曆來源；PATCH 僅更新顯示選擇 |
| `/api/v1/calendar-events?source_id=work` | GET 所選來源未來 366 天的行程目錄；多來源重複 `source_id` 參數 |
| `/api/v1/schedules/preview` | POST 排程草稿；可附 `skip_next: true` 預覽略過及恢復後的下一次，不寫入 |
| `/api/v1/schedules/<id>` | PUT 修改指定欄位；DELETE 刪除 |
| `/api/v1/schedules/<id>/skip-next` | POST 跳過下一次，回 `skipped` 與 `next_event` |
| `/api/v1/browser-alarms` | GET 時鐘頁的下次鬧鐘、Server 時間及假日資料狀態 |
| `/api/v1/holidays?date=2026-09-30` | GET 日期類型；省略日期時查台灣今天 |
| `/api/v1/devices` | GET 裝置列表、最後回報與待確認同步指令 |
| `/api/v1/devices/<id>` | PATCH `{"name":"客廳時鐘"}` 修改管理名稱，回 200 與 `device`；DELETE 撤銷自身 owner 的獨立裝置授權，回 200 `{status: "revoked"}` |
| `/api/v1/devices/<id>/authorization` | PATCH `{"group_id":"目標群組ID","enabled":false}`，可只傳其中一欄；移組或停用／恢復，200 回安全 `device` 授權資料 |
| `/api/v1/devices/<id>/content-settings` | GET／PATCH 單台內容覆寫、繼承與生效預覽；PATCH 必帶 revision |
| `/api/v1/devices/<id>/commands` | POST `{"action":"sync"}`，回 202 與 `command` |

managed 的 `GET /api/v1/devices` 列出目前 owner 的授權裝置，尚未回報也會出現，`can_revoke: true`；`reported: false` 時管理頁停用改名及同步。self 也列出未經逐台配對的回報紀錄，`can_revoke: false`。`used_shared_key` 表示該裝置最近一次成功的舊版註冊或狀態回報是否經過共用金鑰驗證，未標來源的舊紀錄省略此欄位。DELETE 對不存在、其他 owner 或只有共用 token 的裝置回 404；不能用它逐台撤銷舊版共用金鑰。

`GET /api/v1/devices/<id>/display-settings` 回 `{display_overrides, inherited_settings, effective_settings, sources, revision}`；`sources` 以 `brightness`、`night.enabled` 等路徑標示 `device|group|default`。GET 裝置列表每筆及移組／停用回應頂層亦附 `display_settings`。PATCH 同一路徑須提交 `{"revision":"讀取時的版本","display_overrides":{"brightness":10}}`，整份取代單台覆寫；省略欄位恢復繼承，`{}` 全部恢復。只接受既有顯示欄位，`night` 須完整五欄，`false`／`0` 保留；不接受內容、身份或私人來源。伺服器依單台 > 群組 > 全體計算，移組保留覆寫；外觀設定編輯不改 `assignment_revision`；有效設定變更會更新裝置 `config_revision`／ETag，鬧鐘仍依台灣時間排程。版本涵蓋單台與上層設定／所屬群組，過期回 409 `display_settings_changed` 且不寫入；不存在／其他 owner／legacy 為 404，需重加入為 409 `device_rejoin_required`，驗證、CSRF、儲存與破損資料沿用 400／403／500／503。

`GET /api/v1/devices/<id>/content-settings` 回 `{content_overrides, inherited_content, effective_content, sources, revision}`。`sources` 的 `calendar`、`manual_note_ids`、`schedule_ids` 分別為 `device|group`；裝置列表與授權變更回應亦附 `content_settings`。PATCH 須提交 `{"revision":"讀取時的版本","content_overrides":{"manual_note_ids":[],"schedule_ids":["alarm-id"]}}`，整份取代覆寫集合：省略該類恢復群組繼承，`{}` 全部恢復；明確空清單不提供該類內容。自訂行事曆須含 `calendar_source_ids`，可同時提供 `calendar_targets`／`calendar_exclusions`，三者視為一組，未提供的後兩者為空。來源、提醒與鬧鐘按既有 ID 驗證與去重，不接受私人 URL，也不修改共用原始資料。

內容變更原子保存，實際改動增加 `assignment_revision`，使舊身份快照／ETag 失效；不變重送不寫檔。移組保留明確的單台覆寫，未覆寫類別改用新群組。讀取仍須目前有效裝置授權；刪除來源／排程不會回退至全部內容。版本包含上層內容及裝置指派；過期回 409 `content_settings_changed`，404／409 重加入／400／403／500／503 邊界與單台外觀設定相同。完整主機備份及歷史還原保留 `content_overrides`，同時仍使舊憑證失效；管理頁 version 1 JSON 不含這份裝置授權資料。

`PATCH /api/v1/devices/<id>/authorization` 只接受非空物件，欄位為 `enabled`（布林值）及／或 `group_id`（既存群組 ID）。移入的群組須屬於同一 owner 且已啟用；目前群組已停用仍可停用／恢復該裝置或移出，恢復裝置不會同時啟用群組。成功回 `{device: {id, group_id, group_name, group_enabled, enabled, authorization_status, assignment_revision, rejoin_required}, display_settings, content_settings}`；這些欄位也附於 GET 裝置列表，不覆寫裝置 `name`。`authorization_status` 為 `active|disabled|revoked`；`rejoin_required: true` 表示需要重新加入，包含已撤銷或憑證已清除的歷史記錄。回應不含憑證或其摘要。

一次請求在單一授權檔原子保存，實際改動只增加一次 `assignment_revision`；相同值重送不寫檔。移組與停用／恢復保留同一憑證、裝置名稱、能力、回報與同步 ACK，不增減邀請已用額度。停用立即拒絕私人 API；恢復可用原 cookie 重新確認身份。移組後回新群組範圍與新 revision，舊 ETag 不會沿用，讀取途中移組或停用也不回舊資料／304。離線裝置仍受最長 300 秒私人內容租約限制。

格式錯誤回 400；不存在、其他 owner 或只有 legacy 觀察的裝置，以及不存在／其他 owner 的目標群組，回 404 `not_found`；移入停用群組回 409 `group_disabled`。已撤銷、需重新加入或憑證已清除的記錄回 409 `device_rejoin_required`，不能藉此恢復歷史憑證。管理認證／CSRF 失敗分別為 401／403，儲存失敗為 500 且原授權檔保持，損壞授權檔為 503 `access_not_ready`。改名仍使用獨立的 PATCH `/api/v1/devices/<id>`，不與授權變更合併成跨檔交易。

自用模式的管理 API 保留可信任區網共用規則；managed 模式則要求管理 session。Origin/CSRF 不等於身份驗證，遠端部署仍需 HTTPS 與正確代理設定。

所有管理寫入（POST／PUT／PATCH／DELETE，包括設定、提醒、備份匯入、排程預覽及裝置同步要求）都需要 CSRF token 和同一工作階段的 `webclock_csrf` cookie。管理頁會自動處理；程式呼叫先 GET `/api/csrf`，保存回應 cookie，再以 `X-CSRF-Token` 傳入回應的 `csrf_token`；HTML 表單則使用隱藏欄位 `csrf_token`。省略 Origin 也不能省略 token。缺少、錯誤或失效時回 403 `{"error":"CSRF validation failed; reload the management page.","code":"csrf_failed"}`；跨來源 Origin／Referer／`Sec-Fetch-Site: cross-site` 也會被拒絕。

例如，用同一個 cookie 檔預覽草稿（`WEBCLOCK_URL` 指向自架 Server）：

```bash
cookie_file=$(mktemp)
csrf_token=$(curl --fail --silent --show-error -c "$cookie_file" "$WEBCLOCK_URL/api/csrf" | python3 -c 'import json,sys; print(json.load(sys.stdin)["csrf_token"])')
curl --fail --silent --show-error -b "$cookie_file" \
  -H "X-CSRF-Token: $csrf_token" -H 'Content-Type: application/json' \
  -d '{"name":"Preview","time":"07:30"}' "$WEBCLOCK_URL/api/v1/schedules/preview"
rm -f "$cookie_file"
```

提醒刪除 `/delete/<id>` 只接受帶 token 的 POST，GET／HEAD 回 405。管理 HTML、錯誤頁及 token 回應使用 `no-store`，不開放跨來源讀取。未初始化授權檔的自用程序重啟會使舊 CSRF token 失效；初始化後使用持久簽章秘密，登入/登出與主機密碼復原會輪換或失效 token。公開時鐘不需要 CSRF cookie；self 的 `/api/v1/device/*` 沿用獨立 shared `DEVICE_API_TOKEN`，不要求 CSRF token；managed 則完全拒絕這組入口。CSRF 本身不等於登入保護。

`/api/calendar` 的 `sources` 每筆包含 `id`、`name`、`provider`（`apple`／`google`／`ics`）、`url`、`display_enabled`；`local_display_enabled` 控制本地提醒顯示。新增來源可省略 ID，由伺服器產生；更新時保留 ID 以延續鬧鐘引用。POST 完整保存來源，PATCH 接受來源 ID、顯示旗標與下述項目顯示規則。舊 `{"url":"..."}` 與 `.env` 的 `ICAL_URL` 仍可讀取遷移。網址僅出現在專用管理回應，不進入時鐘 API、排程 API、裝置 API、備份匯出或離線快取。

`GET /api/v1/schedules` 的 `calendar_sources` 提供含本地提醒的來源目錄，每筆僅有 `id`、`name`、`provider`，供鬧鐘選擇使用。

`GET /api/v1/calendar-events` 必須指定既存來源，回傳 `events` 與 `server_time`。每筆行程只有 `source_id`、`uid`、`text`、`starts_at`、`ends_at`、`all_day`、`recurring`、`recurrence_id`；時間戳為 Unix 毫秒，不包含訂閱網址。取消或刪除的行程不會出現在目錄；已保存的指定行程鬧鐘不會因此改成跟隨其他行程。 任一指定來源讀取失敗時回 503 `calendar_not_ready`，不以部分或空目錄冒充成功；管理介面保留目前選取。

`POST /api/v1/schedules/preview` 回 `server_time`、`timezone`、`next_occurrence`；附 `skip_next: true` 時另回 `skipped_occurrence`。管理頁編輯器以 Server 時間顯示下一次響鈴倒數；恢復倒數則計至略過的原定時刻，不是下一次實際響鈴時刻。`PUT /api/v1/schedules/<id>` 可將修改與 `skip_next: "預覽所得完整時間"` 一起儲存；`POST /api/v1/schedules/<id>/skip-next` 可附 `expected_occurrence` 防止預覽過期。時間已改變時回 400 `Occurrence changed; preview again`。永久停用設 `enabled=false`；提前恢復則保留已過期略過記錄、移除未到期記錄並設 `enabled=true`。

### 排程寫入與回應

POST／PUT 的本文使用 `Content-Type: application/json`，布林值與整數不可改成字串。不接受未定義欄位；不要直接把 GET 管理列表中含 `next_occurrence` 的整筆資料送回寫入 API。

| 欄位 | 限制與預設 |
| --- | --- |
| `id` | 可省略由 Server 產生，或提供 1–80 個英數字、底線、連字號；新增不可重複，PUT 不可變更 ID |
| `name`、`time` | 新增必填；名稱去除前後空白後 1–120 字元，時間嚴格為 `HH:MM`，例如 `07:30` |
| `type`、`enabled` | 預設 `alarm`、`true`；只接受 `alarm` |
| `rule` | 預設 `{}`；星期陣列 1–7 筆、日期陣列 1–366 筆，值排序並去重；`workday_only`／`holiday_only` 的值只能是 `true` |
| `skip_holidays` | 布林值，預設 `false` |
| `browser_sound`、`browser_volume` | 預設 `bell`、100；音色與音量限制見上節 |
| `skipped_occurrences` | 預設 `[]`，最多 3660 筆含時區的 ISO 日期時間，每筆最長 40 字元；儲存時轉為台灣時區、排序並去重 |
| `calendar_link` | 可省略或 `null`；只適用 `alarm`，來源 1–50 筆，需為既存來源 ID；其餘語意見上節 |
| `targets` | 可省略或 `null`；`{"group_ids":[],"device_ids":[]}`，各最多 100 筆且需為既存群組／裝置。有選取時只傳送到符合的群組或裝置，並忽略群組內容的排程指派 |

`PUT` 合併指定的頂層欄位，未提供的欄位保留；提供 `rule` 或 `calendar_link` 時替換該物件，不是深層合併。`calendar_link: null` 解除聯動，`targets: null` 清除目標裝置／群組，`skipped_occurrences: []` 清除略過記錄。

| 操作 | 成功回應 |
| --- | --- |
| POST `/api/v1/schedules` | 201，本文為保存後的排程物件，沒有 `schedule` 外層 |
| PUT `/api/v1/schedules/<id>` | 200，本文為保存後的排程物件 |
| DELETE `/api/v1/schedules/<id>` | 200，`{"status":"deleted"}`；再次刪除為 404 |
| POST `/api/v1/schedules/<id>/skip-next` | 200，`{"skipped":{...},"next_event":{...}}`；沒有後續時間時 `next_event` 為 `null` |

`next_event`／`skipped` 物件包含排程欄位，另有含時區的 `datetime` 與 `occurrence_id`；不是只有時間字串。預覽的 `next_occurrence` 則是含時區的字串或 `null`。`null` 可能表示停用、日期已過、來源不可用或工作日資料不足，不能當作裝置故障。

一般排程寫入沒有 `If-Match` 版本鎖或合併衝突協定；裝置 GET 的 ETag 僅供讀取快取。管理端完成修改後應重新取得資料，不能把 ETag 當作防止多人覆寫的保證。

## 網頁鬧鐘

`GET /api/v1/browser-alarms` 回應欄位：

| 欄位 | 內容 |
| --- | --- |
| `server_timestamp` | 伺服器時間戳，單位為 Unix 毫秒，供時鐘頁校準觸發時間 |
| `enabled_count` | 已啟用的鬧鐘數量 |
| `enabled_ids` | 所有已啟用鬧鐘的 ID，包含沒有下次發生時間的鬧鐘；頁面據此取消已停用或刪除的響鈴 |
| `alarms` | 固定鬧鐘的下次時間；聯動鬧鐘包含本分鐘已到時間及第一筆未來行程，上限 1000 筆 |
| `alarms[].id` | 排程 ID |
| `alarms[].occurrence_id` | 這一次發生的識別碼，供顯示頁避免重複響鈴 |
| `alarms[].name` | 鬧鐘名稱 |
| `alarms[].starts_at` | 下次發生時間，單位為 Unix 毫秒 |
| `alarms[].sound` | 相容音色，新音色回傳 `beep` |
| `alarms[].browser_sound` | 選填的新音色代號。網頁能辨識時優先播放，否則播放 `sound` |
| `alarms[].volume` | 0–100 的網頁音量，來自 `browser_volume`；回應省略此欄位時，網頁使用 100 |
| `alarms[].ring_duration_minutes` | 本次響鈴的自動停鈴時間，預設 10 分鐘 |
| `holiday_coverage`、`holiday_known` | 假日資料涵蓋範圍與是否已知 |

查詢從當分鐘起算，避免剛到時刻的鬧鐘因 API 延遲就直接跳至下一次；同一分鐘內不同秒的聯動行程會保留。這份回應不是完整離線排程快照。時鐘頁約每 15 秒更新一次；已載入的下次時間可在暫時斷線時觸發，重新開頁與取得後續週期仍需連線。超過 60 秒才恢復處理的過期鬧鐘不補響。

頁面提供 16 種內建音色及 `silent` 靜音模式。六首樂曲與六種音效使用伺服器內附的 WAV，由原生 Web Audio 循環播放。鳥鳴、公雞、鐘聲及語音保留自然間隔。每次開頁需點小鈴鐺「啟用聲音」並聽到短音；相容舊 Safari 的 `webkitAudioContext`。iOS 需要使用者操作啟用音訊，切換 App、分頁或鎖屏也可能中斷音訊與計時，因此須保持時鐘頁在前景、螢幕開啟，不保證背景或鎖屏響鈴。[Apple Web Audio 說明](https://developer.apple.com/library/archive/documentation/AudioVideo/Conceptual/Using_HTML5_Audio_Video/PlayingandSynthesizingSounds/PlayingandSynthesizingSounds.html)、[MDN iOS 中斷行為](https://developer.mozilla.org/en-US/docs/Web/API/BaseAudioContext/state#resuming_interrupted_play_states_in_ios_safari)

視覺提示僅讓紅邊以每 2 秒一週期改變透明度；「聲音與效果 → 閃光與震動」可切換緩慢閃動、固定亮框或關閉邊框，並選擇在響鈴開始時短震兩下。支援 `prefers-reduced-motion` 的瀏覽器也會改為常亮。使用兩次分開的點擊關閉目前顯示頁的當次鬧鐘；同一次觸控產生的 touch／click 不當成兩次操作。關閉不修改排程，也不停止其他裝置。

## 裝置 API

路徑保留 `/api/v1/device/*`，設定回應的 **`schema_version` 為 2**。裝置 API 不提供舊硬體 `sound`、`volume`、`repeat`、`snooze_minutes` 播放欄位；`browser_sound` 用於指定網頁音色，不是通用硬體播放指令。ESPHome 原型明確將非靜音音色映射成同一種嗶聲，音量另乘裝置上限，詳見[硬體映射](../guides/esp-home.md#顯示聲音與按鍵)。為相容 schema 2 舊版韌體，`/api/v1/device/schedules` 會以 `beep` 回傳超出舊版韌體支援範圍的內建音色。schema 1 的舊 client 需要更新，不能將 schema 2 視為 schema 1 相容。

| 路徑 | 方法與用途 |
| --- | --- |
| `/api/v1/device/config` | GET schema、時區、`config_revision`、`schedule_revision`、`holiday_revision` |
| `/api/v1/device/schedules` | GET `{"revision":"...","schedules":[...]}` |
| `/api/v1/device/holidays` | GET 日曆逐日快照、來源、範圍與 `revision` |
| `/api/v1/device/register` | POST `{"id":"bedroom","name":"臥室裝置"}`；回 201 與 `device` |
| `/api/v1/device/status` | POST 狀態與同步確認，回 `device` 和待執行 `commands` |

裝置讀取排程與日曆的 API 不接受寫入。狀態列表位於管理 API `/api/v1/devices`。

可在 `.env` 設 `DEVICE_API_TOKEN`，裝置將它放在 `Authorization: Bearer <token>`，適用於所有 `/api/v1/device/*` 呼叫。空值維持可信任區網模式；這是共用 token，不是每台裝置獨立身份，也不保護管理 API。

### 傳輸與目前支援範圍

- 裝置直接呼叫 Server 的 HTTP/JSON API；不使用 ESPHome Native API 協定，也不需要 Home Assistant 或 MQTT。HTTPS 部署時須驗證伺服器憑證，不能把關閉驗證當成正式設定。
- POST 使用 `Content-Type: application/json`；正常 JSON 回應為 `application/json`。三個 GET 支援條件請求，其 `Cache-Control` 為 `private, no-cache`；註冊、回報與管理回應預設 `no-store`，不得加入公開 Service Worker 快取。
- 三個 GET 不要求先註冊，也不接受裝置 ID、日期區間、分頁或群組作為資料篩選。附加 `id`／`date` 不會限制回應；目前只處理 `revision` 條件參數。
- `/device/schedules` 包含所有非聯動排程，含停用項目與非 `alarm` 類型，沒有 `next_occurrence`。裝置必須自行判斷 `enabled`、`type`、規則及略過時間。`calendar_link` 排程整筆排除，並非轉成每天響鈴。
- `/device/holidays` 是政府工作日表，**不是 Apple／Google／ICS 行程清單**。目前一次下載全部涵蓋日期；沒有日期視窗或分頁。2023–2027 共 1826 天，JSON 約 122 KB 起，序列化方式及來源中繼資料會影響大小，解析所需 RAM 另外計算。
- `config` 沒有 `server_time`。排程時區固定為 `Asia/Taipei`；裝置須另外校時，不能把收到 HTTP 回應當成時間已正確。
- 這組舊 API 尚無裝置配對、獨立 token、撤銷、裝置 owner 綁定或逐台下發；註冊的 `id` 為自報識別值，不是認證。self 的共用 token 持有者能以其他已知 ID 回報，GET 取得共用資料；managed 不允許使用這組 API。

### GET 回應形狀

以下 `<...>` 是說明用的示意值，實際 revision 是 64 個十六進位字元；不要照抄作為裝置回報。

`GET /api/v1/device/config`：

```json
{
  "schema_version": 2,
  "timezone": "Asia/Taipei",
  "config_revision": "<config_revision>",
  "schedule_revision": "<schedule_revision>",
  "holiday_revision": "<holiday_revision>"
}
```

`config_revision` 只表示設定內容（目前為 schema 與時區）。修改鬧鐘通常只改變 `schedule_revision` 及整個 config 的 ETag，不會改變 `config_revision`。

`GET /api/v1/device/schedules` 的完整範例（只有一筆一般鬧鐘時）：

```json
{
  "revision": "<schedule_revision>",
  "schedules": [
    {
      "id": "work_alarm",
      "name": "上班提醒",
      "type": "alarm",
      "time": "07:30",
      "rule": {"weekdays": [1, 2, 3, 4, 5]},
      "enabled": true,
      "skip_holidays": true,
      "browser_sound": "bell",
      "browser_volume": 100,
      "skipped_occurrences": []
    }
  ]
}
```

`browser_sound`／`browser_volume` 雖在回應中，仍是網頁音色／音量，沒有承諾硬體可播放同音色或具有相同音量。硬體端需另定能力與映射；此硬體 API 不支援上傳音檔、控制音量、停止當次響鈴或貪睡命令。

`GET /api/v1/device/holidays` 的欄位：

| 欄位 | 內容 |
| --- | --- |
| `schema_version` | `1`，僅指工作日快照格式 |
| `timezone` | `Asia/Taipei` |
| `coverage` | `{"start":"2023-01-01","end":"2027-12-31"}`，起訖日均包含 |
| `source` | 來源中繼資料物件，含 `name`、`scope`、`generator`、`verified_at`、`urls`，以及各年度核對資料 |
| `days` | 以 `YYYY-MM-DD` 為 key 的物件；每日值含 `type`（`workday`／`holiday`）、`name`、`makeup_workday` |
| `revision` | 此快照的版本，與 config 的 `holiday_revision` 相同 |

`days` 節錄（實際回應包含整個範圍）：

```json
{
  "2026-10-03": {"type": "holiday", "name": "", "makeup_workday": false},
  "2026-10-05": {"type": "workday", "name": "", "makeup_workday": false}
}
```

快照不會為範圍外日期建立 `unknown` 項目；客戶端需依 coverage／缺少日期判斷未知。不要把「查不到」當平日。管理端單日 API `/api/v1/holidays?date=2028-01-01` 則回 `type: "unknown"`、`known: false`、`holiday: null`。這兩個 API 的回應形狀不同。

### 同步流程

1. 裝置以固定 `id` 註冊。重複註冊保留狀態與待確認指令，並更新名稱。
2. GET `config`，確認支援 `schema_version=2`。
3. 比較三種 revision，只下載變更的排程或日曆；第一次接入需取得完整資料。
4. 檢查下載資料的 `revision` 分別等於第一份 config 指定的版本，再 GET `config` 確認整組版本沒有在同步途中改變；有變更時重試。裝置應在驗證與持久保存成功後才一次切換設定、排程、日曆及其版本，失敗則保留完整的上次資料。
5. POST `status`，回報已保存的版本；Server 不會假定「已下載」等於硬體已成功執行排程。

revision 是內容的 SHA-256 字串，內容相同就不變。三個 GET 資源都支援 `If-None-Match` 或 `?revision=...`，一致回 304，無回應本文。排程及日曆使用本文中的 `revision`；`config` 應使用其回應 ETag（去除引號後可用於 query），**不是** `config_revision`，因為 ETag 同時包含排程和日曆版本。

日曆快照的 `schema_version=1` 只描述日曆格式，與裝置設定的 `schema_version=2` 是不同契約。

各韌體實作需遵守以下規則：

- 把 revision 當不透明版本字串；不能比較大小推斷新舊，也不能直接雜湊 HTTP 本文來比對。Server 雜湊的是排序後的資料內容，排程只雜湊陣列，不包含外層 `revision`。
- 每個資源保存各自的 ETag。`If-None-Match` 傳回原本含引號的 ETag；使用 query 時只傳不含引號的值。兩者擇一即可。
- 304 只表示內容未變，不是空清單；只有本機已有完整且驗證通過的對應資源時才能沿用。首次啟動、快取遺失／損毀時不帶條件重新下載；收到 304 不解析 JSON，也不清空資料。
- 第二次 config 若使用條件請求，必須使用**本次第一次取得**的 config ETag。304 代表它仍相同；200 則比較整組版本。不應使用更早的已套用 ETag 判斷這次下載是否一致。
- 清單是完整快照，成功後整份替換；合法的 `schedules: []` 表示刪除全部裝置排程。只做新增／更新會漏掉刪除，以及一般鬧鐘改為行事曆聯動後應移除的舊資料。
- 所有下載與解析都要設容量／逾時限制；超量、未知 schema、缺欄位、半份 JSON、Flash 寫入失敗均不得當作成功。不可截掉超額排程後回報整份已同步。
- 網路錯誤時退避重試並保留原有效快取；只在資料變動時寫入 Flash。輪詢不能阻塞本機響鈴。已知認證失效時停止存取受保護資料，不能改用空 token 重試；現有 schema 2 沒有授權有效期／離線撤銷協定。

一般客戶端可每 30 秒檢查 config、每 60 秒回報 status；這是起始建議，不是 Server 主動推送。目前 ESPHome 原型約每 30 秒檢查並回報一次，失敗時退避，詳見[原型同步流程](../guides/esp-home.md#已實作的同步流程)。

### 狀態與同步確認

註冊後，最低回報為 `{"id":"bedroom"}`。四個版本／韌體字串欄位可選；省略時保留之前回報的值，尚未回報的欄位不提供：

```json
{
  "id": "bedroom",
  "firmware": "0.1.0",
  "config_revision": "已保存的設定版本",
  "schedule_revision": "已保存的排程版本",
  "holiday_revision": "已保存的日曆版本",
  "acknowledged_commands": ["已完成的同步指令ID"]
}
```

| 請求 | 欄位限制 |
| --- | --- |
| register | 必填 `id`、`name`；可選 `device_type`、`capabilities`。ID 為 1–64 個英數字、底線或連字號；name 必須非空白且原始長度不超過 100 字元，保存時去除前後空白 |
| status | 必填 `id`；可選 `firmware`、三種 revision、`acknowledged_commands`、`device_type`、`capabilities`；不接受其他欄位 |
| status 的四個字串 | 必須非空白且原始長度不超過 128 字元，保存時去除前後空白；不可用 `null` 或空字串清除 |
| `device_type` | 可選的自報類型字串，非空白且原始長度不超過 50 字元；不限制為特定硬體，省略保留舊值 |
| `capabilities` | 非空物件，只接受 `display`、`audio`、`vibration`、`light`、`notifications`、`background`、`calendar`，值必須是 JSON 布林值；不接受空物件、`null`、未知 key 或 `0`／`1` |
| `acknowledged_commands` | 最多 100 個 ID，每個使用與裝置 ID 相同的字元／長度限制；省略等同 `[]` |

提供 `capabilities` 會整包取代先前能力，並由 Server 更新 `capabilities_reported_at`；省略則保留先前資料和時間。未提供的能力為未知，不等於 `false`。未曾回報的 `device_type`、`capabilities`、`capabilities_reported_at` 回 `null`。這些都是裝置自報觀察，不代表 Server 已完成硬體測試，也不會授予或撤銷存取權限。

管理端 PATCH `/api/v1/devices/<id>` 只接受 `{"name":"客廳時鐘"}`：名稱去除前後空白，原始長度不超過 100 字元，空白、空字串、`null` 與其他欄位均回 400；需要上述管理 CSRF token。成功回 `{"device":{...}}`。回應的 `name` 是有效顯示名稱，優先使用 `admin_name`，否則使用 `reported_name`；尚未改名時 `admin_name` 為 `null`。同 ID 再註冊只更新自報名稱，回報與再註冊都不覆寫管理名稱。僅含 `name` 的記錄可讀取，名稱與能力資料保存在 `devices.json`，重啟後保留。現階段未提供清空管理名稱的 API。

目前沒有 `wifi_rssi`、`rtc_ok`、`last_alarm`、同步錯誤或實際響鈴紀錄欄位；直接加入 status 會回 400。Server 只保存自報的 revision 字串，不檢查它是否等於目前版本，也不驗證 Flash 或播放結果。

首次註冊的完整回應為 201：

```json
{
  "device": {
    "id": "bedroom",
    "name": "臥室裝置",
    "reported_name": "臥室裝置",
    "admin_name": null,
    "device_type": null,
    "capabilities": null,
    "capabilities_reported_at": null,
    "registered_at": "2026-10-03T00:00:00+00:00",
    "commands": [],
    "sync_status": {"state": "idle"},
    "online": false
  }
}
```

即使同 ID 已存在，重新註冊仍回 201，保留 `registered_at`、舊回報與指令並更新自報名稱；不是領取獨立憑證。新裝置還沒有 `last_seen`；註冊不會當作狀態心跳。兩台裝置使用同一 ID 會共用狀態與命令，韌體應產生並保存穩定且不衝突的 ID。

管理端 POST `{"action":"sync"}` 到 `/api/v1/devices/bedroom/commands` 後，202 回應形如：

```json
{
  "command": {
    "id": "a1234567890b4567890c4567890d4567",
    "action": "sync",
    "created_at": "2026-10-03T00:00:10+00:00"
  }
}
```

裝置 POST status 回 200：外層為 `{"device":{...},"commands":[...]}`。`device` 包含上例註冊欄位、新的 `last_seen`、`online` 與歷次已回報的四個字串；`device.commands` 和外層 `commands` 是同一份待確認指令。時間戳 `registered_at`、`last_seen`、`created_at` 由 Server 產生，為 UTC ISO 日期時間；不要與網頁鬧鐘的 Unix 毫秒混用。

`online` 表示最近 120 秒內收到狀態回報，僅為最近連線情況。建議裝置約每 60 秒回報；不要求 RTC、Wi-Fi、電池或其他特定硬體能力。

管理頁的「要求同步」只加入 `sync` 指令。裝置下次 POST `status` 時取得 `commands`，完成同步後再用 `acknowledged_commands` 回報。指令在確認前持續回傳；重複按同步只保留同一筆待確認指令。裝置應依指令 ID 去重，失敗時不要確認。確認只影響該 `id` 的同步指令。

每個 `device` 另提供 `sync_status`，不改變既有 `commands` 的領取與 ACK 契約：

| `state` | 意義與附加欄位 |
| --- | --- |
| `idle` | 尚無待確認指令或已保存的 ACK |
| `pending` | 等待裝置 ACK；含 `command_id`、`requested_at`、`timeout_at` |
| `timed_out` | 自要求起已滿 300 秒仍未 ACK；欄位同 `pending` |
| `confirmed` | 最近一筆相符 ACK 已保存；含 `command_id`、`requested_at`、`acknowledged_at` |

時間均為 Server 產生的 UTC ISO 字串。逾時只表示未確認，不取消指令或假定失敗；重複要求仍沿用原指令及要求時間，遲到的相符 ACK 可改為 `confirmed`。未知 ID、其他裝置的指令 ID 或重複 ACK 不會確認另一筆指令，也不改寫已保存的確認時間。待確認指令與最近 ACK 會跨 Server 重啟保留；再要求新同步後以新指令的 `pending` 為準。`confirmed` 只表示收到裝置的確認，Server 不以 revision 相同推定同步完成，也不能據此證明發聲或畫面成功。

本專案提供上述 Server 契約、API 測試及網頁鬧鐘。ESPHome 原型已有本機快取、斷線執行與 ACK 實作；準時觸發、斷線行為及實際硬體輸出仍須實機驗收。

可重現的要求 → 輪詢 → ACK 順序（以下 ID 皆為範例）：

1. `POST /api/v1/device/register`：`{"id":"bedroom","name":"Bedroom"}`。
2. 管理端 `POST /api/v1/devices/bedroom/commands`：`{"action":"sync"}`；202 回應的 `command.id` 記為 `C`，此時尚未同步完成。
3. 裝置 `POST /api/v1/device/status`：`{"id":"bedroom"}`；在 `commands` 取得 `C`。未帶 ACK 重送會再取得同一筆，Server 重啟後也會保留。
4. 裝置依上述同步流程下載、驗證及持久保存，成功後 `POST /api/v1/device/status`，帶三種已保存 revision 及 `"acknowledged_commands":["C"]`。
5. 回應 `commands` 不再含 `C`，管理端重新載入列表後待確認指令消失。未收到成功回應可重送 ACK；失敗時不帶 ACK，保留舊快取。只會移除該裝置相符的指令。

管理畫面的「已要求同步」不是 ACK；`online`、版本相同或指令消失，都不是硬體已實際響鈴的證據。

### 最小連線檢查

以下在可信任 LAN、`DEVICE_API_TOKEN` 為空的測試 Server 執行；將位址改為裝置實際可達的主機，ESP 上的 `localhost`／`127.0.0.1` 指的是 ESP 自己。註冊與回報會保存測試裝置，先選好穩定 ID，不要每次隨機新增。

```bash
WEBCLOCK_URL='http://192.168.1.20:5000'
curl -i "$WEBCLOCK_URL/api/v1/device/config"
curl -i -H 'Content-Type: application/json' \
  -d '{"id":"bedroom","name":"臥室裝置"}' \
  "$WEBCLOCK_URL/api/v1/device/register"
curl -i -H 'Content-Type: application/json' \
  -d '{"id":"bedroom"}' \
  "$WEBCLOCK_URL/api/v1/device/status"
```

非空 token 時，所有裝置請求另帶 `Authorization: Bearer <實際的 DEVICE_API_TOKEN>`；勿把真實 token 寫進文件、Git、公開韌體或日誌。這個連線檢查只確認 API 可達，不代表已下載／保存排程。

### 錯誤與恢復

| 狀態 | 原因與處理 |
| --- | --- |
| 400 | JSON 欄位、型別、ID、日期或數量不符；如 `Invalid device status fields`。修正請求，不無限重送相同內容 |
| 401 | `A device API token is required`；token 缺少或不符。檢查裝置設定，不自行降成免驗證 |
| 403 | `csrf_failed` 表示管理寫入 token／cookie 缺少、失效或來源不符，重新載入管理頁或取得 token；`Cross-origin management access is not allowed` 表示既有來源檢查不符。檢查同源部署及代理設定；兩者都不等於登入保護 |
| 404 | 已匹配 status／指令路由中的裝置不存在，通常為 `Item not found`；確認連到正確 Server，再依現行註冊流程處理。未知 URL 的 404 不保證 JSON |
| 405 | 方法不支援，例如 PUT 裝置 schedules；可能回 HTML，不當作排程解析 |
| 413 | 請求本文超過 1 MiB；這是上傳限制，不是下載日曆的大小上限 |
| 415 | 需要 JSON 的 POST／PUT 未使用 JSON Content-Type |
| 500 | 儲存 I/O 失敗時為 `Storage failed; previous data has been retained`；保留快取、稍後重試，主機端檢查磁碟與權限 |

先檢查 HTTP 狀態碼，再依 Content-Type 解析；代理登入頁、未預期例外不保證有 `error` JSON。逾時、斷線及 5xx 不 ACK 未完成同步。ACK 成功但回應遺失可重送；格式合法但不屬於該裝置的指令 ID 不會清除其他裝置命令。

韌體的認證／同步失敗不得阻塞基本走時。桌鐘的本機每日鬧鐘可使用 RTC 時間離線運作，詳見 [ESPHome 裝置指南](../guides/esp-home.md#時間斷網斷電與認證)。

### 後續擴充界線

ESPHome 目標中的「未來七天觸發清單」尚未提供 API，現有 `schema_version=2` 不會回 `valid_until` 或完整行事曆聯動事件。`/api/v1/browser-alarms` 也不是七天離線清單，不能代替這個功能。

實作時需另定能力／版本契約，包含清單有效期限、滾動補充、來源更新與失效、刪除、範圍切換，以及容量上限的完整性處理；沿用目前 Server 排程計算，保留既有 schema 2 語意。B2–B4 已提供瀏覽器的獨立裝置認證、群組顯示與個別授權生命週期；主機可明確使用 `--enable-managed` 切換模式，舊 `--enable-managed-test` 為相容別名。ESP 韌體接入新契約仍待後續，不能在舊 status 任意增加尚未支援的欄位。開發順序與硬體驗收見 [ESPHome 裝置指南](../guides/esp-home.md)。

## 舊原型與資料保存

- 裝置指令只支援 `sync`，網頁鬧鐘由瀏覽器合成內建音色；硬體沒有音檔播放服務或 Python 模擬裝置。
- 舊 `schedules.json` 的 `sound`、`volume`、`repeat`、`snooze_minutes` 會留存檔案，編輯其他欄位也保留，但不公開、不套用。排程 API 不接受這些欄位。
- `browser_sound` 與 `skip_holidays` 正常透過排程管理儲存，不沿用舊音檔或舊硬體音量設定。
- 舊裝置硬體欄位、`test_sound`／`restart` 待執行命令同樣留存，但不公開，也不交給裝置。
- `webclock_state/sounds/`、`webclock_state/fake-device/` 等既有使用者資料不會自動刪除。Server 不讀取這些目錄。
- 舊根目錄 `manual_notes.json` 仍會首次複製到狀態目錄，保留原檔。`NOTES_FILE` 和 `WEBCLOCK_STATE_DIR` 仍可覆寫路徑。

請備份整個狀態目錄、提醒檔和 `.env`。`/admin` 的 JSON 匯出仍只包含顯示設定與手動提醒，不含智慧排程或裝置資料。Linux 更新器會備份預設路徑和服務實際設定的 `WEBCLOCK_STATE_DIR`、`NOTES_FILE`，失敗時嘗試一起回復程式、套件與資料。Docker 的自訂路徑仍需自行掛載及備份。操作方式與首次升級步驟見[繁體中文使用指南](../guides/guide.md#備份資料與更新)。

目前用單一 Server process 寫入 JSON，最多 1000 筆排程、100 台裝置；增加多個 worker 前需改用支援跨程序交易的儲存方式。

## 驗證

```bash
python -m unittest discover -s tests -p 'test_*.py'
node tests/test_clock.js
node tests/test_time_format.js
node tests/test_offline.js
node tests/test_schedule_ui.js
node tests/test_alarms.js
node tests/test_calendar_ui.js
node tests/test_management_navigation.js
node tests/test_management_theme.js
node tests/test_group_ui.js
node tests/test_device_enrollment.js
bash -n setup.sh scripts/setup.sh
python3 update_clock.py --help
```

測試涵蓋管理 CRUD、工作日／補班日、跳過、同步版本、存取檢查、裝置回報／確認及舊資料保存。更新整合測試會啟動真實舊版／新版 Server，驗證 Git 升級、外部資料路徑及新版寫入後的失敗還原；需完整 Git 歷史與舊版使用的 `holidays` 套件，缺少時會明確略過。systemd、pip 與 Linux 服務環境查詢使用替身，不代表目標主機部署或硬體驗收。

本機驗證、iPad mini 1／iOS 9 待驗收步驟，以及 2027 年之後工作日資料維護方式，見[第一階段驗收紀錄](../acceptance/phase1-acceptance.md)。
