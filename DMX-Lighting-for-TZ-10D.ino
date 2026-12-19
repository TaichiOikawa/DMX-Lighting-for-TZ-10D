#include "app.h"

// core0 が setup() で確定させ、以降は読むだけ（core1 は表示に使う）。
volatile uint8_t g_mode = MODE_DEFAULT;

// core1 の OLED 描画可否。core0 の setup() 完了後に true 化（起動時の Wire1 競合回避）
volatile bool g_render_enabled = false;

// ===== fps Data =====
static unsigned long lastFpsTime = 0;
static uint32_t last_in_frameCount = 0;
static uint32_t last_out_frameCount = 0;
volatile int in_fps = 0;
volatile int out_fps = 0;

// ===== Core0: 受信 / DAC 出力 =====
void setup() {
  Serial.begin(115200);  // USB CDC なのでボーレートは名目値（実効は USB の速度）
#if MODE_SWITCH_ACTIVE
  // モードは起動シーケンスそのものを変えるので、何よりも先に確定させる
  pinMode(MODE_SWITCH_PIN, INPUT_PULLUP);
  delay(1);  // 内部プルアップが立ち上がるまでの猶予
  g_mode = readModeSwitch();
#endif
  pinMode(DMX_LED_PIN, OUTPUT);
  digitalWrite(DMX_LED_PIN, LOW);

  // OLED の I2C バスを初期化し、両方のパネルが応答するまで待つ。
  if (!beginDisplays()) {
    while (true) {}
  }
  showModeBootDisplay();

  // EEPROM に保存された設定を復元（無ければ secrets.h / #define の工場出荷値）
  bool cfg_restored = loadConfig();
  g_universe = g_config.universe;
  g_start_ch = g_config.start_ch;
  appendStartupLog(cfg_restored ? "Config: restored." : "Config: defaults.");
  appendStartupLog(g_mode == MODE_USB ? "Mode: USB-DMX" : "Mode: Art-Net");

  configurateDAC();

  showModeBootDisplay();

#if ENABLE_USB_DMX
  appendStartupLog("USB DMX ready.");
  hostLog("USB DMX ready.");
#endif

#if ENABLE_WIFI
  beginNetwork();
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
  serviceArtNet();
#endif

#if ENABLE_USB_DMX
  pollUsbSerial();  // USB CDC の受信バッファを読み切る（ブロックしない）
#endif

  outDAC();  // 受信直後に最新値を出力（delay 無し＝ストロボの時間分解能が高い）

#if ENABLE_WIFI
  // Art-Net より後に置く。非ブロッキングなのでクライアントが居なければ即 return
  serviceNetwork();
#endif

  serviceDmxLed();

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
    serviceUsbStatus();
#endif
  }
}

// ===== Core1: OLED 描画専用 =====
void setup1() {
  // core1 の初期化が必要な場合はここへ
}

void loop1() {
  serviceDisplays();
}
