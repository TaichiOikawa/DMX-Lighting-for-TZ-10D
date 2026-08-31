#include <Wire.h>
#include <EEPROM.h>
#include <Adafruit_GFX.h>
#include <Adafruit_SSD1306.h>
#include "DFRobot_GP8403.h"
#include "secrets.h"
#include <stdarg.h>

// ===== 機能スイッチ =====
// USB シリアル DMX: 追加ハード無しで、PC の自作ソフトから Pico のネイティブ USB(CDC)
// 経由で DMX 値を流し込む。電文仕様と PC 側の改修点は USB_SERIAL_PROTOCOL.md を参照。
#define ENABLE_USB_DMX 1
// WiFi: Art-Net 受信・Web ダッシュボード・設定用 AP・設定ボタンをまとめて落とす。
// USB だけで運用するなら 0 にすると CYW43 ごと落とせる。
#define ENABLE_WIFI 1

// ===== WiFi =====
// SSID / PASSWORD は secrets.h で定義する（リポジトリには含めない）。
// これらは「工場出荷値」で、EEPROM に有効な設定があればそちらが優先される。

#if ENABLE_WIFI
#include <WiFi.h>
#include <WebServer.h>
#include <ArtnetWifi.h>
#include "dashboard_html.h"
// ===== ArtNet =====
ArtnetWifi artnet;
#endif

// ===== I2C =====
#define I2C1_SDA 2
#define I2C1_SCL 3
// バスごとにクロックを分ける。DAC 側(Wire)は GP8403 5 枚のデイジーチェーンで
// 配線が長く、0-10V 出力の切り替わりノイズも一番近い。実測でタイムアウトが
// 出ていたのはこちらなので 100kHz に落としている（1 回の書き込みは 4 バイトなので
// 400k→100k でも出力レートへの影響は小さい）。安定を確認したら 400000 に戻せる。
#define I2C_DAC_CLOCK 100000
// OLED 側(Wire1)は 1 フレーム 1KB 転送で、100kHz にすると 23ms→92ms になる。
// core1 専有とはいえ重いので 400kHz を維持。ここが不安定なら 100000 に落とす。
#define I2C_OLED_CLOCK 400000
// 1 転送あたりの待ち上限[ms]。arduino-pico の既定は Stream 由来の 1000ms で、
// ノイズ等でスレーブが SDA を掴んだまま固まると SSD1306 の 1 フレーム(33 転送)が
// 約 33 秒ブロックする＝事実上のフリーズになる。第 2 引数 true で、タイムアウト時に
// end() → SCL 9 発 → STOP → begin() のバス復旧まで Wire 側が自動で行う。
// DAC の 1 転送は 100kHz でも ~0.4ms なので 5ms あれば十分。タイムアウト中は
// core0 が丸ごと止まる（＝Art-Net の取りこぼしに直結する）ので短く切る。
#define I2C_DAC_TIMEOUT_MS 5
// SSD1306 は 33 バイト単位で 400kHz なら ~0.75ms。余裕を見て 15ms。
#define I2C_OLED_TIMEOUT_MS 15
// OLED 再初期化の最小間隔[ms]。復旧不能なときに毎ループ叩き続けないための足枷。
#define OLED_RECOVER_INTERVAL_MS 500
// OLED の生存確認(ACK プローブ)の間隔[ms]。
#define OLED_HEALTH_INTERVAL_MS 1000

// ===== OLED =====
#define SCREEN_A_WIDTH 128
#define SCREEN_A_HEIGHT 64
#define OLED_A_RESET -1
#define OLED_A_ADDRESS 0x3c
#define SCREEN_B_WIDTH 128
#define SCREEN_B_HEIGHT 64
#define OLED_B_RESET -1
#define OLED_B_ADDRESS 0x3d
Adafruit_SSD1306 display_A(SCREEN_A_WIDTH, SCREEN_A_HEIGHT, &Wire1, OLED_A_RESET);
Adafruit_SSD1306 display_B(SCREEN_B_WIDTH, SCREEN_B_HEIGHT, &Wire1, OLED_B_RESET);

// ===== DAC =====
#define DAC_A_ADDRESS 0x58
#define DAC_B_ADDRESS 0x59
#define DAC_C_ADDRESS 0x5a
#define DAC_D_ADDRESS 0x5b
#define DAC_E_ADDRESS 0x5c
DFRobot_GP8403 dac_A(&Wire, DAC_A_ADDRESS);
DFRobot_GP8403 dac_B(&Wire, DAC_B_ADDRESS);
DFRobot_GP8403 dac_C(&Wire, DAC_C_ADDRESS);
DFRobot_GP8403 dac_D(&Wire, DAC_D_ADDRESS);
DFRobot_GP8403 dac_E(&Wire, DAC_E_ADDRESS);
DFRobot_GP8403* dacs[] = {&dac_A, &dac_B, &dac_C, &dac_D, &dac_E};
const uint8_t DAC_COUNT = 5;  // 各 DAC 2ch → 計 10 ライトチャンネル

// ===== DMX Data =====
#define DEFAULT_UNIVERSE 0
#define DEFAULT_START_CH 1
#define USE_CH_VALUE 11
#define STROBE_CH 11

// 開始アドレスの上限：USE_CH_VALUE 分が 512ch に収まる範囲
#define MAX_START_CH (512 - USE_CH_VALUE + 1)  // = 502

// 実行時パラメータ。書き手は core0（受信経路 / Web ハンドラ）、
// 読み手は core0 と core1（表示）。表示側は tearing 許容なので mutex は不要。
volatile uint16_t g_universe = DEFAULT_UNIVERSE;
volatile uint16_t g_start_ch = DEFAULT_START_CH;

volatile uint8_t light_ch_data[USE_CH_VALUE];    // core0 専有（受信で書き / outDAC 読み）
volatile uint8_t display_ch_data[USE_CH_VALUE];  // core0 書き → core1 表示（tearing 許容）

// DAC 差分書き込み用：前回出力した値を保持（core0）
uint16_t last_output_dac_data[USE_CH_VALUE - 1];
bool dac_output_primed = false;

// core1 の OLED 描画可否。core0 の setup() 完了後に true 化（起動時の Wire1 競合回避）
volatile bool g_render_enabled = false;
#if ENABLE_WIFI
// 接続後に core0 がキャッシュした IP。core1 は WiFi を直接呼ばずこれを読む
IPAddress g_local_ip;
#endif

// ===== 受信ソース =====
// 最後に値を書いたソース。core0 書き → core1 が表示に使うだけ。
#define SRC_NONE 0
#define SRC_ARTNET 1
#define SRC_USB 2
volatile uint8_t g_active_source = SRC_NONE;

// ===== 運転モード =====
// 1: MODE_USB    … DMX は USB シリアル。設定用 AP を常時起動して設定を受け付ける。
// 2: MODE_ARTNET … DMX は Art-Net。STA 接続に失敗したときだけ AP へフォールバック。
// モードは受信ソースの調停も兼ねる（選んでいない側の DMX は捨てる）。
#define MODE_USB 0
#define MODE_ARTNET 1

// ビルド構成で片方の経路しか存在しないときはスイッチを読まずに固定する
#if ENABLE_WIFI && ENABLE_USB_DMX
#define MODE_SWITCH_ACTIVE 1
#define MODE_DEFAULT MODE_USB
#elif ENABLE_WIFI
#define MODE_SWITCH_ACTIVE 0
#define MODE_DEFAULT MODE_ARTNET
#else
#define MODE_SWITCH_ACTIVE 0
#define MODE_DEFAULT MODE_USB
#endif

