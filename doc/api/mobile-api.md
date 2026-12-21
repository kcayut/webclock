# Mobile API 與離線同步

Server 使用同一份鬧鐘、備忘、群組和裝置資料提供 Web 管理與手機管理。手機自己的鬧鐘由手機儲存和執行。確認 Server 是否支援此介面時，讀取 `GET /api/health` 的 `mobile_api_version`。

## 授權

以下管理路徑以 `/api/v1/mobile` 為前綴。`POST /auth/token` 使用既有管理入口的授權與 CSRF，本文為 `{"name":"我的手機"}`，可選 `expires_in` 秒數。成功回 201，`client.token` 只顯示一次。受管理模式必須先登入，憑證只代表授權當下的管理帳號。自用模式沿用原有可信任管理入口。

其餘 Mobile API 使用 `Authorization: Bearer <token>`。可用 `GET /me` 確認帳號和有效期，`POST /auth/revoke` 撤銷自己的憑證。管理者也可透過既有程式憑證清單撤銷。此憑證授權管理該帳號的鬧鐘、裝置和群組，也能依帳號權限送出備忘。裝置與程式控制 API 各用自己的憑證。傳輸須為 HTTPS，或由主機明確啟用的可信任內網 HTTP。私有回應使用 `no-store`。Home Assistant App 須經授權的 Ingress 管理入口。

## 連線暫停與恢復

