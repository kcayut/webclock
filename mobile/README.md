# WebClock 手機鬧鐘

Android 與 iOS 共用鬧鐘介面和 Mobile API 同步規則，各自透過系統排程響鈴。可以先使用單機鬧鐘，再從「設定」連結 WebClock Server。

- **世界時鐘**可搜尋、新增與移除城市，城市時間依當地時區與夏令時間顯示。
- **碼錶**支援開始、分圈、停止、繼續與重設。分圈同時顯示單圈與累計時間。
- **計時器**可自行輸入時、分、秒，也能在手機上新增、命名、編輯和刪除多筆常用時間。拖曳清單左側把手可調整順序。點選常用時間後按「開始」執行倒數。每次可啟動一組，支援暫停與繼續。背景響鈴使用手機的鬧鐘權限。
- 「裝置」與「設定」位於右上方，底部用來切換四種時鐘功能。
- 介面依手機的首選系統語言顯示繁體中文、英文或日文，其餘語言顯示英文。自訂的鬧鐘、裝置、群組與常用時間名稱保留原文。iOS 已交給系統排程的通知會在重新排程時取得新的語言。

## 開發建置

- **Android 12 以上**。將 `mobile/android` 用 Android Studio 開啟，使用 JDK 17 與 Android SDK 35。命令列執行 `cd mobile/android && ./gradlew assembleDebug`，APK 位於 `build/outputs/apk/debug/`。
- **iOS 26 以上**。用 Xcode 26 或更新版本開啟 `mobile/ios/WebClock.xcodeproj`。實機執行時選取相同的 Apple 開發團隊為 WebClock 與 SnoozeWidget 簽署。兩個目標的 Bundle ID 維持主 App 與擴充套件的前綴關係。選 WebClock scheme 執行。

## 響鈴與同步

- 關閉重複鬧鐘後，可在鬧鐘卡片點「跳過這次」，卡片會顯示下一次響鈴時間。編輯既有鬧鐘時，可用「關閉鬧鐘」回到相同操作。可跳過手機及每週重複的伺服器排程，伺服器排程依臺北時間計算。iOS 預先排定被跳過星期的後續四週，在跳過日期過後開啟 App 或停止該鬧鐘時恢復完整週期。
- 手機鬧鐘保存在手機。Android 首次使用請確認鬧鐘與提醒、通知以及全螢幕通知權限。Android 重啟後會在首次解鎖時恢復排程。iOS 使用 AlarmKit，稍後提醒由系統及 Live Activity 顯示。請以鎖定畫面的實機響鈴驗收各平台支援。
- Android 若有多項提醒重疊，響鈴畫面會依觸發順序呈現。計時中的顯示使用系統經過時間，重新啟動後會用已保存的時間估算剩餘倒數。
- 鬧鐘的「進階設定」可選擇 1–60 分鐘的響鈴時長，預設 10 分鐘。Android 本機可直接設定。伺服器鬧鐘需 Server 1.8.4 以上，桌鐘需一併更新韌體才能套用。iPhone 本機的響鈴時長由 iOS 管理。
- 還沒有管理伺服器時，從「設定」的連結表單下方開啟 [GitHub 下載頁](https://github.com/kcayut/webclock/releases/latest) 或掃描 QR Code。手機管理需要 Server 1.8.2 以上版本，亦可依[原始碼安裝說明](../doc/development/source-installation.md#source-install)安裝。
- 「設定」接受有受信任憑證的 HTTPS 伺服器。受管理模式填入 WebClock 帳號密碼，自用模式可留空。密碼限用於當次登入，手機憑證存於系統 Keychain 或 Android Keystore 保護的儲存區。
- 管理頁可查看裝置與群組、改名、調整裝置所屬群組和要求重新同步。新鬧鐘可選手機、裝置、群組或同時選取。手機使用目前時區。WebClock Server 排程採臺北時間。
- App 保存待送變更。回到 App 或保持 App 開啟且恢復連線時會重試。只有裝置回報後才顯示已套用。兩端修改不同欄位可合併，同欄位衝突時編輯頁會保留手機變更並顯示伺服器版本。
- 鬧鐘卡片顯示手機的本地排程，以及臺北時間的桌鐘排程和逐台套用狀態。停留在鬧鐘列表時自動更新。Server 1.8.5 起可回報桌鐘排程已失效或裝置時間尚未校準。連不上 Server 或缺少最新回報時，卡片會標示裝置狀態未確認。
- 舊桌鐘韌體能否套用與回報 Mobile API 排程取決於該裝置的韌體版本。Server 契約見 [Mobile API](../doc/api/mobile-api.md)。

同步與計時規則測試可從專案根目錄執行 `node --test mobile/tests/*.test.cjs`。