// core0 が setup() で確定させ、以降は読むだけ（core1 は表示に使う）。
volatile uint8_t g_mode = MODE_DEFAULT;

#if MODE_SWITCH_ACTIVE
// ===== モード切替スイッチ =====
// GND との間に SPST トグルスイッチを入れる（内部プルアップ）。
//   OPEN   (HIGH) = MODE_USB
//   CLOSED (LOW)  = MODE_ARTNET
// スイッチ未実装の基板はプルアップで HIGH＝USB モードになる。起動時に WiFi を
// 待たず、AP から設定に入れる側をデフォルトにしてある。
// GP2/GP3 は Wire1、GP4/GP5 は Wire が使うので避けること。
#define MODE_SWITCH_PIN 15
// この時間だけ同じ位置で安定したらモード変更とみなす[ms]。変更は再起動を伴うので、
// ボタンのデバウンス（数十 ms）より長く取り、接点のばたつきで再起動させない。
#define MODE_SWITCH_STABLE_MS 500
#endif

#if ENABLE_WIFI
// ===== ネットワーク状態（core0 が更新、core1 は表示用に読むだけ） =====
// 設定用アクセスポイント。CYW43439 はシングルラジオなので AP を上げると
// STA 側と電波を共有し、Art-Net の受信ジッタとロスが増える。常時起動はしない。
#define AP_SSID "LightCtrl-Setup"
#define AP_PASSWORD "lightctrl"  // WPA2 は 8 文字以上が必要

volatile bool g_sta_connected = false;  // ルーターに STA 接続できているか
volatile bool g_ap_active = false;      // 設定用 AP が起動中か
IPAddress g_ap_ip;
#endif

// core1 に即時再描画を要求するカウンタ。AP の起動 / 停止の反応が 1Hz 待ちに
// ならないよう、状態が変わったら core0 がこれを進める。
volatile uint32_t g_info_version = 0;

// ===== Strobe =====
volatile bool strobe_gate = true;  // true=出力ON, false=出力OFF
volatile uint32_t dmx_display_version = 0;
uint32_t last_display_version = 0;

// ===== fps Data =====
unsigned long lastFpsTime = 0;
volatile uint32_t in_frameCount = 0;
volatile uint32_t out_frameCount = 0;
uint32_t last_in_frameCount = 0;
uint32_t last_out_frameCount = 0;
volatile int in_fps = 0;
volatile int out_fps = 0;

void updateInfo();
void updateDmxDisplay();

// ===== 設定の永続化（EEPROM エミュレーション / フラッシュ 1 セクタ） =====
// EEPROM.commit() は noInterrupts() + rp2040.idleOtherCore() + flash erase を行うため、
// 実行中は数十 ms 両コアが止まる。保存は設定変更時のみなので許容する。core0 からのみ呼ぶこと。
#define CONFIG_MAGIC 0x3153434CUL  // "LCS1"
#define CONFIG_VERSION 1
#define EEPROM_SIZE 256

struct AppConfig {
  uint32_t magic;
  uint16_t version;
  uint16_t universe;
  uint16_t start_ch;
  char ssid[33];      // 32 文字 + NUL
  char password[64];  // 63 文字 + NUL
  uint32_t crc;       // 直前までのバイト列に対する CRC32
};

AppConfig g_config;

static uint32_t crc32Buf(const uint8_t* data, size_t len) {
  uint32_t crc = 0xFFFFFFFFUL;
  for (size_t i = 0; i < len; ++i) {
    crc ^= data[i];
    for (uint8_t b = 0; b < 8; ++b) {
      crc = (crc & 1) ? ((crc >> 1) ^ 0xEDB88320UL) : (crc >> 1);
    }
  }
  return ~crc;
}

// crc メンバの手前までを対象にする。構造体は必ず memset 済みにして
// パディングの不定値が CRC を揺らさないようにする。
static uint32_t configCrc(const AppConfig& cfg) {
  return crc32Buf((const uint8_t*)&cfg, offsetof(AppConfig, crc));
}

static bool isValidStartCh(uint16_t ch) {
  return ch >= 1 && ch <= MAX_START_CH;
}

void setConfigDefaults(AppConfig& cfg) {
  memset(&cfg, 0, sizeof(cfg));
  cfg.magic = CONFIG_MAGIC;
  cfg.version = CONFIG_VERSION;
  cfg.universe = DEFAULT_UNIVERSE;
  cfg.start_ch = DEFAULT_START_CH;
  strncpy(cfg.ssid, SSID, sizeof(cfg.ssid) - 1);
  strncpy(cfg.password, PASSWORD, sizeof(cfg.password) - 1);
}

// 戻り値: true=EEPROM から復元, false=工場出荷値（secrets.h）を採用
bool loadConfig() {
  EEPROM.begin(EEPROM_SIZE);

  AppConfig tmp;
  EEPROM.get(0, tmp);
  if (tmp.magic == CONFIG_MAGIC && tmp.version == CONFIG_VERSION && configCrc(tmp) == tmp.crc && isValidStartCh(tmp.start_ch)) {
    tmp.ssid[sizeof(tmp.ssid) - 1] = '\0';
    tmp.password[sizeof(tmp.password) - 1] = '\0';
    g_config = tmp;
    return true;
  }

  setConfigDefaults(g_config);
  return false;
}

bool saveConfig() {
  g_config.magic = CONFIG_MAGIC;
  g_config.version = CONFIG_VERSION;
  g_config.crc = configCrc(g_config);
  EEPROM.put(0, g_config);
  return EEPROM.commit();
}

// 開始アドレス変更を即時反映する。旧アドレスの残値が出力に残らないよう
// 受信バッファをクリアし、DAC の差分書き込みキャッシュも無効化する。
void applyStartCh(uint16_t start_ch) {
  g_start_ch = start_ch;
  for (int i = 0; i < USE_CH_VALUE; ++i) {
    light_ch_data[i] = 0;
    display_ch_data[i] = 0;
  }
  dac_output_primed = false;
  dmx_display_version++;
}

// ===== USB シリアル DMX プロトコル =====
// フレーム: A5 5A <type> <len_lo> <len_hi> <payload...> <xor>
//   xor は type / len_lo / len_hi / payload の全バイトの XOR（初期値 0）。
// 仕様の全文と PC 側の実装指針は USB_SERIAL_PROTOCOL.md にある。
#define PKT_SOF1 0xA5
#define PKT_SOF2 0x5A
#define PKT_MAX_PAYLOAD 512

// Host → Device
#define PKT_H2D_DMX 0x01       // payload[i] = ch(g_start_ch + i) の値
#define PKT_H2D_PING 0x02      // payload 無し。INFO を返す（ポート自動判別用）
#define PKT_H2D_BLACKOUT 0x03  // payload 無し。全 ch を 0 に
// Device → Host
#define PKT_D2H_INFO 0x81    // 機器情報（ASCII JSON）
#define PKT_D2H_STATUS 0x82  // 1Hz の稼働状況（ASCII JSON）
#define PKT_D2H_LOG 0x8F     // ログ文字列（ASCII）

