<img src="static/brand/logo.svg" width="64" height="64" alt="WebClock logo">

# WebClock

[繁體中文](README.md) · [English](README_en.md) · **日本語**

[ドキュメント一覧](doc/README.md) · [ディレクトリ構成と保守](doc/development/repository-layout.md)（繁体字中国語）

**[GitHub の公開時計を開く](https://kcayut.github.io/webclock/)** · [ダウンロードとオフライン利用](doc/installation.md#no-server)（繁体字中国語）

使わなくなった iPad やタブレットを、大きくて見やすい時計にしてみませんか。まずは[公開時計](https://kcayut.github.io/webclock/)を開くだけでお試しいただけます。ご自宅でサーバーを動かすと、カレンダー、リマインダー、アラーム、ナイトモード、バックアップも使えます。

> [!IMPORTANT]
> ブラウザーでアラームを使うときは、画面を点灯したまま時計のページを前面に表示してください。iOS では、画面をロックしたり別のアプリに切り替えたりすると、音声やタイマーが止まることがあります。

## お好きな使い方をお選びください

- **すぐに使いたい方**　[公開時計](https://kcayut.github.io/webclock/)を開いてみてください。アカウントもサーバーも不要です。端末の時刻とタイムゾーンで表示されます。
- **オフラインで使いたい方**　パソコンで [ZIP をダウンロードして展開](doc/installation.md#offline-download)し、一番上の階層にある `index.html` をブラウザーで開いてください。サーバーのインストールは不要です。タブレットをお使いの方は、[オフラインキャッシュと iOS 9 の制限](doc/installation.md#offline-cache)もご覧ください（繁体字中国語）。
- **ご自分で管理したい方**　パソコン、NAS、Raspberry Pi などにセルフホスト版をインストールできます。表示やカレンダー、リマインダーは `/admin` で、アラームや端末の状態は `/schedules` で管理できます。

セルフホスト版は繁体字中国語、英語、日本語に対応しています。Google や Apple iCloud などの ICS カレンダーを表示したり、端末をグループごとに管理したりできます。アカウントや設定を移すときには、完全バックアップ（`.webclock`）をご利用ください。詳しくは[日本語ガイド](doc/guides/guide_jp.md)をご覧ください。

## インストール方法

| 方法 | 対象環境 |
| --- | --- |
| **Bare metal** | Raspberry Pi OS、Debian、Ubuntu。systemd による自動起動 |
| **Docker** | Docker Compose が使えるパソコン、NAS、Linux |
| **Home Assistant** | HA OS に App リポジトリを追加してインストール。統合と同梱カードは HACS で導入 |

**Linux や Raspberry Pi をお使いの方は、次の 1 行を実行してください。**

```bash
curl -fsSL https://github.com/kcayut/webclock/releases/latest/download/install.sh -o /tmp/webclock-install.sh && bash /tmp/webclock-install.sh
```

**Docker をお使いの方はこちらを実行してください。**

```bash
curl -fsSL https://github.com/kcayut/webclock/releases/latest/download/install.sh -o /tmp/webclock-install.sh && bash /tmp/webclock-install.sh --docker
```

インストーラーが [GitHub の最新の正式版](https://github.com/kcayut/webclock/releases/latest)を取得します。起動を確認すると、時計と管理画面の URL が表示されます。Docker では同じバージョンのビルド済みイメージを使用します。

**[HA App をインストール](doc/installation.md#home-assistant)** · **[HA 統合とカードをインストール](doc/home-assistant.md#安裝整合)**

Linux と Docker では、初期設定の `self` モードならログインせずに管理できます。信頼できる LAN 内でお使いください。管理者のログインを必須にするには [`managed` モード](doc/installation.md#https)をお選びください。通常は HTTPS を使います。信頼できる LAN 内では、2 段階の確認を経て HTTP も選べます。

Home Assistant App は Home Assistant へのログインで保護されます。`managed` モードのバックアップを復元した場合は、元の WebClock アカウントでもログインしてください。

- [インストールガイド](doc/installation.md)で、事前の準備や初期設定、困ったときの対処法をご確認いただけます。
- [端末の表示設定](doc/guides/display-devices.md)では、ホーム画面への追加、全画面表示、スリープ防止の手順をご紹介します。初代 iPad mini と iOS 9 の手順もあります。
- [日本語ガイド](doc/guides/guide_jp.md)では、カレンダーやアラーム、グループ、バックアップの使い方をご案内します。
- [RLCD の音声操作](doc/guides/guide_jp.md#rlcd-voice)では、ページの開き方やタイマーの始め方を、話しかけ方の例と一緒にご紹介します。
- [更新と復元](doc/operations/update-operations.md) · [HTTPS とアカウント管理](doc/operations/accounts-and-https.md)。
- [端末 API](doc/api/server-api_jp.md) · [EE04 電子ペーパー時計ファームウェア](firmware/ee04-clock/README.md) · [RLCD 反射型液晶時計ファームウェア](firmware/rlcd-clock/README.md) · [リリースと実機検証](doc/ha-release.md)。

インストール、保守、ハードウェアに関する資料は繁体字中国語でご用意しています。

## 開発支援

WebClock の機能はすべて無料でお使いいただけます。毎日の暮らしに役立ちましたら、今後の開発を応援していただけるとうれしいです。

<!-- Brand assets: https://www.paypalobjects.com/paypal-ui/logos/svg/paypal-mark-color.svg | https://storage.ko-fi.com/cdn/cup-border.png | O’Pay and ECPay logos supplied by the project owner -->
<table>
  <tr>
    <td align="center" width="160"><a href="https://www.paypal.com/paypalme/oilstuck"><img src="doc/images/support/paypal.svg" height="48" alt="PayPal で開発を支援"><br><strong>PayPal</strong></a></td>
    <td align="center" width="160"><a href="https://ko-fi.com/kcayut"><img src="doc/images/support/ko-fi.png" height="48" alt="Ko-fi で開発を支援"><br><strong>Ko-fi</strong></a></td>
    <td align="center" width="220"><a href="https://payment.opay.tw/Broadcaster/Donate/6CF8CF9E519E0ED13E244399607ADDD7"><img src="doc/images/support/opay.png" height="48" alt="O’Pay で開発を支援"><br><strong>O’Pay</strong></a><br>O’Pay 会員番号: 2218408</td>
    <td align="center" width="160"><a href="https://p.ecpay.com.tw/A2FA21C"><img src="doc/images/support/ecpay.png" height="48" alt="ECPay で開発を支援"><br><strong>ECPay</strong></a></td>
  </tr>
</table>

## フィードバック

お気づきの点やご要望がありましたら、ぜひ [Issues](https://github.com/kcayut/webclock/issues) でお知らせください。
