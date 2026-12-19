#include "app.h"
#include <Adafruit_GFX.h>
#include <Adafruit_SSD1306.h>
#include "oled.h"
#include "img-bitmap.h"

static Adafruit_SSD1306 display_A(SCREEN_A_WIDTH, SCREEN_A_HEIGHT, &Wire1, OLED_A_RESET);
static Adafruit_SSD1306 display_B(SCREEN_B_WIDTH, SCREEN_B_HEIGHT, &Wire1, OLED_B_RESET);

static const uint8_t STARTUP_LOG_ROWS = 6;
static const uint8_t STARTUP_LOG_COLS = 22;
static char startupLog[STARTUP_LOG_ROWS][STARTUP_LOG_COLS];
static uint8_t startupLogCount = 0;

static uint32_t last_display_version = 0;

// core1 に即時再描画を要求するカウンタ。AP の起動 / 停止の反応が 1Hz 待ちに
// ならないよう、状態が変わったら core0 がこれを進める。
static volatile uint32_t g_info_version = 0;

void requestDisplayRefresh() {
  g_info_version++;
}

static void applyDisplayDefaults();

bool beginDisplays() {
  Wire1.setSDA(I2C1_SDA);
  Wire1.setSCL(I2C1_SCL);
  Wire1.begin();
  Wire1.setClock(I2C_OLED_CLOCK);
  Wire1.setTimeout(I2C_OLED_TIMEOUT_MS, true);

  if (!display_A.begin(SSD1306_SWITCHCAPVCC, OLED_A_ADDRESS) ||
      !display_B.begin(SSD1306_SWITCHCAPVCC, OLED_B_ADDRESS)) {
    return false;
  }

  applyDisplayDefaults();
  display_A.clearDisplay();
  display_A.display();
  return true;
}

static void showImageOnDisplayB(const uint8_t* rle_data, size_t rle_len) {
  display_B.clearDisplay();
  drawRLEBitmap(display_B, rle_data, rle_len);
  display_B.display();
}

static void renderStartupLog() {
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

void showModeBootDisplay() {
  if (g_mode == MODE_USB) {
    showImageOnDisplayB(rle_usb_mode, sizeof(rle_usb_mode));
  } else {
    showImageOnDisplayB(rle_artnet_connecting, sizeof(rle_artnet_connecting));
  }
}

void showArtNetReadyDisplay() {
  showImageOnDisplayB(rle_artnet_mode, sizeof(rle_artnet_mode));
}

void showDacErrorDisplay() {
  showImageOnDisplayB(rle_dac_error, sizeof(rle_dac_error));
}

// ===== OLED の異常検出と復旧 =====
static void applyDisplayDefaults() {
  display_A.setTextSize(1);
  display_A.setTextColor(SSD1306_WHITE);
  display_B.setTextSize(1);
  display_B.setTextColor(SSD1306_WHITE);
}

// 0 バイト書き込み = アドレスプローブ。ACK が返れば生きている。
static bool oledAlive(uint8_t addr) {
  Wire1.beginTransmission(addr);
  return Wire1.endTransmission() == 0;
}

static void recoverDisplays() {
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

static void updateDmxDisplay() {
#if ENABLE_WIFI
  // Art-Net モードで WiFi が切断中（かつ設定用 AP モードではない）場合
  static bool was_connecting_shown = false;
  if (g_mode == MODE_ARTNET && !g_sta_connected && !g_ap_active) {
    if (!was_connecting_shown) {
      // 画面BにConnecting画像を表示（1回だけ描画してちらつきを防ぐ）
      showImageOnDisplayB(rle_artnet_connecting, sizeof(rle_artnet_connecting));
      was_connecting_shown = true;
      // 復旧直後に必ずDMX値を全画面再描画させるための細工
      last_display_version = dmx_display_version - 1;
    }
    return; // 再接続中はDMX値の描画処理へ進まずスキップする
  }
  was_connecting_shown = false;
#endif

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

#if ENABLE_WIFI
// Art-Net モードで STA に失敗したときの専用画面。Art-Net が来ない以上 FPS を
// 出しても意味がないので、復旧に必要な情報だけを大きく出す。
static void renderApInfo() {
  display_A.clearDisplay();
  display_A.setCursor(0, 0);
  display_A.println("WiFi Failed. AP Only.");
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
  display_A.display();
  showImageOnDisplayB(rle_setup_mode, sizeof(rle_setup_mode));
}
#endif  // ENABLE_WIFI

static void updateInfo() {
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

// OLED 描画と監視は core1 専用。Wire1 は core0 の setup() 完了後だけ使う。
void serviceDisplays() {
  if (!g_render_enabled) {
    delay(5);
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
