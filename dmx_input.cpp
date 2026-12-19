#include "app.h"

// 実行時パラメータ。書き手は core0（受信経路 / Web ハンドラ）、
// 読み手は core0 と core1（表示）。表示側は tearing 許容なので mutex は不要。
volatile uint16_t g_universe = DEFAULT_UNIVERSE;
volatile uint16_t g_start_ch = DEFAULT_START_CH;

volatile uint8_t light_ch_data[USE_CH_VALUE];    // core0 専有（受信で書き / outDAC 読み）
volatile uint8_t display_ch_data[USE_CH_VALUE];  // core0 書き → core1 表示（tearing 許容）

volatile uint32_t dmx_display_version = 0;
volatile uint32_t in_frameCount = 0;

static bool dmx_led_on = false;
static uint32_t dmx_led_last_rx_ms = 0;

// ===== 受信ソース共通の取り込み =====
void noteDmxReception() {
  dmx_led_last_rx_ms = millis();
  if (!dmx_led_on) {
    digitalWrite(DMX_LED_PIN, HIGH);
    dmx_led_on = true;
  }
}

// USB / Art-Net どちらの経路も core0 の loop から呼ばれるので light_ch_data に競合は無い。
// 後から来たフレームが勝つ（両方を同時に流さない運用が前提）。
void applyDmxValues(const uint8_t* values) {
  in_frameCount++;
  for (int i = 0; i < USE_CH_VALUE; i++) {
    light_ch_data[i] = values[i];
    display_ch_data[i] = values[i];
  }
  dmx_display_version++;
}

// core0 から毎ループ呼び、受信 LED を 2 秒で消灯する。
void serviceDmxLed() {
  if (dmx_led_on && (uint32_t)(millis() - dmx_led_last_rx_ms) >= DMX_LED_TIMEOUT_MS) {
    digitalWrite(DMX_LED_PIN, LOW);
    dmx_led_on = false;
  }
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
  applyDmxValues(values);
  if (length > 0) noteDmxReception();
}
#endif