憑證繫結核發時的帳號、模式與用戶端。使用原手機憑證讀取 `GET /retention`，確認 `owner_id` 和 `client_id` 都符合目前連結。決定與回報格式沿用[裝置的保留規則](server-api.md#retention)，手機只回報 `counts.alarms`，不含手機自己的鬧鐘、未送出的草稿及重複排程。

- `active` 時先確認決定，再讀取最新排程與版本，依下方順序處理待送變更。
- 收到 `403 sync_paused` 時停止私人請求，重新讀取決定。只有 `keep` 包含 `alarms` 才保留已下載排程。尚未送出的新鬧鐘可留在原連結等待恢復。暫停期間仍能用 `POST /auth/revoke` 移除自己的連結。
- 收到 `403 sync_revoked` 時，依原授權清除伺服器副本及待送資料，儲存後再用 `POST /retention` 回報零筆。若版本已變更，重新查詢決定。完成撤銷後再移除本機憑證。
- 舊版伺服器不提供此端點。已知連線受限時，不可因網路失敗、`404` 或回應格式錯誤自行恢復私人同步。

## 管理端點

| 方法與路徑 | 用途 |
| --- | --- |
| `GET /capabilities`、`GET /targets` | 查看介面版本、時區，以及可指派的有效群組與裝置。`/targets` 回傳 `alarm_ring_duration: true` 時可寫入 `ring_duration_minutes`。App 可按 Server 和帳號保存新鬧鐘的預設對象。 |
| `GET/POST /alarms`、`GET/PATCH/DELETE /alarms/{id}` | 列出、建立、讀取、修改及刪除 Server 鬧鐘。修改及刪除須帶 `If-Match`。 |
| `POST /alarms/preview`、`POST /alarms/{id}/skip-next` | 預覽接受既有排程格式。跳過須同時帶 `If-Match` 與預覽得到的含時區 `expected_occurrence`。 |
| `GET /devices`、`GET/PATCH/DELETE /devices/{id}` | 查詢、改名、撤銷。改名及撤銷須帶 `If-Match`。改名及要求同步須等新裝置第一次回報。 |
| `GET/POST/DELETE /devices/pairing-code` | `/targets` 回傳 `device_pairing_code: true` 時支援。使用與網頁管理共用的未分組配對碼。已有有效碼時，另建回 409。關閉須帶 GET 傳回的 ETag。 |
| `PATCH /devices/{id}/authorization` | 移組、停用及恢復。傳 `{"group_id":null}` 可移回未分組。須帶 `If-Match`。 |
| `GET/PATCH /devices/{id}/display-settings`、`GET/PATCH /devices/{id}/content-settings` | 讀取、調整單台裝置設定。PATCH 沿用既有本文的 `revision`。 |
| `POST /devices/{id}/sync` | 傳 `{"action":"sync"}`，以 202 回覆已排入。待確認的重複請求共用同一指令 ID。 |
| `GET/POST /reminders` | 共用備忘。由 `GET /targets` 的 `memo_audiences` 判斷可用對象。先讀取日期和版本，再送出。詳見[備忘傳送](#備忘傳送)。 |
| `GET/POST /devices/{id}/reminders` | `/targets` 回傳 `desk_reminders: true` 時支援。GET 回傳裝置的 `display_date`。POST 傳 `text` 與此次送出所確認的 `display_date`。建立成功回 201，當天同一裝置已有相同的有效備忘時回 200。送出的日期已變更則回 409 `reminder_day_changed`。成功回應含 `reminder`。 |
| `GET/POST /groups`、`GET/PATCH/DELETE /groups/{id}`、`GET /groups/{id}/members` | 群組管理和成員查詢。單筆修改及刪除須帶 `If-Match`。 |
| `GET/POST/DELETE /groups/{id}/invite` | 舊版 App 使用的群組配對碼。已有有效碼時，另建回 409。關閉須帶 GET 傳回的 ETag。 |
| `GET /devices/{id}/alarm-sync`、`GET /alarms/{id}/deliveries?device_id=…` | 讀取 Server 欲下發版本與裝置回報。每筆鬧鐘可帶 1–10 個 `device_id` 查詢，刪除後仍可查原目標的取消是否套用。 |

`GET /devices` 和 `GET /targets` 的裝置可帶 `capabilities`。裝置透過 `POST /api/v2/device/status` 回報，例如 `{"capabilities":{"audio":false,"display":true,"light":true,"vibration":false}}`。各欄位表示硬體是否支援，缺少欄位代表未知。每次提供此物件會替換先前的能力資料，省略整個物件會保留上次回報。舊版 Server 會拒絕未知欄位，請先更新 Server 再回報 `light` 或 `vibration`。回報能力不會改變鬧鐘的執行方式。

`GET /devices` 的 `alarm_offers` 依裝置 ID 列出 Server 最近一次提供的鬧鐘快照。`schedules` 將排程 ID 對應到 `/alarms` 的 `revision`，供 App 核對目前這筆排程。`state` 可為 `pending`、`clock_not_ready`、`applied` 或 `expired`。同版快照續期會延長有效期限，無須再寫入套用回報。Server 重啟後等待裝置重新取得快照。此欄位供顯示排程狀態，實際響鈴仍由裝置執行。

App 透過 `POST /devices/pairing-code` 傳送 `{"capacity":1}` 建立配對碼。GET 只回傳配對碼狀態與版本。Server 1.8.15 可從網頁管理產生配對碼，再由使用者輸入 App。配對時桌鐘以 HTTPS 呼叫 `/api/v2/device/token/prepare` 與 `/token/join`，並在加入時帶 `"group_id":null`。Server 在同一次寫入中核對配對碼、建立未分組裝置並扣除名額。重送同一筆嘗試可取得原裝置，已分配群組時也會保留目前的群組。舊版 App 的群組配對重送遇到已移組的裝置時會回傳 `pairing_group_changed`。已生效的憑證可以從 `GET /api/v2/device/identity` 查詢目前群組。

`POST /alarms` 接受 `{"request_id":"stable-request-id","schedule":{…}}`。`schedule` 沿用[排程格式](server-api.md#排程寫入與回應)，建立時至少指定一個有效群組或裝置。目標和排程保存在同一筆資料，裝置同時命中群組和單台指派仍只收到一筆。回應含 `schedule.id`、`revision`、`next_occurrence`、`timezone`。同一憑證下重送同一 `request_id` 和內容會回 `replayed: true` 及原始收據。之後用單筆 GET 確認項目是否被更新或刪除。相同 ID 搭不同內容回 409。若回 409 `request_incomplete`，先核對 Server 狀態，避免改用新 ID 重建。

`If-Match` 須為帶雙引號的 `revision`，例如 `If-Match: "<revision>"`。漏帶回 428，過期回 409。Server 在同一把儲存鎖內比對並寫入。同一版本的兩次相異修改，只會接受第一筆改變內容的請求。舊管理路徑仍接受未帶版本的呼叫，能修改資料的客戶端可改帶 `If-Match` 的路徑。多執行緒共用同一個 Server 程序。部署多個寫入程序前，須先改用跨程序交易儲存。

群組 ID 和已配對裝置 ID 由 Server 產生。名稱可以重複，改名、移組和停用保留 ID。撤銷後重新加入取得新 ID。Schema 2 裝置仍自行提供 ID，現有 ESP 韌體用硬體 MAC 產生。舊入口拒絕使用已配對的裝置 ID。

手機提醒只接受帳號持有且授權有效的配對裝置。Server 將提醒保存到既有文字提醒清單，依目標裝置的有效顯示時區限定在當天。成功回應確認 Server 已儲存，桌鐘會透過既有顯示同步取得內容。

## 備忘傳送

1. `GET /targets` 的 `memo_audiences` 包含 `paired`（此帳號所有已配對裝置）和 `selected`（指定群組或裝置）。有權公開的帳號另有 `public`。舊 Server 沒有此欄位時，維持原有單台裝置入口。
2. `GET /reminders` 取得管理端的 `display_date` 與 `revision`。送出時須帶 `If-Match: "<revision>"`。公開備忘可由任何能開啟這台 Server 時鐘頁面的人讀取。
3. `POST /reminders` 傳入 `{"text":"訪客將於三點抵達","display_date":"2026-12-13","audience":"paired"}`。日期請換成剛才讀到的值。僅 `selected` 須另外傳 `"targets":{"group_ids":["group-id"],"device_ids":[]}`，至少選一個有效對象。共用備忘在管理端當天結束時停止顯示。
4. 新增成功回 201，使用最新版本送出相同的有效備忘回 200，兩者都含 `reminder`。缺少版本回 428，版本衝突回 409 `revision_conflict`，請先在管理頁確認結果。跨日回 409 `reminder_day_changed`，取得新日期後須重新確認。無公開權限回 403。離線或發生衝突時不自動重送。

## 裝置同步

1. 裝置連線後，以自己的 Bearer 呼叫 `GET /api/v2/device/alarm-sync`。Server 回傳此裝置的完整排程快照、`revision`、臺北時區、`server_timestamp`、五分鐘 `lease`、對應的 `lease_token`，以及最近一次 `report`。這個快照供應單次日期、每日與星期鬧鐘，每筆的 `ring_duration_minutes` 可設為 1–60 分鐘，預設 10 分鐘。啟用 `skip_holidays` 的每日、星期或日期鬧鐘由 Server 依台灣辦公日曆展開為本週和後四週的日期，包含前一個週日以供跨日補查。沒有符合日期時，僅在裝置快照中停用該筆。專用工作日或假日規則、行事曆連動及自訂音檔等規則列在 `unsupported_schedule_ids`，繼續由既有網頁鬧鐘流程處理。
2. 依快照取代裝置的 **Server 排程區**。快照省略的 Server 鬧鐘應移除，停用的鬧鐘應停止。裝置上的獨立每日鬧鐘由本機繼續保存。失去 Server 私有快照租約時，到期停用這份 Server 排程。裝置需按單調時鐘計算租期，重啟後重新取快照。需重新指定群組或解除綁定時，以新快照為準。
3. 排程寫入完成且時間可信後，送 `POST /api/v2/device/alarm-sync`，本文為 `{"revision":"…","lease_token":"…","sequence":12,"clock_ready":true}`。時間尚未校準可回報 `clock_ready:false`，這時 `applied_at` 為 `null`。快照租約由 Server 驗證，到期或內容改變回 409。較舊序號回 409，相同序號與內容重送取得同一份回報。App 顯示 `applied` 表示最後一次已套用同版快照，實際是否響鈴仍需裝置驗收。`desired:false` 且 `applied` 表示裝置已套用移除該鬧鐘的快照。

回應含 `daily_alarm: 1` 時，支援的桌鐘可用同一把裝置憑證另行[同步專屬每日鬧鐘](control-api.md#桌鐘每日鬧鐘的離線操作)。這筆鬧鐘由桌鐘本機響鈴，排程快照不會重複下發。舊版 Server 未提供此欄位時，保留本機設定。

回應含 `event_scope` 時，桌鐘可另外透過[響鈴狀態 API](alarm-events.md) 上報開始、貪睡、停鈴與逾時。排程 ACK 只表示取得快照。

## RLCD 八組本機鬧鐘

這些鬧鐘由桌鐘保存並執行。請與每日鬧鐘及具租約的派送排程分開處理。裝置首次交換成功後，管理端的裝置清單會標示 `local_alarms_available`。

- 桌鐘以 HTTPS 和裝置 Bearer 呼叫 `POST /api/v2/device/local-alarms`。初次送出 `{"changes":[]}` 讀取現況。後續每次最多提交八個不同槽位，每筆含 `slot`（0–7）、上次讀到的 `rev`、原值 `base` 與新值 `value`。只有版本和原值都符合才套用。過期項目不寫入，回應的 `slots` 依順序包含全部八個槽位各自最新的 `rev` 和 `value`。
- 管理端用 `GET /api/v1/devices/<device_id>/local-alarms` 取得 `scope` 和 `slots`。以 `PATCH` 送到相同網址，本文為單筆變更加上讀取時的 `scope`。綁定、版本或原值不同時回 409 `revision_conflict`，請保留草稿、重新讀取並由使用者確認。
- 空槽和刪除用 JSON `null` 表示，刪除後保留版本。非空值例如 `{"name":"起床","time":"07:00","days":31,"enabled":true,"tone":0}`。名稱最多 48 個 UTF-8 位元組，不含控制字元。時間採臺北時區 24 小時制，星期一至日分別為位元 0–6，至少選一天。鈴聲 0 為一般鈴聲，1 為短嗶聲。
- 桌鐘保存上次同步值、目前值及待送狀態。雙方修改不同欄位可合併，同欄異值、刪除與修改衝突或版本回退時，保留兩份內容交由 BLE App 確認。衝突期間繼續執行本機版本，其餘槽位可正常交換。

## 鬧鐘建立與修改來源

管理端的排程清單以排程 ID 對應 `origins`，本機鬧鐘頁則按八個槽位順序提供 `origins`。每項以 `created` 分組，以 `modified` 標示最後一次實際改動。來源有桌鐘（含桌鐘語音）、手機 BLE、手機 App、伺服器、外部程式及未知。舊資料無法辨識來源時保留未知。重送、讀取和衝突不改標籤，刪除再新增可改變建立來源。這些欄位只供辨識，不能用於授權。

支援來源的 RLCD 在本機鏡像請求加上 `X-WebClock-Alarm-Origins`。每槽兩字元，依序代表建立和修改，`b`、`s`、`u` 代表手機 BLE、伺服器、未知。離線刪除重建原有槽位用 `Bb`。只有附此標頭才回傳 `origin_codes`，讓重新綁定的桌鐘能保留來源。一般排程、BLE 編輯和手機格式維持原樣。

**後台資料格式有不向下相容的變更。** 新版可讀取舊資料。升級前請先做完整備份。寫入新版 `schedules.json` 的 `_origin` 或 `devices.json` 本機鏡像的 `origins` 後，舊版無法讀取這些資料。若需回退，請搭配升級前的備份，回退前另存新版異動。

## 離線送出順序

- 同一台裝置或手機將待送請求連同本機流水號、操作內容和原始版本持久保存。相同資源逐筆送出，等前一筆確認再送下一筆。裝置保存同步回報序號，重連時可從 `report.sequence` 補回下限。設備日期、時間和時區不參與排序。
- 連線時先取得現況與版本，再處理佇列。新增鬧鐘逾時沿用原 `request_id`。修改逾時先讀 Server 判斷是否已保存，遇版本衝突顯示目前值給使用者確認。新增群組、核發憑證和邀請是線上操作，逾時後先查清單或邀請狀態，由使用者決定是否重試。
- 兩台不同裝置的離線紀錄沒有共同時鐘。Server 依收到並成功提交的順序處理，以版本判斷是否仍可套用。已經錯過的單次動作不補跑。相對時間要等取得可信日期時間後再換算，避免把離線時說的「明早」套到重連當天。

RLCD 透過 HTTPS 群組憑證使用這個端點，與本機每日鬧鐘的雙向同步可同時運作。遠端排程在重開機後重新取得。快照最多容納 64 筆排程與 128 KiB 的排程內容，優先收錄啟用中的項目，超額項目列入 `unsupported_schedule_ids`。有聲排程使用 RLCD 的 microSD 鈴聲或內建提示音。
