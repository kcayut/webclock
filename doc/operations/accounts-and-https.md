# HTTPS、帳號與模式管理

[安裝指南](../installation.md) · [使用指南](../guides/guide.md)

新安裝需要管理員登入時，使用下方 managed 安裝指令；既有安裝依對應章節設定。

<a id="security-settings"></a>
## 安全設定

Linux／systemd 安裝可在管理頁的「帳號與安全 → 安全設定」查看 HTTP 與 HTTPS 網址、憑證期限及配對裝置的 HTTPS 回報狀態。已有可信任的 HTTPS 管理入口時，可由該頁選擇「僅 HTTPS」、「僅 HTTP」或「HTTP 與 HTTPS」。HTTP 僅應開放給可信任的內網，請同時確認防火牆及反向代理的存取範圍。

「安全總覽」分頁顯示瀏覽器連線、HTTP 管理存取、憑證效期和裝置回報。若目前透過 HTTP 開啟管理頁，且伺服器已有 HTTPS 管理入口，頁面會提供前往 HTTPS 的按鈕。

「有效邀請一覽」分頁可依群組查看剩餘名額和到期時間，也可取消邀請。「最近安全操作」分頁列出最新 25 筆可見事件，可按連線與憑證、邀請與配對或授權篩選。頁首的「重新整理」會更新資訊。

關閉 HTTPS 前，頁面會提示曾使用 HTTPS 或尚無連線紀錄的裝置。套用後，主機會驗證新入口，並保留兩分鐘供確認。驗證失敗或逾時會回復上一組設定。切成僅 HTTP 時，請在安裝目錄以 WebClock 服務帳號確認；從僅 HTTP 恢復雙開也由同一帳號操作：

```bash
./venv/bin/python -m scripts.security_settings confirm
./venv/bin/python -m scripts.security_settings apply --mode dual --confirm-http
```

恢復雙開後，請在 HTTPS 管理頁確認，或再次在主機執行 `confirm`。切換模式保留 HTTPS 網址、憑證與裝置配對資料；HTTPS 恢復後，原裝置可用舊配對重新連線。首次從 HTTP 啟用區網 HTTPS 時，可在 `apply` 加上 `--local-https 192.168.1.20` 自動建立憑證。

憑證區可沿用原憑證、建立區網憑證，或匯入 PEM 憑證及私鑰。瀏覽器若對區網憑證提出警告，請從主機以可信管道取得公開 CA，再依自己的信任政策安裝。更新憑證前若變更了 CA 或主機名稱，部分裝置需要重新建立信任。備份主機時請另外安全保存 `tls/` 與 `.env`。

<a id="https"></a>
## managed 的 HTTPS／內網 HTTP 設定

自行架設的 managed **預設要求 HTTPS**。沒有憑證時，安裝器會詢問是否需要 TLS；選擇 `n` 後，還須輸入 `HTTP` 再次確認，才會在 `.env` 儲存 `WEBCLOCK_ALLOW_HTTP=1`。直接 Enter、取消或無法讀取回答都不會啟用 HTTP。HTTP 仍須登入、裝置加入與個別程式授權，但密碼、憑證和私人資料沒有傳輸加密，只適用於可信任內網。

**HA App 可以在沒有 TLS 的內網 HA 使用**：它使用經驗證的 Ingress 管理入口與獨立裝置通道，不需要這個額外選項，也不會因它而放寬入口驗證。