#define PROTO_VERSION 1
#define FW_VERSION "1.0.0"
// 最後の DMX から この時間 受信が無ければリンク断とみなす（表示用）。
#define USB_LINK_TIMEOUT_MS 2000
// リンク断で出力を落とすか。0=直前の値を保持（DMX の慣例／本番中の暗転を避ける）
#define USB_TIMEOUT_BLACKOUT 0

#if ENABLE_USB_DMX
enum UsbRxState : uint8_t { RX_SOF1, RX_SOF2, RX_TYPE, RX_LEN_LO, RX_LEN_HI, RX_PAYLOAD, RX_CKSUM };
UsbRxState rx_state = RX_SOF1;
uint8_t rx_type = 0;
uint16_t rx_len = 0;
uint16_t rx_index = 0;
uint8_t rx_cksum = 0;
uint8_t rx_payload[PKT_MAX_PAYLOAD];

bool g_host_seen = false;               // 一度でも正しい電文を受けたか（STATUS 送出の条件）
volatile bool g_usb_link = false;       // DMX が届き続けているか（表示用）
unsigned long g_usb_last_frame_ms = 0;  // 最後に DMX を受けた時刻
#endif

// ===== ホストへの送信 =====
// USB が未接続（ポートが開かれていない / DTR 未アサート）なら捨てる。
// core0 をブロックさせないための必須ガード。
void sendPacket(uint8_t type, const uint8_t* payload, uint16_t len) {
#if ENABLE_USB_DMX
  if (!Serial) return;
  uint8_t head[5] = {PKT_SOF1, PKT_SOF2, type, (uint8_t)(len & 0xff), (uint8_t)(len >> 8)};
  uint8_t ck = head[2] ^ head[3] ^ head[4];
  for (uint16_t i = 0; i < len; i++) ck ^= payload[i];
  Serial.write(head, 5);
  if (len > 0) Serial.write(payload, len);
  Serial.write(&ck, 1);
#else
  (void)type;
  (void)payload;
  (void)len;
#endif
}

// ログ出力。USB DMX 有効時は Serial が電文専用になるので LOG フレームに包む
// （生テキストを混ぜるとホスト側のパーサが同期を失うため）。
void hostLog(const char* text) {
#if ENABLE_USB_DMX
  sendPacket(PKT_D2H_LOG, (const uint8_t*)text, (uint16_t)strlen(text));
#else
  Serial.println(text);
#endif
}

void hostLogf(const char* fmt, ...) {
  char buf[96];
  va_list args;
  va_start(args, fmt);
  vsnprintf(buf, sizeof(buf), fmt, args);
  va_end(args);
  hostLog(buf);
}

const uint8_t STARTUP_LOG_ROWS = 6;
const uint8_t STARTUP_LOG_COLS = 22;
char startupLog[STARTUP_LOG_ROWS][STARTUP_LOG_COLS];
uint8_t startupLogCount = 0;

void renderStartupLog() {
  display_A.clearDisplay();
  display_A.setCursor(0, 0);
  for (uint8_t i = 0; i < startupLogCount; ++i) {
    display_A.println(startupLog[i]);
  }
  display_A.display();
}

void appendStartupLog(const char* text) {
  if (startupLogCount < STARTUP_LOG_ROWS) {
    strncpy(startupLog[startupLogCount], text, STARTUP_LOG_COLS - 1);
    startupLog[startupLogCount][STARTUP_LOG_COLS - 1] = '\0';
    startupLogCount++;
  } else {
    for (uint8_t i = 0; i < STARTUP_LOG_ROWS - 1; ++i) {
      strncpy(startupLog[i], startupLog[i + 1], STARTUP_LOG_COLS - 1);
      startupLog[i][STARTUP_LOG_COLS - 1] = '\0';
    }
    strncpy(startupLog[STARTUP_LOG_ROWS - 1], text, STARTUP_LOG_COLS - 1);
    startupLog[STARTUP_LOG_ROWS - 1][STARTUP_LOG_COLS - 1] = '\0';
  }
  renderStartupLog();
}

const uint8_t DAC_INIT_MAX_RETRIES = 10;
const uint16_t DAC_INIT_RETRY_DELAY_MS = 100;

bool initDacDevice(DFRobot_GP8403 &dac, const char* label) {
  for (uint8_t attempt = 1; attempt <= DAC_INIT_MAX_RETRIES; ++attempt) {
    if (dac.begin() == 0) {
      hostLogf("%s initialized", label);
      return true;
    }
    hostLogf("%s init retry %d/%d", label, attempt, DAC_INIT_MAX_RETRIES);
    delay(DAC_INIT_RETRY_DELAY_MS);
  }

  hostLogf("%s init failed", label);
  return false;
}

#if ENABLE_WIFI
// ===== Connect to Wifi =====
bool connectToWifi(void) {
  bool connected = true;
  int attempts = 0;

  appendStartupLog("WiFi Connecting...");
  hostLog("WiFi Connecting...");
  WiFi.begin(g_config.ssid, g_config.password);

  // アソシエーション完了かつ DHCP で有効な IP を取得するまで待つ（最大 ~15 秒）
  const int MAX_ATTEMPTS = 60;  // 250ms * 60
  while (WiFi.status() != WL_CONNECTED || WiFi.localIP() == IPAddress(0, 0, 0, 0)) {
    delay(250);
    if (attempts >= MAX_ATTEMPTS) {
      connected = false;
      break;
    }
    attempts++;
  }

  if (connected) {
    String ipText = IPAddress(WiFi.localIP()).toString();
    hostLogf("WiFi connected: %s / %s", g_config.ssid, ipText.c_str());
    appendStartupLog("Connected to ");
    appendStartupLog(g_config.ssid);
    appendStartupLog("IP: ");
    appendStartupLog(ipText.c_str());
  } else {
    hostLog("WiFi connection failed.");
    appendStartupLog("Connection Failed.");
    delay(3000);
  }

  return connected;
}
#endif

#if ENABLE_WIFI
// ===== 設定用アクセスポイント =====
// STA 接続中に softAP() を呼ぶと、コアが AP_STA 同時モードに切り替える
// （WiFiClass.cpp の beginAP() が _wifiHWInitted && WIFI_STA を見て判定）。
// アソシエーションに失敗した後も _wifiHWInitted は true のままなので、
// フォールバック時も基本的に AP_STA 扱い（AP は 192.168.4.1、AP 単独なら
// 192.168.42.1）。IP は決め打ちせず softAPIP() の値を使い、OLED と
// ダッシュボードに出す。
//
// 注意: CYW43439 はシングルラジオなので AP のチャンネルは STA 側に固定され、
// ビーコン送信と AP クライアント応対の分だけ Art-Net の受信ジッタが増える。
// また NAT / IP フォワーディングは無効なので、AP に繋いだ端末から
// ルーター側 LAN やインターネットには抜けられない（設定用途専用）。
#define WIFI_MAX_ATTEMPTS 3               // 起動時の STA 接続試行回数
#define SETUP_AP_IDLE_TIMEOUT_MS 600000UL // AP に誰も繋いでいない状態が続いたら自動停止
#define AP_STOP_DELAY_MS 1000             // 停止要求元へレスポンスを返す猶予

volatile uint32_t g_ap_idle_since = 0;
volatile uint32_t g_ap_stop_at = 0;  // 0 = 予約なし

