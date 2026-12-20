# WebClock 安裝交付與 Home Assistant 發行

一般使用者請看[Server 安裝](installation.md#home-assistant)與[整合／卡片安裝](home-assistant.md#安裝整合)。本頁供維護者發行與記錄驗收使用。

## 目前狀態

- **[v1.9.8 已公開發布](https://github.com/kcayut/webclock/releases/tag/v1.9.8)**。前一個公開正式版為 1.9.7。升級前請完整備份伺服器，並查看[本版發行紀錄](releases/v1.9.8.md)中的資料回退、RLCD 分割表與 Docker 更新器說明。
- Server、Docker、HA App、HACS 整合與卡片統一版號；HA App 仍標示 `experimental`。
- HA OS 商店／HACS 實際更新、完整備份搬家、主機斷電／重開機、實體 ARM、舊 iPad、音訊及長時間運行仍需實機驗收；詳見[更新驗證紀錄](acceptance/docker-ha-update-acceptance.md)。

<a id="release-1-9-8"></a>
## 1.9.8 發行驗證（2026-12-21）

- GitHub 與 Gitea 的 `v1.9.8` 均指向 `1bc6cf6712c53cac2ced4a30d410bf7be27e9c23`。[發行 CI](https://github.com/kcayut/webclock/actions/runs/50655832270) 七項工作通過。CI 的 23 項 Home Assistant 測試通過，830 項 Server 測試略過 5 項。本機在隔離副本分批執行，補跑 HTTPS、TLS、升級與 MCP 測試後，830 項均通過。
- [八份公開檔案](https://github.com/kcayut/webclock/releases/tag/v1.9.8)均可匿名下載，與本機產物逐位元組相符。`SHA256SUMS` 五筆校驗通過。Server、離線時鐘和配對工具分別有 284、18、3 個檔案。公開 Server 套件啟動及重啟後可讀取原測試排程，檔案內容未變。
- 已用標籤內的裝置公鑰驗證 RLCD 更新清單，最新版下載入口回傳相同清單。通用映像為 4,902,880 位元組，SHA-256 為 `7967c6cb52fbfb04fc1dd5424c48934bbeffed309bfe2a75bb57420d73fa1243`，需要每槽 6 MiB。
- 匿名驗證 Server 與 HA App 的 `linux/amd64`、`linux/arm64` 映像，架構、版本及提交均相符。Server 索引摘要為 `sha256:87d36c1959cebe93d664977753e988316cdd597799c42214be58745bd50a7889`，App 為 `sha256:098a66adf479e9471a00af1ade90f6bfeba52584a82a81919d79704085340e9d`。
- [公開版 systemd 與 Docker 全新安裝](https://github.com/kcayut/webclock/actions/runs/50657074767)、[Docker 由 1.9.7 升級至 1.9.8](https://github.com/kcayut/webclock/actions/runs/50657071328)及 [Linux 升級、備份、還原與故障復原演練](https://github.com/kcayut/webclock/actions/runs/50655728978)均通過。
- 本機通過韌體主機測試及 40 項韌體 Python 測試。400 × 300 模擬畫面已檢查繁中、英文、日文的六款小助理選單、提示列、長回覆和錯誤畫面。實機使用相同韌體原始碼的本機 OTA 版，確認穩定開機、預設 A、游動與文字正常。曾記錄 SPI 錯誤，後續 125 秒未重現，成因待查。公開通用映像尚未另行刷入實機。
- 已知限制包括手機刪除鬧鐘後重用同一編號可能沿用專屬鈴聲，請在桌鐘「鬧鐘清單」核對。GitHub 限流時網頁可能只顯示一般錯誤，可從[宿主機日誌](operations/update-operations.md#docker-升級停在-checking)查看重試期限。

<a id="release-1-9-7"></a>
## 1.9.7 發行驗證（2026-12-20）

- GitHub 與 Gitea 的 `v1.9.7` 均指向 `5a2d4507c5b6cbf81b9a39bc672f688e454b850a`。[發行 CI](https://github.com/kcayut/webclock/actions/runs/50605511087) 的七項工作均通過，涵蓋 Home Assistant 整合與卡片、systemd 安裝、雙架構 App 及 Server 的建置與測試。CI 的 814 項 Server 測試略過 5 項，隔離本機環境已執行全部 814 項並通過。
- [正式版八份檔案](https://github.com/kcayut/webclock/releases/tag/v1.9.7) 均可匿名下載，與本機產物逐位元組相符。`SHA256SUMS` 的五筆校驗通過。Server、離線時鐘和配對工具分別有 283、18、3 個檔案。以公開 Server 壓縮檔啟動及重啟後，既有測試排程可讀，檔案內容未變。
- 已用標籤內的裝置公鑰驗證 RLCD 更新清單簽章，並確認最新版下載入口回傳相同清單。1.9.7 通用映像為 4,235,264 位元組，SHA-256 為 `a5f793ceb914f0bed2d8cc04dc8f13fc43e7b90dbf9286d6f37ea9313b381fbf`。舊版 4 MiB 雙槽須先透過 USB 遷移至 6 MiB 雙槽。
- 匿名讀取 Server 與 HA App 的 `linux/amd64`、`linux/arm64` 映像，四組平台、版本和提交標記均相符。Server 映像索引摘要為 `sha256:c4686fa95d48cf520085fc4ae74d96f5e87e5ca7f600c56b707e11ac354cd348`，App 為 `sha256:20d5b828c8a8451e9e5d38dc577623354fc93e24e5d342f660f6d2914baf09d5`。
- [公開版 systemd 與 Docker 全新安裝](https://github.com/kcayut/webclock/actions/runs/50606544994)及 [Linux 升級、備份、還原與故障復原演練](https://github.com/kcayut/webclock/actions/runs/50605588296)通過。[Docker 1.9.6 升級至 1.9.7](https://github.com/kcayut/webclock/actions/runs/50606527701) 的[首次檢查](https://github.com/kcayut/webclock/actions/runs/50606527701/job/156152983762)回報 `preflight_failed`，日誌不足以判定原因。[僅重跑失敗工作](https://github.com/kcayut/webclock/actions/runs/50606527701/job/156153386578)後，升級、資料保存、離線診斷與重啟檢查均通過。
- 本機通過韌體主機測試、35 項韌體 Python 測試、49 項手機共用邏輯測試，以及 iOS 和 Android 配對協定測試。實機 BLE 編輯、HA 收到響鈴事件及家電聯動仍待驗收。

<a id="release-1-9-6"></a>
## 1.9.6 發行驗證（2026-12-15）

- GitHub 和 Gitea 的 `v1.9.6` 均指向 `0b57f0eda80d24a7ec378e696a8bd69d01d46e08`。[發版 CI](https://github.com/kcayut/webclock/actions/runs/49560390226) 通過 Server、Home Assistant 整合與卡片、Linux 新裝及雙架構容器測試。
- [公開發行包](https://github.com/kcayut/webclock/releases/tag/v1.9.6) 的八份檔案均已匿名下載，與本機建置逐位元組相符。`SHA256SUMS` 的五筆校驗通過。Server、離線時鐘與配對工具壓縮檔分別含 279、18、3 個檔案。Server 包內含兩份[起床聯動藍圖](home-assistant.md#rlcd-起床聯動)。
- 另以該提交的韌體驗證公鑰核對 RLCD 更新清單簽章、1.9.6 版號、4,189,920 位元組長度與通用映像 SHA-256 `93a132d2773529dac8ee51d1808739444504bad62d4600b7188560fce4595d74`。
- 匿名讀取 Server 和 Home Assistant App 的 `linux/amd64` 與 `linux/arm64` 映像資訊，四個映像的版號與提交標記皆相符。Server 索引摘要為 `sha256:c616f3cf16d5c77086ba35bfe6155a2ae5d7200f282f7c3b40df13e118a1e74e`，App 為 `sha256:9850d57ebeb4fdde0beb365e47fcfd4d0211cfed252f7dc150021285cbf95632`。
- [公開安裝與升級測試](https://github.com/kcayut/webclock/actions/runs/49562475309) 通過 systemd 全新安裝與 Docker 從 1.9.4 升級至 1.9.6，並確認重啟後的版號、自用模式與設定。[Linux 升級、備份與復原演練](https://github.com/kcayut/webclock/actions/runs/49560390884) 也已通過。

<a id="release-1-9-4"></a>
## 1.9.4 發行驗證（2026-12-15）

- GitHub 和 Gitea 的 `v1.9.4` 均指向 `26e0accd13639dc1bf398489cf183690f0991606`。[發版 CI](https://github.com/kcayut/webclock/actions/runs/49348617323) 通過 Server、Home Assistant 整合與卡片、Linux 新裝及雙架構容器測試。
- [公開發行包](https://github.com/kcayut/webclock/releases/tag/v1.9.4) 的六個檔案均可匿名下載，與本機從同一提交建置的檔案逐位元組相符。五筆 SHA-256 校驗通過。Server、離線時鐘與配對工具的壓縮檔分別包含 267、18、3 個檔案，逐檔核對內容相符。
- Server 和 Home Assistant App 的 `linux/amd64` 與 `linux/arm64` 映像資訊均可匿名讀取，四個映像的版號與提交標記皆正確。Server 映像索引摘要為 `sha256:71ff78ac1373a991097d3481da4b53a79ff7c10f387de6f11ed0bae96fe32615`，App 為 `sha256:148ec976e1fa222bfcc717342558dfdc3d9e146d478d0429f577fd1fbda8603a`。
- [公開安裝與升級測試](https://github.com/kcayut/webclock/actions/runs/49350443098) 通過 systemd 全新安裝與 Docker 從 1.9.2 升級至 1.9.4，並確認重啟後的版號、自用模式與設定。[Linux 升級、備份與復原演練](https://github.com/kcayut/webclock/actions/runs/49348617494) 也已通過。

<a id="release-1-9-2"></a>
## 1.9.2 發行驗證（2026-12-14）

- GitHub 和 Gitea 的 `v1.9.2` 均指向 `fc5f78229360f9e449e0d726f18bdf56d54ef0e3`。[發版 CI](https://github.com/kcayut/webclock/actions/runs/49134227358) 通過 Server、Home Assistant 整合與卡片、Linux 新裝及雙架構容器測試。
- [公開發行包](https://github.com/kcayut/webclock/releases/tag/v1.9.2) 的六個檔案均可匿名下載，五筆 SHA-256 校驗通過。安裝器、Docker 更新入口、Server 封裝、離線時鐘、配對工具及校驗檔皆與本機從同一提交建立的檔案逐位元組相符。三份封裝各含 262、18、3 個檔案。
- Server 與 Home Assistant App 均可匿名讀取 `linux/amd64` 和 `linux/arm64` 映像資訊。四個映像的版本與提交標記均相符。Server 映像索引摘要為 `sha256:a877682e338f363f871e0225aa97389bea2ddfde7e1f724bfe51bcf719d80810`，App 為 `sha256:5a86f392d1c924a9fef62d3ef77d8dc8b648bbc45d78906916d9b1b0f0d93971`。
- [公開安裝與升級測試](https://github.com/kcayut/webclock/actions/runs/49135183626) 通過 systemd 全新安裝與 Docker 由 1.8.15 升級至 1.9.2，並確認重新啟動後的版號、自用模式及設定。[Linux 升級與復原演練](https://github.com/kcayut/webclock/actions/runs/49134227405) 也已通過。

<a id="release-1-8-4"></a>
## 1.8.4 發行驗證（2026-12-03）

- GitHub 與 Gitea 的 `v1.8.4` 均指向 `4063bc4016ccf92872fd39e0b0708ddb09a92faf`。Server 回歸、Home Assistant 整合與卡片、systemd 新裝，以及兩種架構的 Server 與 Home Assistant App 容器測試均通過。[發版 CI](https://github.com/kcayut/webclock/actions/runs/46948022139)
- 五個正式資產均可匿名下載，四筆 SHA-256 校驗通過。Server 壓縮檔的 226 個檔案與離線時鐘 ZIP 的 18 個檔案皆與發行提交一致。[公開發行包](https://github.com/kcayut/webclock/releases/tag/v1.8.4)
- Server 與 Home Assistant App 映像均可匿名取得 `linux/amd64` 與 `linux/arm64`，兩種架構的版號與修訂標籤符合發行提交。Server 映像索引 digest 為 `sha256:9eb19831ff60ad3810da029c1d36f4dfdd5b0888ccdea07ba1f039abaf9102b8`，App 為 `sha256:c7c2a5af172e98cdda31a786e5e27f537fea50aef7cf2ee614fc97c4e81cdfea`。
- 公開 systemd 新裝與 Docker `1.8.3 → 1.8.4` 升級均通過，涵蓋資料保存、設定寫入及重啟檢查。Docker 第一次執行在更新前回報 `preflight_failed`，日誌不足以判定根因，同一標籤在新 runner 重試通過。[公開安裝與升級驗證](https://github.com/kcayut/webclock/actions/runs/46950173113)
- Linux systemd 升級、備份、還原和失敗回復演練通過。[Linux 升級與復原演練](https://github.com/kcayut/webclock/actions/runs/46948013621)

<a id="release-1-8-3"></a>
## 1.8.3 發行驗證（2026-12-02）

- GitHub 與 Gitea 的 `v1.8.3` 均指向 `c0a97ddb721298e1eefc8f3bbcebbbde1ba5b23b`。Server 回歸、Home Assistant 整合與卡片、systemd 新裝及兩種架構的 Server 和 Home Assistant App 容器測試均通過。[發版 CI](https://github.com/kcayut/webclock/actions/runs/46784471382)
- 五個正式資產均可匿名下載，四筆 SHA-256 校驗通過。Server 壓縮檔的 225 個檔案與離線時鐘 ZIP 的 18 個檔案，均與發行提交所產生的檔案一致。[公開發行包](https://github.com/kcayut/webclock/releases/tag/v1.8.3)
- Server 與 Home Assistant App 映像均可匿名取得 `linux/amd64` 與 `linux/arm64`，兩種架構的版號與修訂標籤均符合發行提交。Server 映像索引 digest 為 `sha256:4b590ed3949f6662df1a92888be3ce90e602fb7e0df9ec6a08bc7e4ac45307fe`，App 為 `sha256:79ef5b516c616b1a959a97c2fb9166e7ce38768e05f813e6eebd144f3f0af86a`。
- 公開 systemd 新裝與 Docker `1.8.1 → 1.8.3` 升級均通過，涵蓋資料保存、設定寫入及重啟檢查。[公開安裝與升級驗證](https://github.com/kcayut/webclock/actions/runs/46785565314)
- Linux systemd 升級、備份、還原和失敗回復演練通過。[Linux 升級與復原演練](https://github.com/kcayut/webclock/actions/runs/46784554334)

<a id="release-1-8-1"></a>
## 1.8.1 發行驗證（2026-12-01）

- GitHub 與 Gitea 的 `v1.8.1` 均指向 `62a64fd4eea5279140b4c84c22b98440ad0ec589`。Server 回歸、Home Assistant 整合、systemd 新裝及兩種架構的 Server 和 Home Assistant App 容器測試均通過。[發版 CI](https://github.com/kcayut/webclock/actions/runs/46667114142)
- 五個正式資產均可匿名下載，四筆 SHA-256 校驗通過。Server 包的 221 個檔案與離線時鐘 ZIP 的 18 個檔案均與發行提交一致。Server 包含 12 個 WAV 及來源聲明。[公開發行包](https://github.com/kcayut/webclock/releases/tag/v1.8.1)
- Server 和 Home Assistant App 映像均可匿名取得 `linux/amd64` 與 `linux/arm64`，兩種架構的 OCI 標籤均與發行提交一致。Server 映像索引的 digest 為 `sha256:13668d08f9e1d3e1bc209457d5dbe5a9c6ef9eba2d4638b99ee603f368b7909a`，App 為 `sha256:793ea371ba2728205f8062698053b5224fa4d3a453d0ffa096901c861e79691b`。
- 公開 systemd 新裝與 Docker `1.8.0 → 1.8.1` 升級均通過，並驗證重啟、設定及資料保存。[公開安裝與升級驗證](https://github.com/kcayut/webclock/actions/runs/46668914548)
- Linux systemd 升級、備份、還原和失敗回復演練通過。[Linux 升級與復原演練](https://github.com/kcayut/webclock/actions/runs/46667113727)

<a id="release-1-8-0"></a>
## 1.8.0 發行驗證（2026-12-01）

- GitHub 與 Gitea 的 `v1.8.0` 都指向 `1ecb93046773f9636cad9f26b6dd7b7dbbe0bd23`。Server 回歸、Home Assistant 整合、systemd 新裝，以及兩種架構的 Server 和 Home Assistant App 容器測試均通過。[發版 CI](https://github.com/kcayut/webclock/actions/runs/46456167938)
- 五個正式資產均可匿名下載，四筆 SHA-256 校驗通過。Server 壓縮檔的 207 個檔案與離線時鐘 ZIP 的 18 個檔案均與發行提交相符。[公開發行包](https://github.com/kcayut/webclock/releases/tag/v1.8.0)
- Server 與 Home Assistant App 映像均可匿名取得 `linux/amd64` 與 `linux/arm64`，映像標籤與發行提交相符。Server 索引 digest 為 `sha256:0ec874115fa5d0dda29409ea9d36fddeb51127e705583eb4ece34f00e6114545`，App 為 `sha256:4506a22abdab1ccf2d6d51f19a3932f2926654ddf5ea2e9ad37a033e40b0f83d`。
- 公開 systemd 新安裝與 Docker `1.7.0 → 1.8.0` 升級均通過，涵蓋服務重啟、設定及資料保存。[公開安裝與升級驗證](https://github.com/kcayut/webclock/actions/runs/46457905226)
- Linux systemd 升級、備份、還原與失敗回復演練通過。[Linux 升級與復原演練](https://github.com/kcayut/webclock/actions/runs/46456168103)

<a id="release-1-7-2"></a>
## 1.7.2 發行驗證（2026-11-24）

- GitHub 與 Gitea 的 `v1.7.2` 都指向 `bcc0782568d16f21895f8e153f49f25aeb4fa05f`。服務整合、systemd 安裝及兩種架構的 Server 和 Home Assistant App 容器測試均通過。[發版 CI](https://github.com/kcayut/webclock/actions/runs/45397441975)
- 五個正式資產均可匿名下載，內容與本機固定提交產物相符。四筆 SHA-256 校驗通過，Server 壓縮檔包含 201 個檔案，離線時鐘 ZIP 包含 18 個檔案。[公開發行包](https://github.com/kcayut/webclock/releases/tag/v1.7.2)
- Server 和 Home Assistant App 的兩個映像索引都可匿名取得，涵蓋 `linux/amd64` 與 `linux/arm64`。Server digest 為 `sha256:3ce9872a95297395ed1b8eeb4c9a6b9051195a82deb4bb442b56eabcf2942293`，App digest 為 `sha256:bd9dbd9c3bc565da33c5fafca4d6e868ac04f2d9b0e024dce503a7a67fcd6e0c`。
- 使用正式安裝器完成 systemd 新安裝，Docker 透過公開更新入口從 1.7.0 升至 1.7.2，保留既有測試資料。兩種安裝均通過重啟後的版本、模式與設定保存檢查。[安裝與升級驗證](https://github.com/kcayut/webclock/actions/runs/45399464129)

<a id="release-1-7-0"></a>
## 1.7.0 發行驗證（2026-11-24）

- GitHub 與 Gitea 的 `v1.7.0` 均指向 `aae0d6d7323049d6a40d2b9e2d57c584fe4a18ed`。標籤測試涵蓋整合、卡片、systemd 安裝與兩種架構的容器。[發版 CI](https://github.com/kcayut/webclock/actions/runs/45229257270)
- 五個發行資產均可匿名下載，四筆 SHA-256 校驗通過。Server 壓縮檔的 199 個檔案及離線 ZIP 的 18 個檔案均與發版候選內容一致。[公開發行包](https://github.com/kcayut/webclock/releases/tag/v1.7.0)
- Server 與 Home Assistant App 映像均可匿名取得 `linux/amd64`、`linux/arm64`。兩者的 manifest digest 分別為 `sha256:97b2ae613d386339562502b45f8e0f86a45ce40b45e7fce1cbdb0e8fe3a946bf` 和 `sha256:34ecc65c10722cd9f612ab819600b24680be7003cc57d636a7975e8a8c59e38d`。
- Linux 升級與還原演練通過。[演練紀錄](https://github.com/kcayut/webclock/actions/runs/45229257268)
- 使用公開安裝器完成 systemd 新安裝，並透過公開更新入口將 Docker 從 1.6.0 升至 1.7.0。兩種安裝均通過重新啟動後的版本、模式與設定保存檢查。[公開安裝與升級驗證](https://github.com/kcayut/webclock/actions/runs/45231377987)

<a id="release-1-6-0"></a>
## 1.6.0 發行驗證（2026-11-23）

- GitHub 與 Gitea 的正式標籤 `v1.6.0` 已各自回讀，均指向提交 `65d9abd9bfa48126994e76fc3b1ef72a5792700d`。標籤發行 CI 全部通過。[GitHub Actions 紀錄](https://github.com/kcayut/webclock/actions/runs/45050399779)
- 五個公開資產均可匿名下載。`SHA256SUMS` 的四筆校驗通過。Server 壓縮檔版號為 `1.6.0`，包含 `webclock_mcp.py`、`control_clock.py` 與 WebClock Skill。離線時鐘 ZIP 完整性檢查通過。[公開 Release](https://github.com/kcayut/webclock/releases/tag/v1.6.0)
- Linux systemd 新安裝與 Docker `1.5.1 → 1.6.0` 升級均通過。Docker 升級保留既有資料，兩種安裝均通過重啟後的版本與設定檢查。[公開安裝與升級驗證](https://github.com/kcayut/webclock/actions/runs/45051495140)
- HA OS 與 EE04 實機尚待驗收。

<a id="release-1-5-0"></a>
## 1.5.0 發行驗證（2026-11-15）

- 發行提交：`ead7d74196eaa6f532151269cda03d91f3c3d503`；GitHub 與 Gitea 的 `v1.5.0` 已獨立回讀，指向同一提交。
- [發行 CI](https://github.com/kcayut/webclock/actions/runs/43638715303) 全部通過：Server／HA 整合與卡片、Linux 新安裝、兩種架構的 Docker 更新與 HA App 啟動，以及正式發布。
- 公開 Release 為 `v1.5.0`、非 draft、非 prerelease，五個資產完整；匿名下載、SHA256、壓縮檔版號與 ZIP 完整性檢查通過。
- 匿名讀取兩個 GHCR manifest 成功，皆包含 `linux/amd64` 與 `linux/arm64`。
- [公開安裝與升級驗證](https://github.com/kcayut/webclock/actions/runs/43639808114) 通過：Linux systemd 新安裝、Docker `1.4.0 → 1.5.0` 升級，含版本、self 模式、資料保存、設定寫入與重啟檢查。
- [Linux 升級／還原演練](https://github.com/kcayut/webclock/actions/runs/43638709388) 通過：設定遷移保留既有值並補齊時鐘樣式預設欄位，冷備份還原、啟動失敗回退與授權撤銷保存均通過。
- iPad mini 1／iOS 9.3.5／9.3.6 的時鐘樣式實機驗收仍未執行，本版不宣稱已完成該項驗收。

公開多架構映像 manifest digest：

| 映像 | Digest |
| --- | --- |
| `ghcr.io/kcayut/webclock:1.5.0` | `sha256:3dfffa8706d8cb51650af88f0dbd281e78c25520f14bd3f46ed4b685de041d49` |
| `ghcr.io/kcayut/webclock-addon:1.5.0` | `sha256:b7a5cc0ebcc19b98b8d6c14590721e4959768e901578cf720b06aea0b2be45c6` |

公開資產的 SHA256：

| 檔案 | SHA256 |
| --- | --- |
| `install.sh` | `6580a8bbb5532e36293c89da31b8d002e86e4555dfeca36acd31f4c13ef3ecab` |
| `portable_docker_update.sh` | `eccf3795620b347cc1fda42c44a753312687ab79d3106e6eedfdf4a57419ec8b` |
| `webclock-1.5.0.tar.gz` | `9bfe8719cde33898ffd67bf525f2ac9f7c27b3bbc1f209817b11a8e12e72bda2` |
| `webclock-clock-1.5.0.zip` | `a723271040f117568cbd7967ac0e0ef51f8335faf0945cbd02a24dc6599ee968` |

<a id="release-1-4-0"></a>
## 1.4.0 發行驗證（2026-11-14）

- 發行提交：`6d4fb82c15230bec1396a7d83b74a86f7208d0bb`；GitHub 與 Gitea 的 `v1.4.0` 已獨立回讀，指向同一提交。
- [發行 CI](https://github.com/kcayut/webclock/actions/runs/43542315973) 全部通過：Server／HA 整合與卡片、Linux 新安裝、兩種架構的 Docker 更新與 HA App 啟動，以及正式發布。
- 公開 Release 為 `v1.4.0`、非 draft、非 prerelease，五個資產完整；匿名下載、SHA256、壓縮檔版號與 ZIP 完整性檢查通過。
- 匿名讀取兩個 GHCR manifest 成功，皆包含 `linux/amd64` 與 `linux/arm64`。
- [公開安裝與升級驗證](https://github.com/kcayut/webclock/actions/runs/43565285128) 通過：Linux systemd 新安裝、Docker `1.3.0 → 1.4.0` 升級，含版本、self 模式、資料保存、設定寫入與重啟檢查。
- [獨立 Linux 升級演練](https://github.com/kcayut/webclock/actions/runs/43542311924) 在此發行提交未通過：儲存設定補入顯示預設值後，演練仍比對未補齊的欄位。此結果與上述新安裝及 Docker 驗證分開記錄。

公開多架構映像 manifest digest：

| 映像 | Digest |
| --- | --- |
| `ghcr.io/kcayut/webclock:1.4.0` | `sha256:f0f1a0bc88bda2daf6768ea855112f479caac57f58f1379e49b40cb629758e68` |
| `ghcr.io/kcayut/webclock-addon:1.4.0` | `sha256:869e6f76183c2599365ea26596be008cd84deb698b28b73c9a4ac2528e6c09dd` |

公開資產的 SHA256：

| 檔案 | SHA256 |
| --- | --- |
| `install.sh` | `57468b429878e60568283739485fef864a9acce574c236e8acdcce13bf603e2e` |
| `portable_docker_update.sh` | `f06affcbff3d8e60c070fd9eaf93a86251ec1cf3e5cf8382941a2e93be835ab2` |
| `webclock-1.4.0.tar.gz` | `8eb7a1e8646004f52a5ed3899c7bf97c38bed7210f5b4fdebf5cce6d25144c3d` |
| `webclock-clock-1.4.0.zip` | `ae88cab04e5ff896be11aef499cdf271762398540e7375188f03c866f2641899` |

## main 的設定遷移驗證

`8b595685e77c9ca91fcbedd10107598d1ddd9891` 已合併 main，**未包含在 v1.4.0 發行資產中**。更新器在啟動前將設定遷移為完整 schema，保留既有值、補齊預設欄位，再以遷移後資料精確比對；已符合 schema 的檔案不重寫。

此提交的本機 Python 回歸 553 項通過，[安裝 CI](https://github.com/kcayut/webclock/actions/runs/43563143471) 與 [Linux 升級／還原演練](https://github.com/kcayut/webclock/actions/runs/43563153048) 均通過。Linux 演練涵蓋設定遷移、其餘資料逐位元組保存、冷備份還原、啟動失敗回退與授權撤銷保存；不代表實機斷電或 HA OS 驗收。

## 歷史發行驗證

各版本的 CI、映像雜湊與本機驗證保存在對應發行紀錄：[v1.3.0](releases/v1.3.0.md#release-1-3-0)、[v1.2.0](releases/v1.2.0.md#release-1-2-0)、[v1.1.0](releases/v1.1.0.md)。

## 發行檔案

| 用途 | 來源 |
| --- | --- |
| 產品版號與發行紀錄 | 根目錄 `VERSION`、`CHANGELOG.md`、`doc/releases/vX.Y.Z.md` |
| 一行安裝入口 | Release 的 `install.sh`，固定同一版號；使用者入口為 `releases/latest/download/install.sh` |
| Docker 升級／worker 維護入口 | `portable_docker_update.sh`，固定同一版號並驗證 Server 壓縮檔；操作與限制見 [更新維護](operations/update-operations.md) |
| Server 原始碼與 Docker 部署檔 | Release 的 `webclock-X.Y.Z.tar.gz`，從已提交的公開檔案打包 |
| 電腦離線時鐘 | Release 的 `webclock-clock-X.Y.Z.zip`，解壓後開啟最外層 `index.html` |
| 裝置配對工具 | Release 的 `webclock-pairing.zip`，內含 `pairing-tool.txt` 操作說明 |
| 下載完整性 | Release 的 `SHA256SUMS`，包含安裝器、獨立 Docker 更新入口與三個壓縮檔 |
| RLCD 通用更新 | `webclock-rlcd.bin` 與簽章清單 `webclock-rlcd-v1.txt` 由相同提交[另行建置與簽章](https://github.com/kcayut/webclock/blob/main/firmware/rlcd-clock/README.md#產生公開更新檔)，以裝置公鑰驗證 |
| 一般 Docker 映像 | 根目錄 `Dockerfile`，發布 `ghcr.io/kcayut/webclock:X.Y.Z` |
| App 商店來源 | 根目錄 `repository.yaml` 與 `homeassistant/addon/config.yaml` |
| App 映像 | 從專案根目錄建置 `homeassistant/addon/Dockerfile`，發布 `ghcr.io/kcayut/webclock-addon:版本` |
| HACS 整合 | 根目錄 `hacs.json`、`custom_components/webclock/`；三種卡片、翻譯、圖示包含其中 |
| 回歸與發行 | `.github/workflows/home-assistant.yml` |

HACS 使用自訂儲存庫，無須等待加入預設清單；已有 HACS 的使用者只需加入來源與下載。沒有 HACS 的使用者仍可手動複製整合。Server 的私人資料不在整合安裝包裡。

## 版本來源與規則

根目錄 **`VERSION` 是產品版號來源**。Server 的 `webclock.__version__` 與 `/api/health.version` 讀取它；Docker 預設版本、HA App `config.yaml`、整合 `manifest.json`、`const.py` 與卡片 `www/webclock-cards.js` 的 `VERSION` 必須一致。`python tools/build_release.py --check --tag vX.Y.Z` 與 CI 會拒絕不一致的版號，發行包只讀取 Git 已提交內容，不會帶入本機 `.env`、TLS 私鑰或使用者資料。

採用 `X.Y.Z`：不相容變更增加 `X`，相容功能增加 `Y`，相容修正增加 `Z`；Git tag 使用 `vX.Y.Z`。產品版號與 `auth_schema`、裝置 schema、備份格式等相容性欄位分開管理。

正式安裝入口只選正式 Release。Linux 安裝將 `webclock.releaseChannel=stable` 寫入該 checkout 的 Git 設定，之後安全更新器依最新正式版 tag 更新；Docker 在 `.env` 固定 `WEBCLOCK_VERSION`，依[更新流程](installation.md#update)主動更新；HACS 依 Release 取得整合，HA App 依來源中的版本取得對應映像。

## 發布順序

1. 更新 `VERSION`、上述各處版本、根目錄及 App changelog，新增 `doc/releases/vX.Y.Z.md` 發行說明。執行版本檢查與相關本機測試，再提交並推送。
2. 在同一個已驗證提交建立並推送 `vX.Y.Z` tag，觸發 **Installation tests and release**；不要先建立公開 Release。一般分支 push／PR 只驗證，正式 tag 才能進入發布。
3. CI 先執行 Linux 新安裝、Server 回歸、真實 HA 2026.9.4／Python 3.14 整合與卡片測試；再驗證普通 Docker 與 HA App 的 `linux/amd64`、`linux/arm64` 映像，包含啟動、健康檢查及適用的入口隔離／資料保存。
4. 通過後發布 `webclock` 與 `webclock-addon` 固定版號映像，再以**未登入 GHCR** 的環境檢查兩個映像的 manifest 與架構。第一次建立 package 時，如預設為 Private，維護者須在 GitHub Packages 將兩者設成 **Public**，再重跑失敗工作；匿名檢查不通過時不得公開 Release。
5. 最後才建立公開 GitHub Release，附上同一提交產生的安裝器、獨立 Docker 更新入口、Server 壓縮檔、離線時鐘 ZIP、配對工具 ZIP 與 `SHA256SUMS`，並設為最新正式版。回讀 Release 版號、資產與匿名下載結果，執行 `release-smoke` 並指定舊 `from_version` 驗證 Docker 跨版本更新，再更新本頁的公開驗證狀態。
6. 在 HA OS 加入來源並安裝；在 HACS 加入來源、下載、重啟 HA，再用 App 日誌的整合網址＋六碼加入並新增三張卡片。核對網址的主機名稱與 App「資訊」相同、可由 HA 內部 DNS 解析；不要以普通 Docker 的容器名代替 Supervisor 主機名稱驗收。記錄 HA／Supervisor 版本、架構、映像 digest 與結果。

workflow 使用標準公開 GitHub runner；沒有使用付費大型 runner 或保留 build cache／artifact。映像發布僅限原始 `kcayut/webclock` repository，PR 與 fork 不取得發布權限。

## 升級與復原驗收

- 安裝後重啟 App／HA 主機，確認 `/data`、群組與 HA 裝置身份仍在；原卡片不需重建。
- 商店 App 更新前做 HA 備份，更新後檢查整合、時間、行事曆、鬧鐘；在測試機驗證冷備份還原及回到前一版本。
- HACS 更新整合後重啟 HA、重新載入瀏覽器，確認卡片資源一起更新。
- 重新設定 Server 位址時，驗證失敗保留原設定、成功保留 HA 實體／卡片、舊裝置退出與離線清理提示；新的程式寫入憑證須另行設定。
- 完整搬家驗收：分別匯出加密及未加密 `.webclock` → 新 App 選檔自動辨識，加密檔才須輸入密碼 → 預覽 → 停止來源並確認還原 → 原 managed 帳密登入。核對所有帳號、iCal（含 `ICAL_URL`）、顯示設定、提醒、鬧鐘、原生事件、群組、裝置與程式授權，確認未加密提示清楚且管理員驗證仍保留。
- 分別驗證全新目標保留裝置／程式憑證、已有資料目標撤銷兩者、所有 session／舊邀請失效；HA 登入不能越過 managed 帳號登入，managed 管理員可在 `/mode` 管理成員，但模式切換停用，App options 不變。
- 驗證密碼錯誤、檔案損壞、預覽後資料異動均不覆寫；中斷後重啟先處理 `.portable-restore-pending/`，保留私人的最近一次還原前副本。HA OS 實際斷電／冷備份與瀏覽器 Cookie 接續須另行實測。
- 本機 App 與商店 App 有不同的安裝身份與資料目錄，可用[完整備份流程](guides/guide.md#完整備份與搬家)搬家；確認新 App 正常後才退役舊 App。只更新既有 Local App 者繼續用[本機更新流程](installation.md#update)，不要移除後重裝來更新。

官方依據：[App 發布](https://developers.home-assistant.io/docs/apps/publishing/)、[App 儲存庫](https://developers.home-assistant.io/docs/apps/repository/)、[HACS 整合結構](https://www.hacs.xyz/docs/publish/integration/)、[HACS manifest 與版本](https://www.hacs.xyz/docs/publish/start/)。