新安裝可把已有的憑證一起交給安裝器，或讓 WebClock [自動建立區網憑證](../installation.md#local-https)。憑證缺少配對、過期或不受信任時會停止，不會自動退回 HTTP。

先讓 `clock.example` 指向主機，換成實際名稱，準備名稱相符且所有顯示裝置信任的憑證與私鑰：

```bash
curl -fsSL https://github.com/kcayut/webclock/releases/latest/download/install.sh -o /tmp/webclock-install.sh && bash /tmp/webclock-install.sh --managed --tls-cert /absolute/path/fullchain.pem --tls-key /absolute/path/privkey.pem --tls-host clock.example
```

Docker 使用相同命令加 `--docker`。若憑證由私人 CA 簽發，再加 `--tls-ca /absolute/path/ca.pem`，並在每台顯示裝置信任該 CA；安裝器與健康檢查不會略過憑證驗證。密碼會在終端機互動輸入。完成後使用安裝器顯示的 HTTPS 網址，不要改用 IP 造成憑證名稱不符。

已有安裝要自行設定或更新 TLS 時：

**Bare metal：**在安裝目錄的 `.env` 指定服務帳號可讀取的絕對路徑：

```dotenv
WEBCLOCK_TLS_CERT=/absolute/path/fullchain.pem
WEBCLOCK_TLS_KEY=/absolute/path/privkey.pem
```

```bash
sudo systemctl restart webclock
```

使用憑證對應的名稱開啟 `https://主機名稱:5000/admin`。兩個欄位必須同時設定；檔案無效或不完整時啟動失敗，不會自動退回 HTTP。

**Docker：**把憑證及私鑰放在安裝目錄的 `tls/fullchain.pem`、`tls/privkey.pem`，在 `.env` 設定：

```dotenv
WEBCLOCK_HTTP_PORT=443
WEBCLOCK_TLS_CERT=/app/tls/fullchain.pem
WEBCLOCK_TLS_KEY=/app/tls/privkey.pem
```

```bash
docker compose up -d --force-recreate
```

開啟 `https://主機名稱/admin`。`tls/` 唯讀掛載至容器，已排除 Git 與映像建置；請另行安全保存憑證，主機完整資料備份不包含這個目錄。憑證更新後重啟服務／容器。

若前方已有反向代理，可轉送至上述 HTTPS 入口，並保留原本的 Host。WebClock 不會因任意 `X-Forwarded-Proto` 標頭就信任請求是 HTTPS。只在代理端終止 TLS、後端仍用 HTTP 時，預設仍會拒絕；本節的 HTTP 選項會允許所有能連到後端的 HTTP 請求，並非「信任代理」設定。

### 既有安裝選擇 HTTP

先更新至含此選項的版本、停止服務並備份 `.env` 與資料。不要重新執行全新安裝。尚未配置 TLS 時，可在安裝目錄執行互動確認：

```bash
./venv/bin/python scripts/install_check.py transport
```

Docker 沒有主機 Python 時：

```bash
docker compose run --rm --no-deps -v "$PWD:/install" -w /install webclock python scripts/install_check.py transport --kind docker
```

選擇 `n`，再輸入 `HTTP` 才會保存。已有 TLS 時仍會驗證憑證；若確定改用 HTTP，先從 `.env` 移除 `WEBCLOCK_TLS_CERT`、`WEBCLOCK_TLS_KEY`，再執行確認。手動或非互動部署可自行明確設定 `WEBCLOCK_ALLOW_HTTP=1`，代表接受相同的明文傳輸風險。

完成後重新啟動服務；Docker 使用 `docker compose up -d --force-recreate` 重新載入環境。未啟用 TLS 時以 `http://主機:連接埠/admin` 登入，帳號與資料不變。曾用 HTTPS 的瀏覽器可能保有 Secure Cookie，切換前請登出，必要時清除該網站 Cookie 後重新登入／加入裝置。一般內網 HTTP 網址也無法提供瀏覽器要求安全連線的離線快取功能（localhost 等瀏覽器允許的例外除外）。

要恢復強制 HTTPS，配置有效憑證並將 `WEBCLOCK_ALLOW_HTTP=0`，再重新啟動／建立容器。上述 `transport` 命令在驗證有效 TLS 後，也會將 HTTP 選項關閉；驗證失敗則保留原設定。這個選擇屬於主機 `.env` 設定，不會隨網頁完整備份匯入而自動改變目的主機。

<a id="enable-local-https"></a>
### 既有 HTTP 安裝啟用區網 HTTPS

使用已更新的 Server。先備份 `.env`，在安裝目錄以原安裝帳號執行以下指令，將範例 IP 換成 Server 的固定位址。指令沿用現有模式、帳號和資料，已有其他 TLS 設定時會停下。

```bash
./venv/bin/python scripts/install_check.py local-https --tls-host 192.168.1.20
sudo systemctl restart webclock
```

Docker 請改用以下指令。

```bash
docker compose run --rm --no-deps --user "$(id -u):$(id -g)" -v "$PWD:/install" -w /install webclock python scripts/install_check.py local-https --kind docker --tls-host 192.168.1.20
docker compose up -d --force-recreate webclock
```

原本用 HTTP 同步的用戶端需要改用新的 HTTPS 位址重新連結。App 掃描 `tls/local/pairing.html`，USB 使用同目錄的 `pairing.json`。原先組態若需復原，可還原備份的 `.env` 再重新啟動 Server。

<a id="desktop-pairing-https"></a>
### 保留 HTTP 管理頁，用手機或桌面工具配對

Linux／systemd 安裝可保留原本的 HTTP 位址，並另外使用預設 8443 埠，提供桌面工具、手機 App 與桌鐘的加密連線。WebClock 自動產生這個入口的憑證。此設定沿用目前的 self／managed 模式和 HTTP 存取政策。隨附的 Docker Compose 設定沒有對外映射這個額外埠。

全新安裝時，在專案原始碼根目錄執行以下指令。將範例 IP 改成 Server 固定的私人 IPv4，或填入電腦和桌鐘都可解析的 `.local` 名稱。正式發行版包含此功能後，下載安裝指令也可加上相同參數。

```bash
bash setup.sh --pairing-https 192.168.1.20
```

既有 Linux 安裝先更新到支援此工具的版本。在 Server 安裝目錄，以原安裝帳號執行以下指令。

```bash
./venv/bin/python scripts/install_check.py pairing-https --tls-host 192.168.1.20
sudo systemctl restart webclock
```

如果 8443 已在使用，第一次啟用時可在第一行加上 `--pairing-port 9443`。重新啟動後可用 `curl --cacert tls/pairing/ca.pem https://192.168.1.20:8443/api/health` 檢查配對入口，請換成實際位址和連接埠。備份主機時，請妥善保存 `tls/pairing/`，其中包含主機私鑰。給桌面工具的公開配對資料只有 `tls/pairing/pairing.json`。

要用 iOS 或 Android 配對，請從安裝主機開啟 `tls/pairing/pairing.html`，在 App 的「設定」選「掃描伺服器 QR Code」。較早只建立 USB 配對檔的安裝，可用原本的位址和連接埠重新執行 `pairing-https` 以產生 QR 頁面，既有憑證與桌鐘配對仍可沿用。完整步驟見[用手機配對桌鐘](../../mobile/README.md#用手機配對桌鐘)。

1. 在管理頁的「裝置管理 → 新增裝置」或登入畫面按「下載配對工具」。在新分頁確認網址開頭是 `https://github.com/kcayut/webclock/releases/`，再下載並解壓縮 `webclock-pairing.zip`。官方發行頁也提供 `SHA256SUMS` 可核對下載內容。
2. 在有 Python 3.10 以上、Tk 與 PySerial 的電腦開啟 `WebClock-Pairing.pyw`。Windows 的 Python Launcher 可直接開啟，macOS 可使用 Python Launcher。從 Server 主機本機或已驗證的管理連線取得 `tls/pairing/pairing.json`，在工具中選取它。
3. 在管理頁的「新增裝置」產生配對碼。讓桌鐘連上家用 Wi-Fi，用 USB 資料線接到電腦，並在桌鐘開啟「USB 配對」。把配對碼輸入工具，在桌鐘核對網址後確認。

工具和桌鐘的連線會驗證專用憑證。原本的 HTTP 管理頁仍是明文連線，尤其在輸入 managed 帳密時要留意使用的入口。

<a id="local-https-usb"></a>
### 沒有 App 時用 USB 配對

先讓桌鐘連上家用 Wi-Fi。用 USB-C 資料線把桌鐘接到電腦，在 RLCD 上開啟「裝置設定 → 連線與配對 → 伺服器設定 → 伺服器配對 → USB 配對」。若 USB 接在另一台電腦，透過已驗證的管理連線，從安裝目錄複製 `firmware/setup/pair.py` 和 `tls/local/pairing.json`。

在接 USB 的電腦用 Python 3.10 以上執行。以下以檔案仍在安裝目錄為例。若已將檔案複製到其他位置，請換成實際路徑。

```bash
python3 -m venv .venv-pair
.venv-pair/bin/python -m pip install 'pyserial>=3.5,<4'
.venv-pair/bin/python firmware/setup/pair.py --local-profile tls/local/pairing.json
```

選擇序列埠並輸入「新增裝置」產生的配對碼。核對伺服器網址後，在 RLCD 短按右鍵，或在 EE04 按中鍵確認。終端機顯示「桌鐘已完成配對」後即可拔線。

<a id="enable-managed"></a>
## 既有 self 安裝啟用 managed

不要重新執行全新安裝指令。先配置上述 HTTPS 或完成內網 HTTP 確認、停止所有寫入者，並依[完整備份流程](../guides/guide.md#主機端完整資料備份與還原)保存現有資料。已有獨立配對的時鐘保留原授權。只使用自報 ID 或共用金鑰的舊顯示裝置，需以新六碼加入。若想逐一選擇裝置，請使用[網頁首次設定](#web-setup)。以下主機指令會直接套用預設選擇，保留可用的配對，暫停屬於自用模式的手機與程式金鑰，並讓舊邀請失效。

**Bare metal：**在實際安裝目錄執行。下例採預設資料目錄；自訂路徑時改成服務實際使用的 state 位置。

```bash
sudo systemctl stop webclock
# 在此完成主機備份，再進行下一步。
service_user="$(systemctl show webclock --property=User --value)"
sudo -u "${service_user:-root}" ./venv/bin/python scripts/manage_auth.py --state-dir "$PWD/webclock_state" setup --username admin --enable-managed && sudo systemctl start webclock
```

**Docker：**在實際安裝目錄執行，維持現有掛載：

```bash
docker compose stop
# 在此完成主機端資料備份，再進行下一步。
docker compose run --rm --no-deps webclock python scripts/manage_auth.py --state-dir /app/webclock_state setup --username admin --enable-managed && docker compose up -d
```

初始化失敗時保持停止，先排除問題。首次登入後，可在「裝置管理 → 新增裝置」產生配對碼，再到時鐘首頁選「裝置配對」。完整操作見[群組設定與裝置加入](../guides/guide.md#群組設定與裝置加入)。

<a id="web-setup"></a>
## 用一次性設定碼建立第一位管理員

要在網頁輸入第一位管理員的帳密，可先在主機發出設定碼。已有管理員時不能再發碼或重新綁定；改用[密碼復原](#account-recovery)。先完成 HTTPS 或內網 HTTP 確認、停止寫入並建立完整備份，再選擇下列指令。

以下指令使用預設資料目錄。自訂安裝須將 `--state-dir` 換成服務實際使用的路徑；Docker 填容器內的掛載路徑。發碼失敗時保持服務停止，排除問題後再重試。

**Bare metal，於安裝目錄執行：**

```bash
sudo systemctl stop webclock
service_user="$(systemctl show webclock --property=User --value)"
sudo -u "${service_user:-root}" ./venv/bin/python scripts/manage_auth.py --state-dir "$PWD/webclock_state" setup-code && sudo systemctl start webclock
```

**Docker，使用現有掛載：**

```bash
docker compose stop
docker compose run --rm --no-deps webclock python scripts/manage_auth.py --state-dir /app/webclock_state setup-code && docker compose up -d
```

開啟 `https://主機名稱/setup`，貼上終端機顯示的設定碼，輸入帳號與至少 12 字元的密碼。如果已有裝置或程式連線，網頁會先讓你預覽並逐一確認授權。成功後進入 managed，再到 `/login` 登入。設定碼預設 10 分鐘到期、只可使用一次；主機可加 `--expires-in 300` 改為 5 分鐘，有效範圍為 1 至 3600 秒。重新發碼會使前一個碼失效；碼不由匿名 API 發放，請勿貼到公開訊息或日誌。

<a id="mode-switch"></a>
## 雙向切換與主要使用者

**只想換人操作**，請在帳密模式的「我的帳號」按「切換帳號」，再登入另一個帳號。伺服器模式、其他人的登入和裝置配對都會保留。按「修改密碼」可更新自己的密碼，這個帳號的其他登入也會登出。

| 使用方式 | 可以管理的資料 | 其他權限 |
|---|---|---|
| 帳密模式的一般成員 | 自己的設定、行事曆、備忘、鬧鐘、群組、裝置和程式授權 | 可修改個人密碼及切換帳號 |
| 帳密模式的管理員 | 同樣使用自己的資料空間 | 可管理成員、盤點跨帳號的授權、切換模式、執行系統維護，並在備忘選用「所有畫面」 |
| 自用模式 | 只開放主要使用者的資料空間，其餘帳號休眠 | 能開啟管理入口的人都能修改共用資料及發布「所有畫面」備忘。請限可信任網路使用 |

**要變更整台 Server 的使用方式**，開啟「帳號與安全 → 模式與帳號」(`/mode`)。請使用 HTTPS 或主機明確允許的可信任內網 HTTP。首次啟用帳密請先[建立管理員](#web-setup)。Home Assistant App 的管理入口由 HA 保護，App 不提供模式切換。

1. 從帳密切到自用時，先選要共用的主要使用者，輸入目前管理員的密碼。可選一般成員，原有角色不變。從自用切回帳密時，輸入既有管理員帳密。
2. 按「預覽影響範圍」。核對各帳號的資料筆數、會休眠或恢復的帳號、「所有畫面」備忘和未配對時鐘的可見範圍。預覽包含已啟用且還沒到顯示時間的備忘，會隱藏內容、金鑰與私人網址。
3. 在「逐一檢視與調整」按使用者、裝置名稱、類型、群組或回報狀態篩選。可單獨選擇或勾選符合條件的連線批次調整。展開每一列可分別查看伺服器指派與裝置實際回報的筆數，未回報的項目維持未知。
4. 轉為自用時，確認開放共用的範圍，按「建立備份並切換」。若選擇清除副本或撤銷，系統會再次列出受影響的連線。資料或授權在預覽後改變時須重新預覽。驗證或備份失敗會維持原模式。
5. 切換後管理頁會登出，舊配對碼與未完成的加入嘗試失效。已配對的裝置仍屬原帳號。自用期間的修改留在所選帳號，切回帳密後每人繼續使用原本的資料。

### 連線處理方式

| 選項 | 切換後的行為 |
|---|---|
| 正常同步 | 新模式允許這個帳號與連線時可選。現有裝置繼續依原群組和指派同步。 |
| 保留並暫停 | 停止新增、讀取和同步私人資料。勾選要繼續顯示的已下載副本，取消勾選的類別會從裝置移除。原帳號與伺服器資料會保留。 |
| 撤銷 | 伺服器立即拒絕私人存取。連線裝置收到指令後清除該授權的副本與待送操作。日後需重新配對或核發新憑證。 |

- **裝置離線也能切換**。已送出清除要求時，清單會顯示「待裝置確認」。支援的裝置重新連線並回報清除結果後，才會顯示「已回報清除」。舊版、失聯或已移除的裝置可能無法確認。若曾交給他人使用，請另外確認裝置端的資料清理。
- **暫停後的恢復**。只因帳號或模式不符而暫停的連線，條件恢復後可依建議恢復。手動暫停的連線會繼續暫停。選「管理目前的授權」→「檢視授權與進度」，可在原模式調整，按「備份並套用變更」即可。切回原模式不會補響錯過的鬧鐘。
- **手機與程式金鑰**繫結核發當時的帳號和模式。切換時保留原金鑰、範圍和到期日。切回後未到期、未撤銷且符合授權者可沿用。第三方程式儲存的副本需由程式自行管理。共用舊版連線只有觀察紀錄，要逐台控管請先個別配對。
- **所有畫面**沿用「行事曆與備忘」裡的顯示對象，任何能開啟這台 Server 時鐘頁面的人都能看到，包含未配對時鐘。暫停的時鐘可另選是否繼續接收這些即時備忘。原本的私人備忘不會自動改成公開。
- **一般斷線**仍走原有授權期限。只有裝置收到明確的保留決定，才能在暫停時顯示已核准副本。時鐘本身的本機備忘及手機本機鬧鐘保留。使用前請更新[網頁時鐘](../guides/display-devices.md#clock-url)、[手機 App](../../mobile/README.md#響鈴與同步)、[桌鐘韌體](../../firmware/README.md#伺服器暫停同步時的桌鐘內容)或 [HA 整合](../home-assistant.md#卡片與同步)。

帳密模式的管理員可建立、停用、啟用或封存成員，變更角色或重設密碼時須再次驗證。復原管理員不可停用、移除或降級，主要使用者不可停用或移除，原資料擁有者不可移除。封存帳號會撤銷存取並保存復原資料。切換使用模式時無須刪除帳號。

<a id="owner-data"></a>
## 多帳號資料與完整還原

舊資料保持原位置；`auth.json` 的 `data_owner_id` 固定指出原資料擁有者，`owner_id` 指出 self 目前選定的主要使用者。新增帳號的設定、提醒、來源、排程、事件及程式請求收據存在 `webclock_state/owners/<owner_id>/`。群組／裝置授權與程式憑證仍在狀態根目錄，依 owner 檢查權限。更改模式只切換使用的空間；完整備份包含主要、休眠及封存帳號，網頁的 version 1 部分匯出／匯入僅處理目前空間的設定和提醒，不能換帳號或切模式。匯出檔包含 `owner_id`，匯入不同帳號的檔案會被拒絕；未含歸屬欄位的 version 1 檔案仍只寫入目前授權空間。

模式切換和「管理目前的授權」每次套用前都會建立完整備份，可在最近的操作紀錄查詢備份 ID。完整歷史還原會重設登入與裝置、手機及程式憑證，需重新授權。若只要恢復同步，請先使用「管理目前的授權」。

預設模式備份位於狀態目錄**旁邊**的 `.webclock-mode-backups-<狀態目錄名稱>/<備份ID>/`。例如預設安裝是專案內的 `.webclock-mode-backups-webclock_state/`；目錄權限為 `700`，manifest 為 `600`。備份未加密，內含私人網址與帳號資料，請限制存取並定期另存至安全位置。

可用 `WEBCLOCK_MODE_BACKUP_DIR=/獨立/私人/備份目錄` 指定模式備份父目錄；服務帳號必須能建立與寫入該處；已存在的父目錄須為 `700`，伺服器不會改動其他既有目錄權限。它不能在任何資料根目錄內，也不能包含資料根目錄。Docker 必須把該路徑另行掛載至持久儲存，容器內的路徑與主機路徑要分別核對。Home Assistant App 可匯入 `.webclock` 完整備份並保留 managed 帳號，但仍不提供模式切換；HA 冷備份用於整個 App 復原。勿直接改 App 的模式或把主機目錄備份放進資料目錄造成遞迴。

需要回復模式切換前的完整狀態時，在安裝目錄先停止全部寫入者，再還原選定副本。以下為預設 bare metal 路徑，`<備份ID>` 換成實際目錄名稱，還原前副本必須是全新路徑：

```bash
sudo systemctl stop webclock
mkdir -p -m 700 "$HOME/private-webclock-backups"
sudo ./venv/bin/python scripts/backup_clock.py verify "$PWD/.webclock-mode-backups-webclock_state/<備份ID>"
sudo ./venv/bin/python scripts/backup_clock.py restore "$PWD/.webclock-mode-backups-webclock_state/<備份ID>" --project "$PWD" --stopped --yes --rollback-dir "$HOME/private-webclock-backups/before-mode-restore-001"
```

自訂資料位置須另外傳 `--state-dir`／`--notes-file`，保持原包含關係；Docker 先停容器，使用已安裝相依套件的主機 Python 與主機掛載路徑執行。完整步驟見[主機備份與還原](../guides/guide.md#主機端完整資料備份與還原)。

還原保留帳密、角色與內容，但會使歷史登入 session、程式 token、裝置憑證、加入碼及首次設定碼失效；顯示裝置須重新授權。已有帳號的 self 仍是受保護安裝，不能被沒有帳號的舊備份覆蓋；不支援多帳號的舊程式也不能啟動這份資料。成功後檢查路徑、擁有者與資料，再手動啟動服務。失敗或中斷時保持停止，保留還原前副本與 `.webclock-restore-*`；實際斷電恢復仍須在部署環境驗收。

<a id="account-recovery"></a>
## 管理員密碼復原

停止全部寫入者後，用服務帳號執行主機復原；預設復原原管理員，可加 `--username 帳號` 選擇另一位現有 admin。以下使用預設資料目錄，自訂安裝須將 `--state-dir` 換成服務實際使用的路徑；復原失敗時保持停止，排除問題後再重試：

```bash
sudo systemctl stop webclock
service_user="$(systemctl show webclock --property=User --value)"
sudo -u "${service_user:-root}" ./venv/bin/python scripts/manage_auth.py --state-dir "$PWD/webclock_state" reset-password && sudo systemctl start webclock
```

Docker 改以停止後的 `docker compose run --rm --no-deps webclock python scripts/manage_auth.py --state-dir /app/webclock_state reset-password && docker compose up -d` 執行；自訂掛載須換成實際容器內路徑。密碼互動輸入，不放在命令列。復原保留帳號身分、目前模式與主要使用者，並使舊登入 session 失效；獨立程式憑證須在「程式存取」另外撤銷，不會重建替代帳號。
