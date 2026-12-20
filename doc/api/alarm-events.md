# 桌鐘響鈴狀態 API

桌鐘使用配對時設定的 HTTPS 來源和裝置 Bearer 憑證。其他 Server 可以實作相同的配對、[裝置同步](mobile-api.md#裝置同步)及以下 JSON 契約。桌鐘不需要 HA 位址、HA token 或固定網域，亦不會把配對憑證轉送到另一個網址。要換 Server，請重新配對，或在原 Server 上實作轉接。只提供一個任意 webhook 無法完成配對與授權。

RLCD 的每日鬧鐘、本機八組（含手機 BLE 設定）和伺服器指派排程共用一個響鈴工作階段。同時到點只回報一次開始，還有任一組在響就沿用同一工作階段。再睡到點沿用識別碼並遞增序號。上報只含工作階段狀態，排程的建立及修改來源另存於[管理端](mobile-api.md#鬧鐘建立與修改來源)。離線或沒有有效事件授權時，本機可獨立響鈴，事後不補送舊事件。

## 裝置上報

1. 從 `GET /api/v2/device/alarm-sync` 取得 `event_scope`、`server_timestamp` 和租約。`event_scope` 是 64 位小寫十六進位的授權版本，裝置直接沿用。舊 Server 未提供此欄位時，桌鐘照常同步且不送狀態。
2. 在有效租約內向同一來源送出 `POST /api/v2/device/alarm-events`，帶 `Authorization: Bearer <裝置憑證>` 和 `Content-Type: application/json`。使用同步時取得的伺服器毫秒加上單調時鐘經過時間。以下時間、識別碼及版本都是示例。

```json
{
  "scope": "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa",
  "session_id": "bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb",
  "sequence": 2,
  "event": "alarm_snoozed",
  "changed_at": 1800000000000,
  "observed_at": 1800000000000,
  "snooze_minutes": 5
}
```

| 欄位 | 定義 |
|---|---|
| `session_id` | 每台桌鐘當次響鈴使用隨機 32 位小寫十六進位值。重疊播放合為一個響鈴狀態，未重疊的貪睡再響沿用原 ID。 |
| `sequence` | 1 至 4294967295 的整數。狀態變更時遞增，重送和持續響鈴的心跳沿用原值。 |
| `event` | `alarm_started` 開始或再響、`alarm_snoozed` 貪睡、`alarm_dismissed` 按鍵或語音停鈴、`alarm_timeout` 響鈴逾時、`alarm_cancelled` 系統取消。只有明確停鈴適合啟動起床簡報。 |
| `changed_at`、`observed_at` | Unix 毫秒。一般相同。持續響鈴約每 6 秒更新後者，前者維持這次狀態的開始時間。 |
| `snooze_minutes` | 貪睡時為 5、10 或 15，其他狀態為 0。 |

成功為 HTTP 200 與 `{"event_id":"…"}`。Server 從已驗證憑證決定裝置身分，以授權版本、session 與序號產生穩定的 64 位小寫十六進位事件 ID。上報不接受自填裝置 ID、名稱、音訊或其他欄位。格式錯誤回 400，憑證無效回 401，未授權或非 HTTPS 回 403，授權版本變動、倒序或過期回 409。觀測時間須晚於伺服器現在減 10 秒，最多快 2 秒。收到 409 後重新同步，勿重放舊資料。

## 程式讀取

以獨立的程式 Bearer 憑證呼叫 `GET /api/v1/control/alarm-events`。須有 `alarm_events:read` 和明確的 `device_ids`，只給群組或 `schedules:read` 無法讀取。可單獨核發唯讀憑證，無須排程寫入權限。每次查詢核對帳號、桌鐘與群組授權，回應禁止快取。

```json
{
  "server_timestamp": 1800000000456,
  "events": [{
    "device_id": "cccccccccccccccccccccccccccccccc",
    "event_id": "dddddddddddddddddddddddddddddddddddddddddddddddddddddddddddddddd",
    "session_id": "bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb",
    "sequence": 2,
    "event": "alarm_snoozed",
    "changed_at": 1800000000000,
    "observed_at": 1800000000000,
    "snooze_minutes": 5
  }]
}
```

每台裝置只回最近 15 秒內的最新觀測。用 `event_id` 去重，以 `changed_at` 排除訂閱之前的狀態變更，用 `observed_at` 確認仍在響鈴。未取得新鮮資料時狀態未知，請停止延伸播放，勿判定使用者已起床。

此介面用於即時聯動。Server 在單程序記憶體保留短期觀測，重啟後清空。快速停鈴可能在讀取前覆蓋開始事件，斷線也可能漏掉最後一次回報。未保證逐筆送達。桌鐘回報的是響鈴程式狀態，無法驗證喇叭出聲或播放完成。倒數、番茄鐘與試響不會上報。