// 再起動の予約。HTTP レスポンスを送り切ってから、あるいはモード切替を確定して
// から loop で実行する。
#define REBOOT_DELAY_MS 1500
volatile uint32_t g_reboot_at = 0;  // 0 = 予約なし

bool startSetupAp() {
  g_ap_stop_at = 0;
  g_ap_idle_since = millis();
  if (g_ap_active) return true;

  if (!WiFi.softAP(AP_SSID, AP_PASSWORD)) {
    hostLog("softAP failed");
    return false;
  }
  g_ap_ip = WiFi.softAPIP();
  g_ap_active = true;
  g_info_version++;  // Web 経由で起動した場合も OLED を即座に切り替える
  String ap_ip_text = g_ap_ip.toString();
  hostLogf("Setup AP started: %s", ap_ip_text.c_str());
  return true;
}

void stopSetupAp() {
  g_ap_stop_at = 0;
  if (!g_ap_active) return;

  WiFi.softAPdisconnect();
  g_ap_active = false;
  g_ap_ip = IPAddress(0, 0, 0, 0);
  g_info_version++;
  hostLog("Setup AP stopped");
}

// AP に誰も繋いでいない時間が続いたら自動で落とす（本番中に電波を占有しないため）。
// USB モードの AP と、STA が繋がっていない＝フォールバック AP は唯一の入口なので
// 絶対に落とさない。
void serviceSetupAp() {
  uint32_t now = millis();

  if (g_ap_stop_at != 0 && (int32_t)(now - g_ap_stop_at) >= 0) {
    stopSetupAp();
    return;
  }

  if (!g_ap_active || g_mode == MODE_USB || !g_sta_connected) return;

  static uint32_t last_check = 0;
  if (now - last_check < 1000) return;  // cyw43 への問い合わせは 1Hz に抑える
  last_check = now;

  if (WiFi.softAPgetStationNum() > 0) {
    g_ap_idle_since = now;
    return;
  }
  if ((uint32_t)(now - g_ap_idle_since) >= SETUP_AP_IDLE_TIMEOUT_MS) {
    stopSetupAp();
  }
}

#if MODE_SWITCH_ACTIVE
uint8_t readModeSwitch() {
  return (digitalRead(MODE_SWITCH_PIN) == LOW) ? MODE_ARTNET : MODE_USB;
}

// ===== モード切替スイッチの監視（core0） =====
// モードは STA 接続 / AP 起動 / Art-Net 開始という起動シーケンス全体を変える。
// 稼働中に組み替えるより作り直した方が状態が確実なので、切り替わったら再起動する。
// 本番中の誤操作で落ちないよう MODE_SWITCH_STABLE_MS の安定を要求する。
void serviceModeSwitch() {
  static uint8_t last_read = 0xff;
  static uint32_t stable_since = 0;

  uint32_t now = millis();
  uint8_t m = readModeSwitch();
  if (m != last_read) {
    last_read = m;
    stable_since = now;
    return;
  }
  if (m == g_mode || g_reboot_at != 0) return;
  if ((uint32_t)(now - stable_since) < MODE_SWITCH_STABLE_MS) return;

  hostLogf("Mode switch -> %s, rebooting", m == MODE_USB ? "USB-DMX" : "Art-Net");
  g_reboot_at = now + REBOOT_DELAY_MS;
}
#endif
#endif  // ENABLE_WIFI

// ===== Setup DAC =====
void configurateDAC() {
  appendStartupLog("DAC setup...");
  hostLog("DAC setup...");

  bool okA = initDacDevice(dac_A, "DAC A");
  if (!okA) appendStartupLog("[A] Failed.");

  bool okB = initDacDevice(dac_B, "DAC B");
  if (!okB) appendStartupLog("[B] Failed.");

  bool okC = initDacDevice(dac_C, "DAC C");
  if (!okC) appendStartupLog("[C] Failed.");

  bool okD = initDacDevice(dac_D, "DAC D");
  if (!okD) appendStartupLog("[D] Failed.");

  bool okE = initDacDevice(dac_E, "DAC E");
  if (!okE) appendStartupLog("[E] Failed.");

  if (okA) dac_A.setDACOutRange(dac_A.eOutputRange10V);
  if (okB) dac_B.setDACOutRange(dac_B.eOutputRange10V);
  if (okC) dac_C.setDACOutRange(dac_C.eOutputRange10V);
  if (okD) dac_D.setDACOutRange(dac_D.eOutputRange10V);
  if (okE) dac_E.setDACOutRange(dac_E.eOutputRange10V);

  appendStartupLog("DAC setup completed.");
  hostLog("DAC setup completed.");
}

// ===== 受信ソース共通の取り込み =====
// USB / Art-Net どちらの経路も core0 の loop から呼ばれるので light_ch_data に競合は無い。
// 後から来たフレームが勝つ（両方を同時に流さない運用が前提）。
void applyDmxValues(const uint8_t* values, uint8_t source) {
  in_frameCount++;
  for (int i = 0; i < USE_CH_VALUE; i++) {
    light_ch_data[i] = values[i];
    display_ch_data[i] = values[i];
  }
  g_active_source = source;
  dmx_display_version++;
}

#if ENABLE_WIFI
// ===== ArtNet Callback =====
void onDmxFrame(uint16_t universe_in, uint16_t length, uint8_t sequence, uint8_t* data) {
  if (universe_in != g_universe) return;

  // 短いパケットで届かなかったチャンネルは現在値を維持する
  uint8_t values[USE_CH_VALUE];
  for (int i = 0; i < USE_CH_VALUE; i++) values[i] = light_ch_data[i];
  const int start_offset = (int)g_start_ch - 1;
  for (int i = 0; i < length; i++) {
    int index = i - start_offset;
    if (index >= 0 && index < USE_CH_VALUE) values[index] = data[i];
  }
  applyDmxValues(values, SRC_ARTNET);
}
#endif

#if ENABLE_USB_DMX
// ===== USB シリアル DMX =====
void sendInfo() {
  const int wifiFlag = ENABLE_WIFI;  // ホストが Art-Net 併用可否を判断するため
  // mode が "artnet" の間、ホストが送る DMX は捨てられる（本体スイッチが優先）
  char buf[192];
  int n = snprintf(buf, sizeof(buf),
                   "{\"id\":\"LCS\",\"proto\":%d,\"fw\":\"%s\",\"mode\":\"%s\","
                   "\"start\":%d,\"ch\":%d,\"strobe\":%d,\"univ\":%d,\"wifi\":%d}",
                   PROTO_VERSION, FW_VERSION, g_mode == MODE_USB ? "usb" : "artnet",
                   (int)g_start_ch, USE_CH_VALUE, STROBE_CH, (int)g_universe, wifiFlag);
  if (n > 0) sendPacket(PKT_D2H_INFO, (const uint8_t*)buf, (uint16_t)n);
}

