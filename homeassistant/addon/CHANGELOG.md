# Changelog

## 1.9.6

- 支援 RLCD 響鈴、貪睡、停鈴、逾時與取消狀態回報。可在「程式存取」授權指定桌鐘的唯讀狀態。
- 更新 HA 整合後，可分別啟用提前排程事件與桌鐘響鈴事件，搭配起床燈光、窗簾及其他房間音響藍圖。

## 1.9.5

- RLCD 在「連線 → 伺服器資訊」的語音服務頁列出各服務的主機與連接埠，長網址會捲動。繁中與日文選單加入 Setting 和 Language 提示。
- 語音訓練可試聽、刪除、接續錄音及切換版本。桌鐘能接收自訂詞模型，並減少內建鈴聲對停鈴詞辨識的干擾。

## 1.9.4

- 「語音設定」分別顯示伺服器預設模型與目前轉錄來源。已配對並支援的 RLCD 裝置可接收從 HTTPS 管理頁錄製的自訂詞。
- 修正裝置語音轉錄包含 Hey Jarvis 時無法解析部分固定口令的問題，例如「Hey Jarvis，倒數三秒」。
- Server、Home Assistant App、HACS 整合與卡片版號同步至 1.9.4。

## 1.9.3

- 「語音設定」可選擇模型、匯入或編輯 JSON，並以瀏覽器麥克風或音檔測試轉錄。
- Server、Home Assistant App、HACS 整合與卡片版號同步至 1.9.3。

## 1.9.2

- 管理頁以日常管理、時鐘設定、系統分區。桌面可收合側欄，手機選單保留文字。
- Server、Home Assistant App、HACS 整合與卡片版號同步至 1.9.2。

## 1.8.12

- Server、Home Assistant 附加元件、HACS 整合與卡片版號同步至 1.8.12。
- 自行架設的 Linux WebClock 可為手機 App 與 USB 工具提供自動建立憑證的區網 HTTPS 配對入口。

## 1.8.11

- 修正網頁時鐘切換 12／24 小時制後無法更新，以及配對後的純顯示頁收不到鬧鐘。
- 修正行事曆顯示區間及提醒指派。Server、Home Assistant App、HACS 整合與卡片同步至 1.8.11。

## 1.8.10

- Server、Home Assistant 附加元件、HACS 整合與卡片版號同步至 1.8.10。
- 管理頁與手機 App 支援透過可信的 HTTPS WebClock 入口將 RLCD 桌鐘加入群組，分別使用 USB 與 QR Code 配對。

## 1.8.9

- Server、Home Assistant 附加元件、HACS 整合與卡片版號同步至 1.8.9。
- 附加元件內建的 `8100` 裝置入口僅提供 HTTP，未支援實體 RLCD 桌鐘上傳錄音。

## 1.8.8

- Server 新增語音設定，可在本機或透過區網 Wyoming 服務將 WAV 轉為文字。

## 1.8.7

- 手機 App 可用群組邀請配對 RLCD 或 EE04 桌鐘，Server 會核對邀請群組及裝置憑證。
- Server、Home Assistant App、HACS 整合與卡片版號同步至 1.8.7。

## 1.8.6

- Server 支援手機 App 將文字提醒送到指定的已授權桌鐘，並提供手機鬧鐘卡片所需的桌鐘排程與同步狀態。
- 網頁管理頁分開「新增提醒」與「目前列表」，預選在線且授權有效的裝置，提供群組與裝置全選或全不選，並預填事項日期、時間與顯示時段。
- Server、Home Assistant App、HACS 整合與卡片版號同步至 1.8.6。

## 1.8.5

- Server 提供手機鬧鐘卡片的桌鐘排程套用與同步效期狀態。
- Server、Home Assistant App、HACS 整合與卡片版號同步。

## 1.8.4

- 網頁鬧鐘預設響 10 分鐘，進階設定可逐筆調整為 1–60 分鐘。
- 「系統 → 聲音設定」可設定 Server 新鬧鐘的預設鈴聲，包含靜音。從網頁或 App 建立時均會套用。
- Server、Home Assistant App、HACS 整合與卡片版號同步。

## 1.8.3

- 正式提供手機 App 管理及已配對 RLCD 的鬧鐘派送。Server、App、HACS 整合與卡片版號一致。

## 1.8.2

- Server 支援手機 App 管理與已配對的 RLCD 桌鐘鬧鐘派送。
- Server、App、HACS 整合與卡片同步至 1.8.2。

## 1.8.1

