# 裝置與 AI 程式寫入 API

Home Assistant、ESP 或 AI agent 可用同一套 HTTP API 建立、修改、刪除鬧鐘與 WebClock 本地行事曆事件，再獨立指派給已授權群組／裝置。API 不支援音檔上傳、本地重複事件或 Google／iCloud 寫回；鬧鐘支援內建音色、排程規則及外部重複行程聯動。

程式建立的內容不會自動廣播；self 模式也一樣。新鬧鐘必須明確指派給已完成六碼加入的群組／裝置，接收端使用 v2 裝置同步；匿名 self 畫面及舊 schema 2 裝置不會取得這些程式鬧鐘。後台建立的鬧鐘依管理頁的內容指派規則顯示。WebClock 本地事件也預設不公開；管理者可另外選擇公開顯示事件，但聯動這類事件的鬧鐘不支援舊 schema 2。

## self 與 managed 身份

| 項目 | self | managed |
|---|---|---|
| 憑證發行者 | 既有 self 管理入口／HA Ingress 的管理者 | 登入的管理員或一般成員，限自己的資料空間 |
| 程式如何呼叫 | 獨立的 `Authorization: Bearer …` 程式憑證 | 同樣使用獨立程式憑證 |
| 傳輸 | 信任的區網可使用 HTTP；公開網路使用 HTTPS | 預設 HTTPS；主機可明確允許可信任內網 HTTP（見[連線設定](../operations/accounts-and-https.md#https)） |
| 授權範圍 | 安裝實例的 owner、指定 scope 與資源 | 目前 owner、managed 模式、指定 scope 與資源 |

即使 self 管理頁在可信任區網不需登入，程式寫入 API 仍必須帶憑證。顯示裝置 token、六碼加入碼、`DEVICE_API_TOKEN`、管理頁 Cookie 都不能取代程式憑證。憑證只在核發時的模式與帳號有效。切換後保留摘要、授權範圍與到期日。清單可用 `sync_state` 分辨 `paused` 與 `revoked`，這兩種狀態也會回傳舊版欄位 `mode_changed: true`。暫停期間讀寫回 `403 sync_paused`，恢復條件後可沿用未到期的金鑰。手動暫停須先在「模式與帳號」恢復。收到 `sync_revoked` 時停止重試並清理程式管理的副本。已撤銷、過期或因歷史還原失效的憑證需要重新核發。HA App 的 self 儲存模式與 WebClock managed 登入是不同模式。

在管理頁「程式存取」(`/integrations`) 建立及撤銷憑證；進階管理也可呼叫 `POST /api/v1/control-clients` 核發；`GET /api/v1/control-clients` 列出；`DELETE /api/v1/control-clients/<id>` 撤銷。這些管理操作使用管理身分、CSRF 與入口限制。核發內容範例：

```json
{
  "name": "Home Assistant",
  "scopes": ["schedules:read", "schedules:write", "events:read", "events:write", "assignments:write"],
  "group_ids": ["REPLACE_GROUP_ID"],
  "device_ids": [],
  "calendar_source_ids": [],
  "schedule_ids": [],
  "event_ids": [],
  "expires_in": 2592000
}
```

憑證只在核發回應中顯示一次，伺服器保存摘要；到期／撤銷後即失效。空資源清單不代表全部權限：憑證可操作自己成功建立的內容，以及明確授權的既有內容。讀取與寫入 scope 分開；指派另需 `assignments:write` 與明確群組／裝置 ID。外部行程聯動需授權 `calendar_source_ids`；自己建立的 WebClock 事件可用其精確 ID 聯動，不因此取得全部本地事件的權限。

若只需要接收桌鐘的響鈴、貪睡、停鈴與逾時，核發 `alarm_events:read` 並指定 `device_ids`，使用 [GET /api/v1/control/alarm-events](alarm-events.md#程式讀取)。此權限不包含寫入操作。

## 請求與版本

全部程式端路由位於 `/api/v1/control`，內容為 JSON。伺服器驗證所有時間、規則、身份與目標；不要讓模型自行推定保存成功。

| 操作 | 路徑 | JSON 內容 |
|---|---|---|
| 憑證範圍 | `GET /identity` | 無 |
| 可指派目標與台北時間 | `GET /targets` | 需 `assignments:write`，只列出已授權目標的名稱與識別值 |
| 外部事件目錄 | `GET /calendar-events?source_id=<授權來源>` | 無；可重複 source_id |
| 列出 | `GET /schedules`、`GET /events` | 無 |
| 讀取 | `GET /schedules/<id>`、`GET /events/<id>` | 無 |
| 建立 | `POST /schedules` | `{"request_id":"stable-request-001","schedule":{...}}` |
| 建立 | `POST /events` | `{"request_id":"stable-request-002","event":{...}}` |
| 修改 | `PATCH /schedules/<id>`、`PATCH /events/<id>` | `{"revision":"上次讀到的版本","schedule或event":{要修改的欄位}}` |
| 刪除 | `DELETE /schedules/<id>`、`DELETE /events/<id>` | `{"revision":"上次讀到的版本"}` |
| 讀取指派 | `GET /<schedules或events>/<id>/targets/<group或device>/<target_id>` | 無 |
| 更改指派 | 同上，`PUT` | `{"revision":"指派版本","assigned":true}` |

單筆保存／讀取回傳 `schedule` 或 `event` 及 `revision`；鬧鐘也回傳 `next_occurrence` 與其狀態。清單回傳 `schedules`／`events` 陣列，每筆保留自己的版本。刪除回傳 `status: deleted` 與 ID。指派回傳 `assigned` 與指派版本，不能拿事件版本取代指派版本。

`request_id` 使用 8–128 位英數、底線或連字號，每次新的建立操作使用新 ID。斷線後重送相同 ID 與相同內容，可拿回原建立結果；不可用新 ID 無條件重試。重送回應的 `replayed: true` 表示原始保存結果，內容可能已修改或刪除，請再 GET 讀回目前狀態。相同 ID 換內容會得到 `409 idempotency_conflict`。`409 request_incomplete` 表示前次保存中斷，資料若仍與原候選完全一致會自動完成收據；無法確認時需要管理者檢查，不能自行再次建立。

修改／刪除必須帶上次讀取的 SHA-256 `revision`；衝突會得到 `409 revision_conflict`。客戶端應重新讀取並讓使用者或代理確認如何合併，不能自動抓新版本覆蓋。建立內容與指派是兩個獨立操作，各自回傳結果，不提供跨操作的原子交易。

## 鬧鐘與事件範例

每日 07:30 的鬧鐘內容，沿用既有 Asia/Taipei 排程：

```json
{"name":"起床","time":"07:30","enabled":true,"rule":{},"browser_sound":"bell"}
```

建立一個事件，事件開始前一天顯示，直到結束：

```json
{
  "title": "開會",
  "start": "2030-10-09T14:00:00+08:00",
  "end": "2030-10-09T15:00:00+08:00",
  "timezone": "Asia/Taipei",
  "all_day": false,
  "enabled": true,
  "display_window": {"mode":"relative","before_minutes":1440,"end":"event_end"}
}
```

`display_window` 只控制顯示，不改事件時間。支援 `{"mode":"day"}`；相對區間的 `end` 可選 `event_end` 或 `day_end`；指定區間使用 `{"mode":"absolute","start":"2030-10-08T18:00","end":"2030-10-09T15:00"}`，按該事件時區解讀。全天事件的 `start`／`end` 使用 `YYYY-MM-DD`，結束日期不包含在事件內。

要在這項事件前 15 分鐘開鬧鐘，取得建立結果的事件 `id` 後，再建立以下鬧鐘：

```json
{
  "name":"開會前提醒",
  "time":"00:00",
  "calendar_link": {
    "mode":"event",
    "source_ids":["webclock"],
    "offset_minutes":15,
    "target":{"source_id":"webclock","uid":"REPLACE_EVENT_ID","scope":"occurrence","recurrence_id":""}
  }
}
```

聯動模式的觸發時間由事件起點與提前分鐘數決定；`time` 是既有鬧鐘格式的必填欄位。更改事件後，下一次鬧鐘會重新計算；停用／刪除事件則不再產生該事件的觸發。事件和鬧鐘仍需各自指派給接收端。

## 桌鐘每日鬧鐘的離線操作

手機配對的桌鐘收到 `GET /api/v2/device/alarm-sync` 回傳的 `daily_alarm: 1` 後，可用 HTTPS 與自己的裝置 Bearer 呼叫 `/api/v2/device/daily-alarm`。以 `POST {"generation":0}` 取得或建立固定的專屬排程，`GET ?generation=0` 讀回目前狀態。提交操作時使用下方格式，省略 `device_id`。Server 依憑證決定裝置與擁有者，拒絕指定其他裝置。原排程解除綁定後才可依序建立下一代。
`GET /api/v1/control/desk-operations?device_id=…&generation=0` 讀取該桌鐘的每日鏡像。`POST /api/v1/control/desk-operations` 提交一至 64 筆順序遞增的操作。只有原本建立這筆每日鏡像的程式憑證可以讀寫，且須同時有鬧鐘讀寫權限。既有 `POST /schedules` 的 `<device_id>-daily-<generation>` 收據用於識別鏡像，裝置改名與本機時間均不參與識別。

仍有效的鏡像回 200。只有 `404 desk_slot_detached` 表示 Server 已結束該筆鏡像，桌鐘須停用原每日鬧鐘。舊 Server 不支援此路徑時會回一般 404，桌鐘保留本機設定與待送紀錄。

```json
{
  "device_id": "wc-001122334455",
  "generation": 0,
  "operations": [{"sequence": 12, "kind": "set", "value": 1890, "skip": 0}]
}
```

`value` 用 0–1439 表示停用時保留的分鐘數，啟用時再加 1440，例中的 1890 表示 07:30 已啟用。`kind` 可為 `set`、`skip`、`resume`。略過和恢復的 `skip` 使用指定響鈴的 Unix 分鐘。`set` 的 `skip` 為 0 時清除未來略過記錄。每台裝置的序號採本機持久計數，跨世代延續。

回應包含 `item_id` 和逐筆 `receipts`。`applied` 表示效果保留於套用結果，`superseded` 表示被較新的有效操作或現有排程取代，`skip_expired` 表示指定時刻已過，`detached` 表示專屬每日鏡像已被刪除或不再適用。回執永久綁定原操作內容，同序號異內容或回放尚未接收的較舊序號回 409。正常重送取得原回執，已接收的操作不會再改寫排程。停機中斷後，Server 在下一次讀取排程時完成已保存的待處理寫入。

管理者可透過 `GET /api/v1/schedules/{id}/desk-operations` 或 `GET /api/v1/mobile/alarms/{id}/desk-operations` 查看逐筆結果，每頁 100 筆，以 `next_offset` 取下一頁。Server 每個帳號目錄最多保存 10,000 筆，使用裝置憑證的單台桌鐘最多 2,048 筆。已滿回 507，待送佇列會留在原桌鐘。完整主機備份包含這些回執。

## Home Assistant 操作

先完成原有六碼加入，再於 WebClock 整合「選項」貼入**程式憑證**。留空保留目前憑證；勾選移除即停止後續程式操作。憑證不會放入卡片、sensor 屬性或自動化參數；仍須保護 HA 設定及備份。

整合提供 `list_alarms`、`create_alarm`、`update_alarm`、`delete_alarm`，以及對應的 `list_events`、`create_event`、`update_event`、`delete_event`。`get_target`／`assign_content` 用於群組或單台指派。`list_calendar_events` 以 `source_ids` 陣列取得已授權外部來源未來一年的行程目錄，供選擇精確事件聯動；本地事件使用 `list_events`。

```yaml
action: webclock.create_alarm
data:
  request_id: morning-alarm-20301009
  schedule:
    name: 起床
    time: "07:30"
    rule:
      dates: ["2030-10-09"]
response_variable: saved_alarm
```

需要重送時保留同一 `request_id`；要在另一日重新建立，產生另一個 ID。後續修改使用回應中的 `saved_alarm.schedule.id` 與 `saved_alarm.revision`。原有鬧鐘可先用 `webclock.list_alarms` 取得 ID／版本。設定未載入、缺少憑證、權限拒絕與版本衝突都會讓 action 失敗，不會回傳假的成功。

指派先呼叫 `webclock.get_target`，傳入 `resource: schedules`（或 `events`）、內容 `id`、`target_kind: group`（或 `device`）、`target_id`；再以取得的指派 `revision` 與相同欄位呼叫 `webclock.assign_content`，加上 `assigned: true`／`false`。

## AI agent／一般程式

<a id="webclock-mcp"></a>

### 用 MCP 設鬧鐘與新增行程

助理端安裝、憑證設定、可直接複製的 Codex 指令與連線測試，請見 [MCP 安裝與使用指南](../guides/mcp.md)。

MCP 呼叫沿用建立路由，額外帶入 `assignment_target`（例如 `group:<id>`，只建立事件可用 `null`）。此模式同時需要內容的讀、寫權限。回傳 `item_id`、`saved`、`replayed`，有目標時也回傳指派狀態；相同請求 ID 更換目標會產生衝突。重送時若內容已刪除，`saved` 為 `null` 並附 `current_error`。

### 使用命令列

標準庫工具 `scripts/control_clock.py` 可直接供受控 agent 或自動化使用。伺服器來源及憑證由環境預先設定；模型操作不接受任意 URL、額外標頭或憑證參數，不跟隨 HTTP redirect。不要把 token 寫進提示詞或提交的檔案。

```bash
export WEBCLOCK_SERVER_URL=https://clock.example
# 輸入時不回顯；環境變數應由宿主的秘密管理機制注入。
read -r -s WEBCLOCK_WRITE_TOKEN
export WEBCLOCK_WRITE_TOKEN
python3 scripts/control_clock.py identity list
python3 scripts/control_clock.py calendar-events list --source-id REPLACE_SOURCE_ID
python3 scripts/control_clock.py schedules list
python3 scripts/control_clock.py events create < event-request.json
python3 scripts/control_clock.py events get REPLACE_EVENT_ID
python3 scripts/control_clock.py events update REPLACE_EVENT_ID < event-update.json
python3 scripts/control_clock.py events target REPLACE_EVENT_ID --target-kind group --target-id REPLACE_GROUP_ID
python3 scripts/control_clock.py events assign REPLACE_EVENT_ID --target-kind group --target-id REPLACE_GROUP_ID < assignment.json
```

`event-request.json` 包含 `request_id` 與上方 `event` 內容；修改包含 `revision` 與 `event`，指派包含 `revision` 與布林 `assigned`。成功輸出伺服器實際 JSON，失敗以非零結束碼及不含憑證的錯誤 JSON 回報。

ESP 可用同一契約送 JSON 與 Bearer 標頭；需要保存未完成建立操作的 `request_id`，恢復網路後重送原內容。此 API 提供伺服器與通用客戶端契約；ESP 本機輸入介面尚未實作，也未完成實機驗收。

建立收據目前最多保存 10,000 筆，不會依時間自動刪除。達上限回傳 `capacity_reached`，需管理者處理；高寫入量或跨操作交易需求應改用具交易能力的儲存，不能靠清空收據規避重複建立保護。

## 驗證與狀態

本機 HA 測試使用 Home Assistant 2026.9.4／Python 3.14；測試涵蓋憑證分離、無 redirect／cookie、固定路徑、版本衝突、缺少憑證、選項保留／撤銷與 CLI JSON 契約。可執行：

```bash
python -m unittest discover -s homeassistant/tests -p 'test_*.py' -v
node homeassistant/tests/test_cards.js
```

伺服器已保存、裝置已同步與實際響鈴仍是三種不同狀態。這些測試不代表已部署到使用者的 HA、ESP、舊 iPad 或揚聲器。HTTP 錯誤不應以全權管理帳密或匿名重試來繞過。

HA 官方參考：[action 註冊與回應](https://developers.home-assistant.io/docs/dev_101_services/)、[action 錯誤處理](https://developers.home-assistant.io/docs/core/integration-quality-scale/rules/action-exceptions/)。
