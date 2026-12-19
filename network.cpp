#include "app.h"
#include <WebServer.h>
#include <ArtnetWifi.h>
#include "dashboard_html.h"

#if ENABLE_WIFI
// ===== ArtNet =====
#define HOSTNAME "LightCtrl"
#define WIFI_MAX_ATTEMPTS 3               // 起動時の STA 接続試行回数

static ArtnetWifi artnet;

// ===== ネットワーク状態（core0 が更新、core1 は表示用に読むだけ） =====
IPAddress g_local_ip;
IPAddress g_ap_ip;
volatile bool g_sta_connected = false;  // ルーターに STA 接続できているか
volatile bool g_ap_active = false;      // 設定用 AP が起動中か

static volatile uint32_t g_ap_idle_since = 0;
static volatile uint32_t g_ap_stop_at = 0;  // 0 = 予約なし

// 再起動の予約。HTTP レスポンスを送り切ってから、あるいはモード切替を確定して
// から loop で実行する。
#define REBOOT_DELAY_MS 1500
static volatile uint32_t g_reboot_at = 0;  // 0 = 予約なし

// ===== Connect to Wifi =====
static bool connectToWifi(void) {
  bool connected = true;
  int attempts = 0;

  appendStartupLog("WiFi Connecting...");
  hostLog("WiFi Connecting...");

  WiFi.disconnect();
  delay(1000);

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
#define AP_STOP_DELAY_MS 1000             // 停止要求元へレスポンスを返す猶予
#define SETUP_AP_IDLE_TIMEOUT_MS 600000UL // AP に誰も繋いでいない状態が続いたら自動停止

static bool startSetupAp() {
  g_ap_stop_at = 0;
  g_ap_idle_since = millis();
  if (g_ap_active) return true;

  if (!WiFi.softAP(AP_SSID, AP_PASSWORD)) {
    hostLog("softAP failed");
    return false;
  }
  g_ap_ip = WiFi.softAPIP();
  g_ap_active = true;
  requestDisplayRefresh();  // Web 経由で起動した場合も OLED を即座に切り替える
  String ap_ip_text = g_ap_ip.toString();
  hostLogf("Setup AP started: %s", ap_ip_text.c_str());
  return true;
}

static void stopSetupAp() {
  g_ap_stop_at = 0;
  if (!g_ap_active) return;

  WiFi.softAPdisconnect();
  g_ap_active = false;
  g_ap_ip = IPAddress(0, 0, 0, 0);
  requestDisplayRefresh();
  hostLog("Setup AP stopped");
}

// AP に誰も繋いでいない時間が続いたら自動で落とす（本番中に電波を占有しないため）。
// USB モードの AP と、STA が繋がっていない＝フォールバック AP は唯一の入口なので
// 絶対に落とさない。
static void serviceSetupAp() {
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
static void serviceModeSwitch() {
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

// ===== Web Dashboard（core0 で動作） =====
// handleClient() は呼び出しをまたぐ非ブロッキング状態機械なので、Art-Net の
// ドレインと DAC 出力の後に毎ループ 1 回呼んでも受信を止めない。
// ただし enableDelay(false) を必ず設定すること（既定では未接続時に delay(1) が入る）。
static WebServer server(80);

static void ipToStr(const IPAddress& ip, char* out, size_t len) {
  snprintf(out, len, "%u.%u.%u.%u", ip[0], ip[1], ip[2], ip[3]);
}

// 文字列全体が 10 進整数で、指定範囲に収まる場合だけ受理する。
static bool parseUnsignedDecimal(const String& text, uint32_t max_value, uint32_t& result) {
  const size_t len = text.length();
  if (len == 0) return false;

  uint32_t value = 0;
  for (size_t i = 0; i < len; ++i) {
    const char c = text.charAt(i);
    if (c < '0' || c > '9') return false;

    const uint32_t digit = (uint32_t)(c - '0');
    if (value > max_value / 10 ||
        (value == max_value / 10 && digit > max_value % 10)) {
      return false;
    }
    value = value * 10 + digit;
  }

  result = value;
  return true;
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

static void handleRoot() {
  server.sendHeader("Cache-Control", "no-store");
  server.send_P(200, "text/html; charset=utf-8", DASHBOARD_HTML);
}

static void handleStatus() {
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

// 開始アドレスとユニバースの変更。再起動なしで即時反映し、EEPROM にも保存する。
static void handleSetDmx() {
  if (!server.hasArg("start") || !server.hasArg("universe")) {
    sendJsonError(400, "universe and start are required");
    return;
  }

  uint32_t universe = 0;
  uint32_t start = 0;
  if (!parseUnsignedDecimal(server.arg("universe"), 32767, universe)) {
    sendJsonError(400, "universe must be an integer in range 0-32767");
    return;
  }
  if (!parseUnsignedDecimal(server.arg("start"), MAX_START_CH, start) || start == 0) {
    char msg[64];
    snprintf(msg, sizeof(msg), "start must be an integer in range 1-%d", MAX_START_CH);
    sendJsonError(400, msg);
    return;
  }

  AppConfig next = g_config;
  next.universe = (uint16_t)universe;
  next.start_ch = (uint16_t)start;
  if (!saveConfig(next)) {
    sendJsonError(500, "eeprom write failed");
    return;
  }

  g_universe = (uint16_t)universe;
  applyStartCh((uint16_t)start);  // 保存成功後に動作へ反映
  server.send(200, "application/json", "{\"ok\":true}");
}

// WiFi 認証情報の変更。適用には再接続が必要なので保存後に再起動する。
// パスワードは平文で受け取るが、GET では一切返さない（/api/status に含めない）。
static void handleSetWifi() {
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

  AppConfig next = g_config;
  strncpy(next.ssid, ssid.c_str(), sizeof(next.ssid) - 1);
  next.ssid[sizeof(next.ssid) - 1] = '\0';
  if (password.length() > 0) {
    strncpy(next.password, password.c_str(), sizeof(next.password) - 1);
    next.password[sizeof(next.password) - 1] = '\0';
  }

  if (!saveConfig(next)) {
    sendJsonError(500, "eeprom write failed");
    return;
  }

  server.send(200, "application/json", "{\"ok\":true,\"reboot\":true}");
  g_reboot_at = millis() + REBOOT_DELAY_MS;
}

// 設定用 AP の起動 / 停止。停止は AP 経由で操作している端末にレスポンスを
// 返しきれるよう、少し遅らせて実行する。
static void handleSetAp() {
  if (!server.hasArg("enable")) {
    sendJsonError(400, "enable is required");
    return;
  }
  uint32_t enable_value = 0;
  if (!parseUnsignedDecimal(server.arg("enable"), 1, enable_value)) {
    sendJsonError(400, "enable must be 0 or 1");
    return;
  }
  const bool enable = enable_value == 1;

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

static void handleReboot() {
  server.send(200, "application/json", "{\"ok\":true,\"reboot\":true}");
  g_reboot_at = millis() + REBOOT_DELAY_MS;
}

static void handleNotFound() {
  sendJsonError(404, "not found");
}

static void setupWebServer() {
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

static void serviceWebServer() {
  server.handleClient();
}

void beginNetwork() {
  // Art-Net(UDP ブロードキャスト)を modem sleep で取りこぼさないよう省電力を
  // 無効化する（WiFi を上げる前に設定する必要がある）
  if (g_mode == MODE_ARTNET) {
    WiFi.mode(WIFI_STA);
    WiFi.noLowPowerMode();
    WiFi.setHostname(HOSTNAME);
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
    showArtNetReadyDisplay();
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
}

// core0 の loop 先頭で Art-Net の受信キューを空にする。
void serviceArtNet() {
  if (g_mode != MODE_ARTNET) return;

  static uint32_t last_wifi_check = 0;
  if (millis() - last_wifi_check >= 1000) {
    last_wifi_check = millis();
    bool current_sta = (WiFi.status() == WL_CONNECTED && WiFi.localIP() != IPAddress(0, 0, 0, 0));
    if (g_sta_connected != current_sta) {
      g_sta_connected = current_sta;
      g_local_ip = current_sta ? WiFi.localIP() : IPAddress(0, 0, 0, 0);
      requestDisplayRefresh();  // 画面の IP 表示などを即時更新

      if (current_sta) {
        artnet.begin();
      }
    }

    if (!current_sta) {
      static uint32_t last_reconnect_attempt = 0;
      if (millis() - last_reconnect_attempt >= 10000) {
        last_reconnect_attempt = millis();
        WiFi.disconnect();
        WiFi.begin(g_config.ssid, g_config.password);
      }
    }
  }

  if (g_sta_connected) {
    while (artnet.read() != 0) {
    }
  }
}

// DAC 出力後のネットワーク後処理。すべて非ブロッキング。
void serviceNetwork() {
  serviceWebServer();

#if MODE_SWITCH_ACTIVE
  serviceModeSwitch();  // スイッチが動いていたら再起動を予約する
#endif
  serviceSetupAp();  // 設定用 AP の遅延停止 / 無操作タイムアウト

  // 予約された再起動（レスポンス送出 / モード確定の猶予を置いてから実行）
  if (g_reboot_at != 0 && (int32_t)(millis() - g_reboot_at) >= 0) {
    rp2040.reboot();
  }
}
#endif  // ENABLE_WIFI