void sendStatus() {
  char ipText[20] = "";
#if ENABLE_WIFI
  if (g_sta_connected) {
    String s = g_local_ip.toString();
    strncpy(ipText, s.c_str(), sizeof(ipText) - 1);
  }
#endif
  const char* src = (g_active_source == SRC_USB)      ? "usb"
                    : (g_active_source == SRC_ARTNET) ? "artnet"
                                                      : "none";
  char buf[160];
  int n = snprintf(buf, sizeof(buf),
                   "{\"in\":%d,\"out\":%d,\"mode\":\"%s\",\"src\":\"%s\",\"link\":%d,"
                   "\"strobe\":%d,\"ip\":\"%s\"}",
                   in_fps, out_fps, g_mode == MODE_USB ? "usb" : "artnet", src,
                   g_usb_link ? 1 : 0, strobe_gate ? 1 : 0, ipText);
  if (n > 0) sendPacket(PKT_D2H_STATUS, (const uint8_t*)buf, (uint16_t)n);
}

void handleHostPacket(uint8_t type, const uint8_t* payload, uint16_t len) {
  g_host_seen = true;
  switch (type) {
    case PKT_H2D_DMX: {
      if (g_mode != MODE_USB) break;  // Art-Net モード中は USB の DMX を受け付けない
      // 送られてこなかった上位チャンネルは現在値を維持（Art-Net と同じ扱い）
      uint8_t values[USE_CH_VALUE];
      for (int i = 0; i < USE_CH_VALUE; i++) values[i] = light_ch_data[i];
      uint16_t n = (len < USE_CH_VALUE) ? len : USE_CH_VALUE;
      for (uint16_t i = 0; i < n; i++) values[i] = payload[i];
      applyDmxValues(values, SRC_USB);
      g_usb_last_frame_ms = millis();
      g_usb_link = true;
      break;
    }
    case PKT_H2D_PING:
      sendInfo();
      break;
    case PKT_H2D_BLACKOUT: {
      if (g_mode != MODE_USB) break;
      uint8_t values[USE_CH_VALUE] = {0};
      applyDmxValues(values, SRC_USB);
      g_usb_last_frame_ms = millis();
      g_usb_link = true;
      break;
    }
    default:
      break;  // 未知の type は黙って捨てる（前方互換のため）
  }
}

// 1 バイトずつ食わせる状態機械。同期ずれは SOF の探索へ戻るだけで復帰する。
void feedUsbByte(uint8_t b) {
  switch (rx_state) {
    case RX_SOF1:
      if (b == PKT_SOF1) rx_state = RX_SOF2;
      break;
    case RX_SOF2:
      if (b == PKT_SOF2) rx_state = RX_TYPE;
      else if (b == PKT_SOF1) rx_state = RX_SOF2;  // A5 A5 5A ... も拾う
      else rx_state = RX_SOF1;
      break;
    case RX_TYPE:
      rx_type = b;
      rx_cksum = b;
      rx_state = RX_LEN_LO;
      break;
    case RX_LEN_LO:
      rx_len = b;
      rx_cksum ^= b;
      rx_state = RX_LEN_HI;
      break;
    case RX_LEN_HI:
      rx_len |= (uint16_t)b << 8;
      rx_cksum ^= b;
      if (rx_len > PKT_MAX_PAYLOAD) {  // 同期ずれ。SOF 探索からやり直す
        rx_state = RX_SOF1;
        break;
      }
      rx_index = 0;
      rx_state = (rx_len == 0) ? RX_CKSUM : RX_PAYLOAD;
      break;
    case RX_PAYLOAD:
      rx_payload[rx_index++] = b;
      rx_cksum ^= b;
      if (rx_index >= rx_len) rx_state = RX_CKSUM;
      break;
    case RX_CKSUM:
      if (b == rx_cksum) handleHostPacket(rx_type, rx_payload, rx_len);
      rx_state = RX_SOF1;
      break;
  }
}

// core0 の loop から毎回呼ぶ。available() の分だけ読むのでブロックしない。
void pollUsbSerial() {
  int avail = Serial.available();
  while (avail-- > 0) {
    int c = Serial.read();
    if (c < 0) break;
    feedUsbByte((uint8_t)c);
  }

  if (g_usb_link && (millis() - g_usb_last_frame_ms) > USB_LINK_TIMEOUT_MS) {
    g_usb_link = false;
#if USB_TIMEOUT_BLACKOUT
    uint8_t values[USE_CH_VALUE] = {0};
    applyDmxValues(values, SRC_USB);
#endif
  }
}
#endif

// ===== OLED の異常検出と復旧（すべて core1 から呼ぶ） =====
// Wire1 自体は setTimeout(..., true) で復旧するが、転送が途中で切れると SSD1306 側は
// コマンド／GDDRAM ポインタの状態がずれたまま残る。バスが戻っても絵が更新されない
// のはこれが原因なので、コントローラごと作り直す。
void applyDisplayDefaults() {
  display_A.setTextSize(1);
  display_A.setTextColor(SSD1306_WHITE);
  display_B.setTextSize(1);
  display_B.setTextColor(SSD1306_WHITE);
}

// 0 バイト書き込み = アドレスプローブ。ACK が返れば生きている。
bool oledAlive(uint8_t addr) {
  Wire1.beginTransmission(addr);
  return Wire1.endTransmission() == 0;
}

void recoverDisplays() {
  Wire1.clearTimeoutFlag();
  // reset=false（RST 未配線）／periphBegin=false（Wire1 は core0 が begin 済み）
  display_A.begin(SSD1306_SWITCHCAPVCC, OLED_A_ADDRESS, false, false);
  display_B.begin(SSD1306_SWITCHCAPVCC, OLED_B_ADDRESS, false, false);
  applyDisplayDefaults();
  // 値表示を次のループで必ず描き直させる（begin() 後は画面が消えているため）
  last_display_version = dmx_display_version - 1;
  // 注: ここから hostLog() は呼ばない。Serial は core0 専有で、
  //     core1 から書くと USB CDC の送信バッファが競合する。
}

void updateDmxDisplay() {
  uint32_t current_version = dmx_display_version;
  if (current_version == last_display_version) {
    return;
  }

  uint8_t local_display_data[USE_CH_VALUE];

  for (int i = 0; i < USE_CH_VALUE; i++) {
    local_display_data[i] = display_ch_data[i];
  }
  const uint16_t start_ch = g_start_ch;

  display_B.clearDisplay();
  display_B.setCursor(0, 0);

  const int cols = 5;
  for (int row = 0; row < USE_CH_VALUE; row += cols) {
    for (int col = 0; col < cols; col++) {
      int i = row + col;
      if (i < USE_CH_VALUE) {
        int ch = start_ch + i;
        if (ch < 100) display_B.print(" ");
        if (ch < 10) display_B.print(" ");
        display_B.print(ch);
        display_B.print(" ");
      }
    }
    display_B.println();
    for (int col = 0; col < cols; col++) {
      int i = row + col;
      if (i < USE_CH_VALUE) {
        int val = local_display_data[i];
        if (val < 100) display_B.print(" ");
        if (val < 10) display_B.print(" ");
        display_B.print(val);
        display_B.print(" ");
      }
    }
    display_B.println();
    display_B.println();
  }
  display_B.display();

  last_display_version = current_version;
}

// ===== Strobe Timer (core0 の outDAC から呼ぶ) =====
void updateStrobe(uint8_t strobe_val) {
  if (strobe_val <= 10) {
    // Normal: 常時出力
    strobe_gate = true;
  } else {
    // Strobe: ch11(11~255) → 周期を計算してトグル
    // 11→遅い(~1Hz), 255→速い(~25Hz)
    uint32_t period_ms = map(strobe_val, 11, 255, 1000, 40);
    uint32_t half = period_ms / 2;
    uint32_t t = millis() % period_ms;
    strobe_gate = (t < half);
  }
}

