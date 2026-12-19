#pragma once

#include <Arduino.h>
#include <Wire.h>
#include <EEPROM.h>
#include "project_config.h"

#if ENABLE_WIFI
#include <WiFi.h>

// 設定用アクセスポイント。CYW43439 はシングルラジオなので AP を上げると
// STA 側と電波を共有し、Art-Net の受信ジッタとロスが増える。常時起動はしない。
#define AP_SSID "LightCtrl-Setup"
#define AP_PASSWORD "lightctrl"  // WPA2 は 8 文字以上が必要

// core0 が更新し、core1 は表示用に読むだけ。
extern IPAddress g_local_ip;
extern IPAddress g_ap_ip;
extern volatile bool g_sta_connected;
extern volatile bool g_ap_active;
#endif

// ===== I2C =====
#define I2C1_SDA 2
#define I2C1_SCL 3
#define I2C_DAC_CLOCK 100000
#define I2C_OLED_CLOCK 400000
#define I2C_DAC_TIMEOUT_MS 5
#define I2C_OLED_TIMEOUT_MS 15
#define OLED_RECOVER_INTERVAL_MS 500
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

// ===== DAC =====
#define DAC_A_ADDRESS 0x58
#define DAC_B_ADDRESS 0x59
#define DAC_C_ADDRESS 0x5a
#define DAC_D_ADDRESS 0x5b
#define DAC_E_ADDRESS 0x5c

// ===== DMX Data =====
#define DEFAULT_UNIVERSE 0
#define DEFAULT_START_CH 1
#define USE_CH_VALUE 11
#define STROBE_CH 11

// 開始アドレスの上限：USE_CH_VALUE 分が 512ch に収まる範囲
#define MAX_START_CH (512 - USE_CH_VALUE + 1)  // = 502

// ===== 運転モード =====
// MODE_USB    … DMX は USB シリアル。設定用 AP を常時起動して設定を受け付ける。
// MODE_ARTNET … DMX は Art-Net。STA 接続に失敗したときだけ AP へフォールバック。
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

// ===== モード切替スイッチ =====
// GND との間に SPST トグルスイッチを入れる（内部プルアップ）。
//   OPEN   (HIGH) = MODE_USB
//   CLOSED (LOW)  = MODE_ARTNET
// スイッチ未実装の基板はプルアップで HIGH＝USB モードになる。起動時に WiFi を
// 待たず、AP から設定に入れる側をデフォルトにしてある。
// GP2/GP3 は Wire1、GP4/GP5 は Wire が使うので避けること。
#define MODE_SWITCH_PIN 14
// この時間だけ同じ位置で安定したらモード変更とみなす[ms]。変更は再起動を伴うので、
// ボタンのデバウンス（数十 ms）より長く取り、接点のばたつきで再起動させない。
#define MODE_SWITCH_STABLE_MS 500

// DMX 受信 LED（GP15 → 抵抗 → LED → GND）。core0 のみで更新する。
#define DMX_LED_PIN 15
#define DMX_LED_TIMEOUT_MS 2000UL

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

// ===== 共有する実行時状態 =====
extern AppConfig g_config;

extern volatile uint16_t g_universe;
extern volatile uint16_t g_start_ch;
extern volatile uint8_t light_ch_data[USE_CH_VALUE];
extern volatile uint8_t display_ch_data[USE_CH_VALUE];
extern volatile uint32_t dmx_display_version;
extern volatile uint32_t in_frameCount;
extern volatile uint32_t out_frameCount;
extern volatile int in_fps;
extern volatile int out_fps;
extern volatile uint8_t g_mode;
extern volatile bool g_render_enabled;
extern volatile bool strobe_gate;

// ===== モジュール API =====
// config.cpp
bool loadConfig();
bool saveConfig(const AppConfig& source);
void applyStartCh(uint16_t start_ch);

// display.cpp
bool beginDisplays();
void serviceDisplays();
void appendStartupLog(const char* text);
void showModeBootDisplay();
void showArtNetReadyDisplay();
void showDacErrorDisplay();
void requestDisplayRefresh();

// dmx_input.cpp
void applyDmxValues(const uint8_t* values);
void noteDmxReception();
void serviceDmxLed();
#if ENABLE_WIFI
void onDmxFrame(uint16_t universe_in, uint16_t length, uint8_t sequence, uint8_t* data);
#endif

// dac_output.cpp
void configurateDAC();
void outDAC();
void resetDacOutputCache();

// usb_dmx.cpp
void hostLog(const char* text);
void hostLogf(const char* fmt, ...) __attribute__((format(printf, 1, 2)));
#if ENABLE_USB_DMX
void pollUsbSerial();
void serviceUsbStatus();
#endif

// network.cpp
#if ENABLE_WIFI
uint8_t readModeSwitch();
void beginNetwork();
void serviceArtNet();
void serviceNetwork();
#endif
