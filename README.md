<h1 align="center">DMX-Lighting for TZ-10D</h1>

<p align="center">
丸茂ディムパック TZ-10D を Raspberry Pi Pico 2W を使用して DMX 化するプロジェクトです。DMX 値を 5 台の 2ch DAC（DFRobot GP8403）へ出力し、10ch の照明を制御します。
</p>

<p align="center">
  <a href="./docs/MANUAL.md">取扱説明書</a> ·
  <a href="https://github.com/TaichiOikawa/DMX-Lighting-for-TZ-10D/releases">ファームウェア</a> ·
  <a href="https://github.com/TaichiOikawa/DMX-Lighting-for-TZ-10D/issues">Issues</a> ·
  <a href="mailto:hebimeme@gmail.com">Contact</a> ·
  <a href="./docs/DEVELOP.md">USB Serial Protocol</a>
</p>

---

> [!CAUTION]
> 0–10 V 出力を商用電源へ直接接続しないでください。本機の出力は、0–10 V 制御入力を備えた調光器・照明器具へ接続するための信号です。電源工事が必要な部分は、有資格者が機器メーカーの指示に従って施工してください。

## **[取扱説明書はこちら](./docs/MANUAL.md)**

## 主な機能

- DMX 10ch を 0–10 V のアナログ出力へ変換
- 全チャンネル共通ストロボ搭載
- Art-Net（WiFi）と専用 USB CDC プロトコルの 2 系統に対応
- モードスイッチで受信系統を選択
- Web ダッシュボードから WiFi と DMX プロパティを設定
- 設定を Pico W のフラッシュへ保存
- 2 台の 128×64 OLED にネットワーク状態、受信元、FPS、DMX 値を表示
- WiFi 接続失敗時も設定用 AP を起動し、復旧操作が可能

## 動作モード

標準ビルドでは GP14 と GND の間に接続した SPST スイッチでモードを選びます。

| スイッチ | モード | DMX 入力 | ネットワーク動作 |
| --- | --- | --- | --- |
| 開放（HIGH） | USB-DMX | Pico W のネイティブ USB CDC | STA 接続は行わず、設定用 AP を常時起動 |
| GND に接続（LOW） | Art-Net | WiFi 上の Art-Net | 保存済み WiFi へ接続。失敗時は設定用 AP を起動 |

モードの変更を 500 ms 継続して検出すると、自動的に再起動して新しいモードへ移行します。選択されていない入力から届いた DMX データは破棄されます。

## チャンネル割り当て

`S` を Web ダッシュボードで設定した DMX 開始アドレスとします。設定範囲は 1～502 です。

| DMX アドレス | 用途 | 出力 |
| --- | --- | --- |
| `S` ～ `S+9` | 照明 1～10 | 値 0～255 を 0～10 V に比例変換 |
| `S+10` | ストロボ | 0～10: 常時点灯、11～255: 約 1～25 Hz |

ストロボは 10 系統すべてに共通です。USB 通信が途切れた場合、標準設定では最後の出力値を保持します。

## 必要なハードウェア

- Raspberry Pi Pico W
- DFRobot GP8403 2ch DAC × 5（I2C アドレス `0x58`～`0x5c`）
- SSD1306 128×64 I2C OLED × 2（アドレス `0x3c`、`0x3d`）
- モード選択用 SPST スイッチ × 1
- 電源確認用 赤色LED x2
- 通信確認用 緑色LED x1
- USB Micro-B端子 給電用 x1
- ショットキーダイオード 40V1A x1
- 1kΩ 抵抗 x2
- 2kΩ 抵抗 x1

### 信号配線

配線は [DMX-Lighting-for-TZ-10D-wired.png](./schematic/DMX-Lighting-for-TZ-10D-wired.png) を参照してください。

| DAC | 出力 0 | 出力 1 |
| --- | --- | --- |
| A | 照明 1 | 照明 2 |
| B | 照明 3 | 照明 4 |
| C | 照明 5 | 照明 6 |
| D | 照明 7 | 照明 8 |
| E | 照明 9 | 照明 10 |

電源電圧、I2C プルアップ、DAC のアドレス設定方法、0–10 V 端子の接続方法は、使用する各モジュールの仕様書を優先してください。

## 開発環境

このスケッチは公式 Arduino Mbed RP2040 core ではなく、**Earle Philhower の arduino-pico core** を対象としています。

必要なライブラリ:

- ArtnetWifi
- Adafruit GFX Library
- Adafruit SSD1306
- DFRobot_GP8403

`WebServer` と `EEPROM` は arduino-pico core に含まれます。

## ビルドと書き込み

1. Arduino IDE で必要なライブラリを導入するか、`arduino-cli` を使用します。
2. Pico W を BOOTSEL モードまたは通常のシリアルアップロードで書き込みます。