// ===== DAC Output =====
void outDAC() {
  out_frameCount++;

  // 受信経路と同一コア(core0)なので light_ch_data を直接コピーで安全
  uint8_t local_data[USE_CH_VALUE];
  for (int i = 0; i < USE_CH_VALUE; i++) {
    local_data[i] = light_ch_data[i];
  }

  updateStrobe(local_data[STROBE_CH - 1]);

  // ----- 0..255 → 0..10000(=0..10V) を整数演算で算出 -----
  uint16_t output_dac_data[USE_CH_VALUE - 1];  // ch1~10のみ
  for (int i = 0; i < USE_CH_VALUE - 1; i++) {
    output_dac_data[i] = strobe_gate
                           ? (uint16_t)((uint32_t)local_data[i] * 10000UL / 255UL)
                           : 0;
  }

  // ----- 変化したチャンネルだけ I2C 書き込み -----
  // DFRobot_GP8403 は endTransmission() の戻り値を捨てるので、代わりに
  // DFRobot_GP8403 は endTransmission() の戻り値を捨てるので、デバイス 1 台ぶん
  // 書くごとに Wire のタイムアウトフラグを見て、失敗した DAC だけ再送に回す。
  Wire.clearTimeoutFlag();
  bool full_rewrite = !dac_output_primed;

  for (int i = 0; i < DAC_COUNT; i++) {
    uint8_t a = i * 2;
    uint8_t b = i * 2 + 1;
    if (full_rewrite || output_dac_data[a] != last_output_dac_data[a]) {
      dacs[i]->setDACOutVoltage(output_dac_data[a], 0);
      last_output_dac_data[a] = output_dac_data[a];
    }
    if (full_rewrite || output_dac_data[b] != last_output_dac_data[b]) {
      dacs[i]->setDACOutVoltage(output_dac_data[b], 1);
      last_output_dac_data[b] = output_dac_data[b];
    }
    if (Wire.getTimeoutFlag()) {
      Wire.clearTimeoutFlag();  // Wire 側でバス復旧済み。次の DAC の判定に備えて落とす
      // 失敗した書き込みも last_output_dac_data には反映済みなので、この DAC の分だけ
      // 無効値で潰して次の loop() で書き直させる（loop は ~1ms 周期なのですぐ復帰する）。
      // 全 ch 一斉に書き直すと、出力がスルーしてノイズが最も乗る瞬間に転送を 10 発
      // 積み増すことになり、連鎖的に失敗しやすくなるので巻き添えは最小限にする。
      // 有効レンジは 0..10000 なので 0xffff は必ず差分ありと判定される。
      last_output_dac_data[a] = 0xffff;
      last_output_dac_data[b] = 0xffff;
    }
  }

  dac_output_primed = true;
}

#if ENABLE_WIFI
// Art-Net モードで STA に失敗したときの専用画面。Art-Net が来ない以上 FPS を
// 出しても意味がないので、復旧に必要な情報だけを大きく出す。
void renderApInfo() {
  display_A.clearDisplay();
  display_A.setCursor(0, 0);
  display_A.println("** SETUP MODE **");
  display_A.print("SSID:");
  display_A.println(AP_SSID);
  display_A.print("PASS:");
  display_A.println(AP_PASSWORD);
  display_A.print("IP:  ");
  display_A.println(g_ap_ip);
  display_A.println();
  display_A.print("Univ:");
  display_A.print(g_universe);
  display_A.print(" Start:");
  display_A.println(g_start_ch);
  display_A.println("WiFi NG - AP only");
  display_A.display();
}
#endif  // ENABLE_WIFI

void updateInfo() {
#if ENABLE_WIFI
  // AP 専用画面に切り替えるのは Art-Net モードで STA に失敗したときだけ。
  // USB モードの AP は常時起動なので、これで覆うと運転画面が二度と出てこない。
  if (g_mode == MODE_ARTNET && g_ap_active && !g_sta_connected) {
    renderApInfo();
    return;
  }
#endif

  display_A.clearDisplay();
  display_A.setCursor(0, 0);
  display_A.print("MODE: ");
  display_A.println(g_mode == MODE_USB ? "USB-DMX" : "Art-Net");
#if ENABLE_WIFI
  // 「今どこから設定画面に入れるか」を 2 行で出す。値はすべて core0 が
  // キャッシュしたもので、WiFi API は直接呼ばない。
  if (g_sta_connected && g_local_ip != IPAddress(0, 0, 0, 0)) {
    display_A.print("Wifi: ");
    display_A.println(g_config.ssid);
    display_A.print("IP: ");
    display_A.println(g_local_ip);
  } else if (g_ap_active) {
    display_A.print("AP: ");
    display_A.println(AP_SSID);
    display_A.print("IP: ");
    display_A.println(g_ap_ip);
  } else {
    display_A.println("Wifi: disconnected");
    display_A.println("IP: ---");
  }
#else
  display_A.println("Wifi: off");
  display_A.println("IP: ---");
#endif
  // どの経路の値を出しているか。USB は無通信（idle）も区別して出す。
  display_A.print("SRC: ");
  uint8_t src = g_active_source;
#if ENABLE_USB_DMX
  if (src == SRC_USB) {
    display_A.println(g_usb_link ? "USB" : "USB(idle)");
  } else
#endif
  {
    display_A.println(src == SRC_ARTNET ? "Art-Net" : "---");
  }
  display_A.print("Univ:");
  display_A.print(g_universe);
  display_A.print(" Start:");
  display_A.println(g_start_ch);
  display_A.print("IN FPS: ");
  display_A.println(in_fps);
  display_A.print("OUT FPS: ");
  display_A.println(out_fps);
  display_A.display();
}


#if ENABLE_WIFI
// ===== Web Dashboard（core0 で動作） =====
// handleClient() は呼び出しをまたぐ非ブロッキング状態機械なので、Art-Net の
// ドレインと DAC 出力の後に毎ループ 1 回呼んでも受信を止めない。
// ただし enableDelay(false) を必ず設定すること（既定では未接続時に delay(1) が入る）。
WebServer server(80);

static void ipToStr(const IPAddress& ip, char* out, size_t len) {
  snprintf(out, len, "%u.%u.%u.%u", ip[0], ip[1], ip[2], ip[3]);
}

// SSID には " や \ が含まれうるので JSON 用にエスケープする
static void jsonEscape(const char* src, char* out, size_t len) {
  size_t o = 0;
  for (size_t i = 0; src[i] && o + 2 < len; ++i) {
    char c = src[i];
    if (c == '"' || c == '\\') {
      out[o++] = '\\';
      out[o++] = c;
    } else if ((uint8_t)c < 0x20) {
      continue;  // 制御文字は落とす
    } else {
      out[o++] = c;
    }
  }
  out[o] = '\0';
}

static void sendJsonError(int code, const char* message) {
  char buf[128];
  char esc[80];
  jsonEscape(message, esc, sizeof(esc));
  snprintf(buf, sizeof(buf), "{\"error\":\"%s\"}", esc);
  server.send(code, "application/json", buf);
}

void handleRoot() {
  server.sendHeader("Cache-Control", "no-store");
  server.send_P(200, "text/html; charset=utf-8", DASHBOARD_HTML);
}