- Server、App、HACS 整合與卡片同步至 1.8.1。
- 六首網頁鬧鐘樂曲無間隔循環，咖啡館爵士與鋼鐵浪潮每輪都接回第一拍。
- 新增清晨鳥鳴、公雞啼叫、雙句開學鐘聲與中文、英文、日文起床語音。六款音效在尾音結束後至少停留 0.5 秒，再重播。
- 保留經典嗶聲，舊版 schema 2 韌體遇到不支援的網頁音色時以嗶聲響鈴。

## 1.8.0

- Server、App、HACS 整合與卡片同步至 1.8.0。
- App 管理介面新增執行日誌、即時 API 監看和最近 7 天的重要操作紀錄。

## 1.7.2

- Server、App、HACS 整合與卡片同步至 1.7.2。
- 文字提醒的「傳送對象」指定接收的群組或裝置。更新桌鐘韌體後，每台可獨立設定文字提醒和行事曆是否顯示。

## 1.7.1

- 此版僅保留 Git 標籤，正式更新請使用 1.7.2。

## 1.7.0

- Server、App、HACS 整合與卡片同步至 1.7.0。
- 網頁鬧鐘新增自訂音色、原檔本機裁切、定時響鈴與帳號內鈴聲管理。完整備份包含自訂鈴聲。
- 網頁時鐘可預覽與設定閃光和震動。App 仍為 experimental，透過 Home Assistant Supervisor 更新。

## 1.6.0

- Server、App、HACS 整合與卡片同步至 1.6.0。
- Server 新增供 WebClock MCP 查詢已授權目標的 API。AI 助理可透過 MCP 新增本地行程、一次性鬧鐘或行程聯動提醒。
- App 維持 experimental，繼續透過 Home Assistant Supervisor 更新。

## 1.5.0

- Server、App、HACS 整合與卡片同步至 1.5.0。
- 顯示設定新增時鐘樣式分頁，提供經典大字、翻頁鐘與七段電子鐘，各具深色與淺色色盤。
- 管理頁提供即時預覽與裝置／群組繼承設定；舊有跟隨樣式值以深色呈現。
- 保留 HA 原生更新入口、Ingress 與持久資料；App 仍標示 experimental。

## 1.4.0

- Server、App、HACS 整合與卡片同步至 1.4.0。
- Server 提供時鐘日期／秒數／星期與訊息顯示設定，並整理鬧鐘觸發、重複及對象選擇。
- 網頁鬧鐘支援略過與恢復，每次響鈴最長一小時。
- 保留 HA 原生更新入口、Ingress 與持久資料；App 仍標示 experimental。

## 1.3.0

- Server、App、HACS 整合與卡片同步至 1.3.0。
- 管理頁與提醒表單重新整理，降低版面密度並改善手機操作。
- 顯示時間區間支援直接輸入日期、年／月／週檢視與拖曳選取。
- 保留 HA Ingress、持久資料與原生更新入口；完整備份與還原流程不變。

## 1.2.0

- Server、App、HACS 整合與卡片同步至 1.2.0。
- 整合顯示實際 Server／Integration 版本與對齊狀態，卡片版本不同時提示重新載入。
- 保留 HA Ingress、持久資料與原生更新入口；完整備份／還原及跨環境安裝維護流程補入回歸驗證。
- 同版獨立 Server 提供 Docker 安全更新與離線救援；HA App 繼續由 HA 管理更新，仍標示 experimental。

## 1.1.0

- Server、Docker、App、整合與卡片統一為 1.1.0；沿用原有 App 版號作為首個公開 Release。
- 公開發行包提供固定版本安裝器、獨立離線時鐘 ZIP 與 SHA256 核對檔，`/api/health` 回報產品版本。
- 提供 App 商店來源與多架構映像發行流程；使用者不需 SSH 或複製原始碼。
- Integration 改用 HACS 標準目錄安裝與更新，三種卡片隨整合提供。
- 啟動日誌提供實際整合網址；支援 HA 使用 HTTPS 時的 Ingress 管理操作。
- 管理入口仍使用 HA Ingress；外部時鐘連接埠維持選用。
- 提供可選加密的完整備份，可將既有 Server 的帳號、私人行事曆與裝置資料搬入 App。

發行、CI 與 HA OS 實機驗收狀態見[維護者紀錄](https://github.com/kcayut/webclock/blob/main/doc/ha-release.md)。

## 0.1.0

- 首個實驗版本：Ingress 管理頁、`/data` 持久化、健康檢查與選用的顯示專用區網連接埠。