```sh
arduino-cli compile --fqbn rp2040:rp2040:rpipicow .
arduino-cli upload --fqbn rp2040:rp2040:rpipicow -p <PORT> .
```

`.ino` ファイル名は、 `DMX-Lighting-for-TZ-10D.ino` のままにしてください。

### 機能の切り替え

`project_config.h` の定義でビルド構成を変更できます。

| 定義 | 標準値 | 内容 |
| --- | ---: | --- |
| `ENABLE_USB_DMX` | `1` | 専用 USB シリアル DMX を有効化 |
| `ENABLE_WIFI` | `1` | WiFi、Art-Net、Web、設定用 AP、モードスイッチを有効化 |
| `USB_TIMEOUT_BLACKOUT` | `0` | `1` にすると USB 無通信時に全出力を 0 にする |

`ENABLE_WIFI=0` は USB 専用構成です。この場合はモードスイッチも無効になり、常に USB-DMX モードで動作します。

## 初期設定と Web ダッシュボード

設定用 AP の初期情報は次のとおりです。

- SSID: `LightCtrl-Setup`
- パスワード: `lightctrl`
- URL: OLED に表示された AP の IP アドレス（例: `http://192.168.42.1/` または `http://192.168.4.1/`）

AP のアドレスは STA の併用状態によって変わるため、OLED の表示を確認してください。

ダッシュボードでは次の操作ができます。

- 現在のモード、接続状態、IP、RSSI、FPS、DMX 値の確認
- DMX Universe、DMX 開始アドレスの変更
- WiFi SSID/パスワードの保存
- 設定用 AP の起動・停止（動作状態により停止不可）
- 本体の再起動

Universe は状態画面に表示され、Art-Net 受信時に一致するパケットだけを採用します。WiFi 認証情報を保存すると本体は再起動します。保存済み設定が有効な場合は、`secrets.h` と `DEFAULT_*` の値より優先されます。

## USB-DMX

USB-DMX は一般的な Enttec Open DMX 互換ではありません。Pico W のネイティブ USB CDC 上で次の独自フレームを使用します。

```text
A5 5A <type> <len16le> <payload> <xor>
```

DMX、PING、BLACKOUT の受信と、INFO、STATUS、LOG の送信をサポートします。`Serial` はこの通信専用であり、通常のログ文字列を直接出力しません。ホストアプリの実装方法と完全な仕様は [DEVELOP.md](./docs/DEVELOP.md) を参照してください。

## ソフトウェア構成

- Core 0: WiFi、Art-Net、USB 受信、Web サーバー、ストロボ、DAC 出力
- Core 1: OLED 描画と OLED/I2C の監視・復旧

受信処理を止めないため、Core 0 のループはブロッキング処理を避け、Art-Net の UDP キューを毎周回すべて読み出します。OLED の I2C 転送は Core 1 に分離されています。

## ファイル構成

メインの `.ino` は Arduino のスケッチとしてビルドされ、機能ごとの `.cpp` は個別に
コンパイルされます。共有する型・定数・変数・関数宣言は `app.h` に集約しています。

| ファイル | 内容 |
| --- | --- |
| `DMX-Lighting-for-TZ-10D.ino` | 起動・メインループ、共有状態 |
| `app.h` | 共有する型・定数・変数・モジュール API |
| `project_config.h` | `ENABLE_*` などのビルド設定 |
| `config.cpp` | EEPROM 設定、CRC 検証、DMX アドレス反映 |
| `dmx_input.cpp` | Art-Net / USB 共通の DMX 取り込みと受信 LED |
| `usb_dmx.cpp` | USB CDC フレーム解析・送信 |
| `dac_output.cpp` | GP8403 初期化、ストロボ、DAC 出力 |
| `display.cpp` | 起動ログ、OLED 描画・監視・復旧 |
| `network.cpp` | WiFi、設定 AP、Art-Net 周辺、Web API |
| `dashboard_html.h` | 本体内蔵 Web ダッシュボード |
| `oled.h` / `img-bitmap.h` | OLED 用 RLE ビットマップ描画と画像データ |

## 制約

- Art-Net と設定用 AP は Pico W の 1 つの無線機能を共有します。AP 併用中は Art-Net の受信余裕が減るため、設定後は不要な AP を停止してください。
- 設定用 AP に NAT や IP 転送機能はありません。AP 接続端末からアクセスできるのは本機だけです。
- Art-Net モードでルーターに接続できない場合、Art-Net 受信は開始されませんが、フォールバック AP と Web 設定は利用できます。

## ライセンス
このプロジェクトは [Apache License 2.0](./LICENCE.md) の下で公開されています。

Copyright 2026 Taichi Oikawa.