void handleStatus() {
  char ip_str[16];
  char ap_ip_str[16];
  char ssid_esc[72];
  ipToStr(g_local_ip, ip_str, sizeof(ip_str));
  ipToStr(g_ap_ip, ap_ip_str, sizeof(ap_ip_str));
  jsonEscape(g_config.ssid, ssid_esc, sizeof(ssid_esc));

  char buf[512];
  int n = snprintf(buf, sizeof(buf),
                   "{\"mode\":\"%s\",\"net\":\"%s\",\"ssid\":\"%s\",\"ip\":\"%s\",\"rssi\":%d,"
                   "\"ap\":%s,\"ap_ssid\":\"%s\",\"ap_ip\":\"%s\","
                   "\"universe\":%u,\"start\":%u,\"in_fps\":%d,\"out_fps\":%d,\"ch\":[",
                   g_mode == MODE_USB ? "usb" : "artnet",
                   g_sta_connected ? "sta" : "ap",
                   ssid_esc,
                   g_sta_connected ? ip_str : ap_ip_str,
                   g_sta_connected ? (int)WiFi.RSSI() : 0,
                   g_ap_active ? "true" : "false",
                   AP_SSID,
                   ap_ip_str,
                   (unsigned)g_universe, (unsigned)g_start_ch,
                   in_fps, out_fps);

  for (int i = 0; i < USE_CH_VALUE && n > 0 && (size_t)n < sizeof(buf); i++) {
    n += snprintf(buf + n, sizeof(buf) - n, "%s%u", i ? "," : "", (unsigned)display_ch_data[i]);
  }
  if (n > 0 && (size_t)n < sizeof(buf)) {
    snprintf(buf + n, sizeof(buf) - n, "]}");
  }

  server.sendHeader("Cache-Control", "no-store");
  server.send(200, "application/json", buf);
}

// 開始アドレスの変更。再起動なしで即時反映し、EEPROM にも保存する。
void handleSetDmx() {
  if (!server.hasArg("start")) {
    sendJsonError(400, "start is required");
    return;
  }

  long start = server.arg("start").toInt();
  if (start < 1 || start > MAX_START_CH) {
    char msg[64];
    snprintf(msg, sizeof(msg), "start must be 1-%d", MAX_START_CH);
    sendJsonError(400, msg);
    return;
  }

  applyStartCh((uint16_t)start);  // 保存が失敗しても動作には反映させる
  g_config.start_ch = (uint16_t)start;

  if (!saveConfig()) {
    sendJsonError(500, "eeprom write failed");
    return;
  }
  server.send(200, "application/json", "{\"ok\":true}");
}

// WiFi 認証情報の変更。適用には再接続が必要なので保存後に再起動する。
// パスワードは平文で受け取るが、GET では一切返さない（/api/status に含めない）。
void handleSetWifi() {
  if (!server.hasArg("ssid")) {
    sendJsonError(400, "ssid is required");
    return;
  }

  String ssid = server.arg("ssid");
  String password = server.arg("password");  // 空欄は「変更しない」

  if (ssid.length() == 0 || ssid.length() > sizeof(g_config.ssid) - 1) {
    sendJsonError(400, "ssid must be 1-32 chars");
    return;
  }
  if (password.length() > sizeof(g_config.password) - 1) {
    sendJsonError(400, "password must be 63 chars or less");
    return;
  }

  strncpy(g_config.ssid, ssid.c_str(), sizeof(g_config.ssid) - 1);
  g_config.ssid[sizeof(g_config.ssid) - 1] = '\0';
  if (password.length() > 0) {
    strncpy(g_config.password, password.c_str(), sizeof(g_config.password) - 1);
    g_config.password[sizeof(g_config.password) - 1] = '\0';
  }

  if (!saveConfig()) {
    sendJsonError(500, "eeprom write failed");
    return;
  }

  server.send(200, "application/json", "{\"ok\":true,\"reboot\":true}");
  g_reboot_at = millis() + REBOOT_DELAY_MS;
}

// 設定用 AP の起動 / 停止。停止は AP 経由で操作している端末にレスポンスを
// 返しきれるよう、少し遅らせて実行する。
void handleSetAp() {
  if (!server.hasArg("enable")) {
    sendJsonError(400, "enable is required");
    return;
  }
  bool enable = server.arg("enable").toInt() != 0;

  if (enable) {
    if (!startSetupAp()) {
      sendJsonError(500, "failed to start AP");
      return;
    }
  } else {
    if (g_mode == MODE_USB) {
      // USB モードの AP は設定用の唯一の入口なので停止させない
      sendJsonError(409, "cannot stop AP in USB mode");
      return;
    }
    if (!g_sta_connected) {
      // フォールバック AP は唯一の入口なので停止させない
      sendJsonError(409, "cannot stop AP while not connected to a router");
      return;
    }
    if (g_ap_active) g_ap_stop_at = millis() + AP_STOP_DELAY_MS;
  }

  char ip_str[16];
  ipToStr(g_ap_ip, ip_str, sizeof(ip_str));
  char buf[96];
  snprintf(buf, sizeof(buf), "{\"ok\":true,\"ap\":%s,\"ap_ip\":\"%s\"}",
           enable ? "true" : "false", ip_str);
  server.send(200, "application/json", buf);
}

void handleReboot() {
  server.send(200, "application/json", "{\"ok\":true,\"reboot\":true}");
  g_reboot_at = millis() + REBOOT_DELAY_MS;
}

void handleNotFound() {
  sendJsonError(404, "not found");
}

void setupWebServer() {
  server.on("/", HTTP_GET, handleRoot);
  server.on("/api/status", HTTP_GET, handleStatus);
  server.on("/api/dmx", HTTP_POST, handleSetDmx);
  server.on("/api/wifi", HTTP_POST, handleSetWifi);
  server.on("/api/ap", HTTP_POST, handleSetAp);
  server.on("/api/reboot", HTTP_POST, handleReboot);
  server.onNotFound(handleNotFound);
  server.enableDelay(false);  // 未接続時の delay(1) を無効化（loop の周期を落とさない）
  server.begin();
}
#endif  // ENABLE_WIFI

