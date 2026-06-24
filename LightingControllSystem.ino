#include <WiFi.h>
#include <Wire.h>
#include <ArtnetWifi.h>
#include <Adafruit_GFX.h>
#include <Adafruit_SSD1306.h>
#include "DFRobot_GP8403.h"

// ===== WiFi =====
const char* SSID = "HOKUTOSAI-SYSTEM";
const char* PASSWORD = "vaundy0910";

// ===== ArtNet =====
ArtnetWifi artnet;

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

// ===== DMX Data =====
#define UNIVERSE 0
#define START_CH 1
#define USE_CH_VALUE 11
#define STROBE_CH 11

volatile uint8_t light_ch_data[USE_CH_VALUE];
uint16_t output_dac_data[USE_CH_VALUE];
uint8_t display_ch_data[USE_CH_VALUE];

// ===== Strobe =====
volatile bool strobe_gate = true;  // true=出力ON, false=出力OFF
volatile uint32_t dmx_display_version = 0;
uint32_t last_display_version = 0;

// ===== fps Data =====
unsigned long lastFpsTime = 0;
volatile uint32_t in_frameCount = 0;
volatile uint32_t out_frameCount = 0;
int in_fps = 0;
int out_fps = 0;

void updateInfo();
void updateDmxDisplay();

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
      Serial.printf("%s initialized\n", label);
      return true;
    }
    Serial.printf("%s init retry %d/%d\n", label, attempt, DAC_INIT_MAX_RETRIES);
    delay(DAC_INIT_RETRY_DELAY_MS);
  }

  Serial.printf("%s init failed\n", label);
  return false;
}

// ===== Connect to Wifi =====
bool connectToWifi(void) {
  bool connected = true;
  int attempts = 0;

  appendStartupLog("WiFi Connecting...");
  Serial.print("WiFi Connecting...");
  WiFi.begin(SSID, PASSWORD);

  while (WiFi.status() != WL_CONNECTED) {
    delay(250);
    Serial.print(".");
    if (attempts > 10) {
      connected = false;
      break;
    }
    attempts++;
  }

  if (connected) {
    Serial.print("Connected to ");
    Serial.println(SSID);
    Serial.print("IP: ");
    Serial.println(IPAddress(WiFi.localIP()));
    appendStartupLog("Connected to ");
    appendStartupLog(SSID);
    appendStartupLog("IP: ");
    String ipText = IPAddress(WiFi.localIP()).toString();
    appendStartupLog(ipText.c_str());
  } else {
    Serial.println("Connection Failed.");
    appendStartupLog("Connection Failed.");
    delay(3000);
  }

  return connected;
}

// ===== Setup DAC =====
void configurateDAC() {
  appendStartupLog("DAC setup...");
  Serial.println("DAC setup...");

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
  Serial.println("DAC setup completed.");
}

// ===== ArtNet Callback =====
void onDmxFrame(uint16_t universe_in, uint16_t length, uint8_t sequence, uint8_t* data) {
  if (universe_in != UNIVERSE) return;

  in_frameCount++;

  for (int i = 0; i < length; i++) {
    int index = i - (START_CH - 1);
    if (index >= 0 && index < USE_CH_VALUE) {
      light_ch_data[index] = data[i];
    }
  }
  for (int i = 0; i < USE_CH_VALUE; i++) {
    display_ch_data[i] = light_ch_data[i];
  }
  dmx_display_version++;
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

  display_B.clearDisplay();
  display_B.setCursor(0, 0);

  const int cols = 5;
  for (int row = 0; row < USE_CH_VALUE; row += cols) {
    for (int col = 0; col < cols; col++) {
      int i = row + col;
      if (i < USE_CH_VALUE) {
        int ch = START_CH + i;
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

// ===== Strobe Timer (core1で呼ぶ) =====
void updateStrobe() {
  uint8_t strobe_val = light_ch_data[STROBE_CH - 1];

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

  updateStrobe();

  uint8_t local_data[USE_CH_VALUE - 1];  // ch1~10のみ
  for (int i = 0; i < USE_CH_VALUE - 1; i++) {
    local_data[i] = light_ch_data[i];
  }

  for (int i = 0; i < USE_CH_VALUE - 1; i++) {
    output_dac_data[i] = strobe_gate
                           ? (uint16_t)(local_data[i] * (10000.0 / 255.0))
                           : 0;
  }

  dac_A.setDACOutVoltage(output_dac_data[0], 0);
  dac_A.setDACOutVoltage(output_dac_data[1], 1);
  dac_B.setDACOutVoltage(output_dac_data[2], 0);
  dac_B.setDACOutVoltage(output_dac_data[3], 1);
  dac_C.setDACOutVoltage(output_dac_data[4], 0);
  dac_C.setDACOutVoltage(output_dac_data[5], 1);
  dac_D.setDACOutVoltage(output_dac_data[6], 0);
  dac_D.setDACOutVoltage(output_dac_data[7], 1);
  dac_E.setDACOutVoltage(output_dac_data[8], 0);
  dac_E.setDACOutVoltage(output_dac_data[9], 1);
}

void updateInfo() {
  display_A.clearDisplay();
  display_A.setCursor(0, 0);
  display_A.print("Wifi: ");
  display_A.println(SSID);
  display_A.print("IP: ");
  display_A.println(WiFi.localIP());
  display_A.println();
  display_A.print("DMX Univ: ");
  display_A.println(UNIVERSE);
  display_A.print("DMX Ch: ");
  display_A.println(USE_CH_VALUE);
  display_A.println();
  display_A.print("IN FPS: ");
  display_A.println(in_fps);
  display_A.print("OUT FPS: ");
  display_A.println(out_fps);
  display_A.display();
}


// ===== Core0: WiFi / ArtNet =====
void setup() {
  Serial.begin(115200);
  Wire.begin();
  Wire1.setSDA(2);
  Wire1.setSCL(3);
  Wire1.begin();

  if (!display_A.begin(SSD1306_SWITCHCAPVCC, OLED_A_ADDRESS) || !display_B.begin(SSD1306_SWITCHCAPVCC, OLED_B_ADDRESS)) {
    while (true) {}
  }
  display_A.clearDisplay();
  display_A.setTextSize(1);
  display_A.setTextColor(SSD1306_WHITE);
  display_A.display();
  display_B.clearDisplay();
  display_B.setTextSize(1);
  display_B.setTextColor(SSD1306_WHITE);
  display_B.println("Waiting for DMX...");
  display_B.display();

  configurateDAC();
  delay(1000);
  while (!connectToWifi()) {}

  artnet.setArtDmxCallback(onDmxFrame);
  artnet.begin();
}

void loop() {
  // core0: ArtNet受信 + FPSカウント
  artnet.read();
  updateDmxDisplay();

  unsigned long now = millis();
  if (now - lastFpsTime >= 1000) {
    in_fps = in_frameCount;
    out_fps = out_frameCount;
    in_frameCount = 0;
    out_frameCount = 0;
    lastFpsTime = now;
    updateInfo();
  }
}

// ===== Core1: DAC出力 =====
void setup1() {
  // core1の初期化が必要な場合はここへ
}

void loop1() {
  outDAC();
  delay(10);  // ~100Hz出力サイクル
}
