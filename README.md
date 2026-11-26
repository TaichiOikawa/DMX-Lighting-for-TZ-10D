# Lighting Control System

Raspberry Pi Pico W を、Art-Net または専用 USB シリアルから制御できる **10 チャンネル 0–10 V 照明コントローラー**にする Arduino スケッチです。DMX 値を 5 台の 2ch DAC（DFRobot GP8403）へ出力し、2 台の OLED に動作状態とチャンネル値を表示します。

> [!CAUTION]
> 0–10 V 出力を商用電源へ直接接続しないでください。本機の出力は、0–10 V 制御入力を備えた調光器・照明器具へ接続するための信号です。電源工事が必要な部分は、有資格者が機器メーカーの指示に従って施工してください。

日常の設置・操作方法は [MANUAL.md](MANUAL.md)、USB 通信を実装する場合は [USB_SERIAL_PROTOCOL.md](USB_SERIAL_PROTOCOL.md) を参照してください。

## 主な機能

- DMX 先頭 10ch を 0–10 V のアナログ出力へ変換
- 11ch 目を全出力共通のストロボとして使用
- Art-Net（WiFi）と専用 USB CDC プロトコルの 2 系統に対応
- GP15 のモードスイッチで受信系統を物理的に選択
- Web ダッシュボードから WiFi と DMX 開始アドレスを設定
- 設定を Pico W のフラッシュへ保存
- 2 台の 128×64 OLED にネットワーク状態、受信元、FPS、DMX 値を表示
- DAC/OLED の I2C タイムアウト検出と自動復旧
- WiFi 接続失敗時も設定用 AP を起動し、復旧操作が可能

## 動作モード

標準ビルドでは GP15 と GND の間に接続した SPST スイッチでモードを選びます。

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
- 用途に適した電源、配線、0–10 V 対応の調光器または照明器具

### 信号配線

| Pico W | 接続先 | 備考 |
| --- | --- | --- |
| GP2 | OLED SDA | `Wire1`、OLED 2 台を共通接続 |
| GP3 | OLED SCL | `Wire1`、400 kHz |
| GP4 | DAC SDA | `Wire`、DAC 5 台を共通接続 |
| GP5 | DAC SCL | `Wire`、100 kHz |
| GP15 | モードスイッチ | 反対側を GND へ接続。内部プルアップ使用 |
| GND | 各機器の GND | 信号基準を共通化 |

DAC のアドレスは A=`0x58`、B=`0x59`、C=`0x5a`、D=`0x5b`、E=`0x5c` に設定します。各 DAC の出力 0/1 が順に照明チャンネルへ割り当てられます。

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

1. `secrets.h.example` を `secrets.h` へコピーします。
2. `secrets.h` の `SSID` と `PASSWORD` を初期値として設定します。
3. Arduino IDE で必要なライブラリを導入するか、`arduino-cli` を使用します。
4. Pico W を BOOTSEL モードまたは通常のシリアルアップロードで書き込みます。

```sh
arduino-cli compile --fqbn rp2040:rp2040:rpipicow .
arduino-cli upload --fqbn rp2040:rp2040:rpipicow -p <PORT> .
```

スケッチフォルダー名と `.ino` ファイル名は、どちらも `LightingControllSystem` のままにしてください。

### 機能の切り替え

`LightingControllSystem.ino` 冒頭の定義でビルド構成を変更できます。

| 定義 | 標準値 | 内容 |
| --- | ---: | --- |
| `ENABLE_USB_DMX` | `1` | 専用 USB シリアル DMX を有効化 |
| `ENABLE_WIFI` | `1` | WiFi、Art-Net、Web、設定用 AP、モードスイッチを有効化 |
| `USB_TIMEOUT_BLACKOUT` | `0` | `1` にすると USB 無通信時に全出力を 0 にする |

`ENABLE_WIFI=0` は USB 専用構成です。この場合はモードスイッチも無効になり、常に USB-DMX モードで動作します。変更時は少なくとも `ENABLE_WIFI=0` と `1` の両方でコンパイルを確認してください。

## 初期設定と Web ダッシュボード

設定用 AP の初期情報は次のとおりです。

- SSID: `LightCtrl-Setup`
- パスワード: `lightctrl`
- URL: OLED に表示された AP の IP アドレス（例: `http://192.168.42.1/` または `http://192.168.4.1/`）

AP のアドレスは STA の併用状態によって変わるため、固定値を決め打ちせず OLED の表示を確認してください。ダッシュボードでは次の操作ができます。

- 現在のモード、接続状態、IP、RSSI、FPS、DMX 値の確認
- DMX 開始アドレスの変更
- WiFi SSID/パスワードの保存
- 設定用 AP の起動・停止（動作状態により停止不可）
- 本体の再起動

Universe は状態画面に表示され、Art-Net 受信時に一致するパケットだけを採用します。現在のダッシュボードで変更できる DMX 項目は開始アドレスだけです。標準の Universe は `DEFAULT_UNIVERSE` で指定した 0 です。WiFi 認証情報を保存すると本体は再起動します。保存済み設定が有効な場合は、`secrets.h` と `DEFAULT_*` の値より優先されます。

## USB-DMX

USB-DMX は一般的な Enttec Open DMX 互換ではありません。Pico W のネイティブ USB CDC 上で次の独自フレームを使用します。

```text
A5 5A <type> <len16le> <payload> <xor>
```

DMX、PING、BLACKOUT の受信と、INFO、STATUS、LOG の送信をサポートします。`Serial` はこの通信専用であり、通常のログ文字列を直接出力しません。ホストアプリの実装方法と完全な仕様は [USB_SERIAL_PROTOCOL.md](USB_SERIAL_PROTOCOL.md) を参照してください。

## ソフトウェア構成

- Core 0: WiFi、Art-Net、USB 受信、Web サーバー、ストロボ、DAC 出力
- Core 1: OLED 描画と OLED/I2C の監視・復旧

受信処理を止めないため、Core 0 のループはブロッキング処理を避け、Art-Net の UDP キューを毎周回すべて読み出します。OLED の I2C 転送は Core 1 に分離されています。

## ファイル構成

| ファイル | 内容 |
| --- | --- |
| `LightingControllSystem.ino` | 本体ファームウェア |
| `dashboard_html.h` | 本体内蔵 Web ダッシュボード |
| `secrets.h.example` | WiFi 初期値のテンプレート |
| `USB_SERIAL_PROTOCOL.md` | USB フレーム仕様とホスト実装資料 |
| `MANUAL.md` | 設置・操作説明書 |
| `IMPROVEMENTS.md` | 改善履歴・設計メモ |

## 制約

- Art-Net と設定用 AP は Pico W の 1 つの無線機能を共有します。AP 併用中は Art-Net の受信余裕が減るため、設定後は不要な AP を停止してください。
- 設定用 AP に NAT や IP 転送機能はありません。AP 接続端末からアクセスできるのは本機だけです。
- Art-Net モードでルーターに接続できない場合、Art-Net 受信は開始されませんが、フォールバック AP と Web 設定は利用できます。
- ライセンスファイルは現在含まれていません。再配布前にプロジェクトのライセンスを定めてください。