// ===== Core0: 受信 / DAC 出力 =====
void setup() {
  Serial.begin(115200);  // USB CDC なのでボーレートは名目値（実効は USB の速度）
#if MODE_SWITCH_ACTIVE
  // モードは起動シーケンスそのものを変えるので、何よりも先に確定させる
  pinMode(MODE_SWITCH_PIN, INPUT_PULLUP);
  delay(1);  // 内部プルアップが立ち上がるまでの猶予
  g_mode = readModeSwitch();
#endif
  Wire.begin();
  Wire.setClock(I2C_DAC_CLOCK);
  // タイムアウト + バス自動復旧。これが無いと 1 転送あたり 1 秒ブロックし、
  // 一度バスが固まると二度と戻らない（既定は timeout=1000ms / reset=false）。
  Wire.setTimeout(I2C_DAC_TIMEOUT_MS, true);
  Wire1.setSDA(I2C1_SDA);
  Wire1.setSCL(I2C1_SCL);
  Wire1.begin();
  Wire1.setClock(I2C_OLED_CLOCK);
  Wire1.setTimeout(I2C_OLED_TIMEOUT_MS, true);

  if (!display_A.begin(SSD1306_SWITCHCAPVCC, OLED_A_ADDRESS) || !display_B.begin(SSD1306_SWITCHCAPVCC, OLED_B_ADDRESS)) {
    while (true) {}
  }
  applyDisplayDefaults();
  display_A.clearDisplay();
  display_A.display();
  display_B.clearDisplay();
  display_B.println("Waiting for DMX...");
  display_B.display();

  // EEPROM に保存された設定を復元（無ければ secrets.h / #define の工場出荷値）
  bool cfg_restored = loadConfig();
  g_universe = g_config.universe;
  g_start_ch = g_config.start_ch;
  appendStartupLog(cfg_restored ? "Config: restored." : "Config: defaults.");
  appendStartupLog(g_mode == MODE_USB ? "Mode: USB-DMX" : "Mode: Art-Net");

  configurateDAC();

#if ENABLE_USB_DMX
  appendStartupLog("USB DMX ready.");
  hostLog("USB DMX ready.");
#endif

#if ENABLE_WIFI
  // Art-Net(UDP ブロードキャスト)を modem sleep で取りこぼさないよう省電力を
  // 無効化する（WiFi を上げる前に設定する必要がある）
  WiFi.noLowPowerMode();

  if (g_mode == MODE_ARTNET) {
    WiFi.mode(WIFI_STA);
    // STA 接続を数回試す。無限リトライにすると、間違った SSID を保存した時点で
    // 復旧手段が無くなるので、駄目なら AP にフォールバックして起動を続ける。
    for (uint8_t attempt = 0; attempt < WIFI_MAX_ATTEMPTS; ++attempt) {
      if (connectToWifi()) break;
      if (attempt + 1 < WIFI_MAX_ATTEMPTS) appendStartupLog("Retrying WiFi...");
    }
    g_sta_connected = (WiFi.status() == WL_CONNECTED && WiFi.localIP() != IPAddress(0, 0, 0, 0));
  }
  // USB モードは STA を一切試さない。ルーターの有無に関係なく即座に設定用 AP を
  // 上げる（DMX は USB から来るので、WiFi は設定のためだけに使う）。

  if (g_sta_connected) {
    g_local_ip = WiFi.localIP();  // core1 表示用にキャッシュ（以降 WiFi は core0 専有）
    artnet.setArtDmxCallback(onDmxFrame);
    artnet.begin();
  } else {
    // USB モードでは常設、Art-Net モードでは接続失敗時のフォールバック。
    // どちらも設定に入れる唯一の入口なので、以後 AP は落とさない。
    appendStartupLog(g_mode == MODE_USB ? "Setup AP:" : "AP fallback:");
    if (startSetupAp()) {
      appendStartupLog(AP_SSID);
      appendStartupLog("PASS:" AP_PASSWORD);
      String ap_ip_text = g_ap_ip.toString();
      appendStartupLog(ap_ip_text.c_str());
    } else {
      appendStartupLog("AP start FAILED.");
    }
  }

  setupWebServer();
  appendStartupLog("Web ready.");
#endif

  // ここから core1 が OLED 描画を開始してよい（core0 はもう Wire1 に触れない）
  g_render_enabled = true;
}

void loop() {
  // core0: 受信ドレイン → DAC 出力 → ストロボ → FPS。
  // OLED 描画は一切行わない（受信をブロックしないため core1 へ分離）。
#if ENABLE_WIFI
  // 受信キューに溜まったフレームを毎回すべて処理し、最新フレームへ追いつかせる。
  // arduino-pico の UDP 受信キューは ~4 パケットと浅く、ブロックすると溢れて破棄される。
  if (g_sta_connected) {
    while (artnet.read() != 0) {
    }
  }
#endif

#if ENABLE_USB_DMX
  pollUsbSerial();  // USB CDC の受信バッファを読み切る（ブロックしない）
#endif

  outDAC();  // 受信直後に最新値を出力（delay 無し＝ストロボの時間分解能が高い）

#if ENABLE_WIFI
  // Art-Net より後に置く。非ブロッキングなのでクライアントが居なければ即 return
  server.handleClient();

#if MODE_SWITCH_ACTIVE
  serviceModeSwitch();  // スイッチが動いていたら再起動を予約する
#endif
  serviceSetupAp();  // 設定用 AP の遅延停止 / 無操作タイムアウト

  // 予約された再起動（レスポンス送出 / モード確定の猶予を置いてから実行）
  if (g_reboot_at != 0 && (int32_t)(millis() - g_reboot_at) >= 0) {
    rp2040.reboot();
  }
#endif

  unsigned long now = millis();
  if (now - lastFpsTime >= 1000) {
    uint32_t in_now = in_frameCount;
    uint32_t out_now = out_frameCount;
    in_fps = (int)(in_now - last_in_frameCount);
    out_fps = (int)(out_now - last_out_frameCount);
    last_in_frameCount = in_now;
    last_out_frameCount = out_now;
    lastFpsTime = now;
#if ENABLE_USB_DMX
    // ホストが話しかけてきた後だけ流す（無関係なターミナルにゴミを送らない）
    if (g_host_seen) sendStatus();
#endif
  }
}

// ===== Core1: OLED 描画専用 =====
void setup1() {
  // core1 の初期化が必要な場合はここへ
}

void loop1() {
  // OLED 描画のみ。低速（全画面 ~23ms）でも core0 の受信には一切影響しない。
  if (!g_render_enabled) {
    delay(5);  // setup() 完了までは Wire1 に触れない（起動ログとの競合回避）
    return;
  }

  unsigned long now = millis();

  // ----- OLED ウォッチドッグ -----
  // (1) 直前の描画で I2C がタイムアウトした → 即復旧
  // (2) 無症状に見えて実は無応答、という例に備え定期的に ACK も確認する
  static unsigned long lastRecoverTry = 0;
  static unsigned long lastHealthCheck = 0;
  static bool oled_fault = false;  // 復旧するまで立てっぱなし（間隔制限で握り潰さない）

  if (Wire1.getTimeoutFlag()) {
    Wire1.clearTimeoutFlag();
    oled_fault = true;
  }
  if (!oled_fault && now - lastHealthCheck >= OLED_HEALTH_INTERVAL_MS) {
    lastHealthCheck = now;
    if (!oledAlive(OLED_A_ADDRESS) || !oledAlive(OLED_B_ADDRESS)) {
      oled_fault = true;
    }
  }
  if (oled_fault) {
    if (now - lastRecoverTry >= OLED_RECOVER_INTERVAL_MS) {
      lastRecoverTry = now;
      oled_fault = false;
      recoverDisplays();
    }
    delay(5);
    return;  // 復旧待ち／復旧直後のこの回は描画しない
  }

  static unsigned long lastDmxDisplay = 0;
  if (now - lastDmxDisplay >= 200) {  // 値表示 約5Hz
    updateDmxDisplay();
    lastDmxDisplay = now;
  }

  // 情報表示は 1Hz。ただしボタン操作や AP の起動 / 停止で core0 が
  // g_info_version を進めたら即座に描き直す（1 秒待たせると反応が鈍く見える）。
  static unsigned long lastInfoDisplay = 0;
  static uint32_t lastInfoVersion = 0;
  uint32_t info_version = g_info_version;
  if (now - lastInfoDisplay >= 1000 || info_version != lastInfoVersion) {
    updateInfo();
    lastInfoVersion = info_version;
    lastInfoDisplay = now;
  }

  delay(5);
}
