#include "app.h"
#include "DFRobot_GP8403.h"

// ===== DAC =====
static DFRobot_GP8403 dac_A(&Wire, DAC_A_ADDRESS);
static DFRobot_GP8403 dac_B(&Wire, DAC_B_ADDRESS);
static DFRobot_GP8403 dac_C(&Wire, DAC_C_ADDRESS);
static DFRobot_GP8403 dac_D(&Wire, DAC_D_ADDRESS);
static DFRobot_GP8403 dac_E(&Wire, DAC_E_ADDRESS);
static DFRobot_GP8403* const dacs[] = {&dac_A, &dac_B, &dac_C, &dac_D, &dac_E};
static const uint8_t dac_addresses[] = {
  DAC_A_ADDRESS, DAC_B_ADDRESS, DAC_C_ADDRESS, DAC_D_ADDRESS, DAC_E_ADDRESS
};
static const char* const dac_labels[] = {"DAC A", "DAC B", "DAC C", "DAC D", "DAC E"};
static const uint8_t DAC_COUNT = sizeof(dacs) / sizeof(dacs[0]);

// DAC 差分書き込み用：前回出力した値を保持（core0）
static uint16_t last_output_dac_data[USE_CH_VALUE - 1];
static bool dac_output_primed = false;

volatile bool strobe_gate = true;  // true=出力ON, false=出力OFF
volatile uint32_t out_frameCount = 0;

const uint8_t DAC_INIT_MAX_RETRIES = 10;
const uint16_t DAC_INIT_RETRY_DELAY_MS = 100;

static bool initDacDevice(DFRobot_GP8403 &dac, const char* label) {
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

// ===== Setup DAC =====
void configurateDAC() {
  Wire.begin();
  Wire.setClock(I2C_DAC_CLOCK);
  // タイムアウト + バス自動復旧。これが無いと 1 転送あたり 1 秒ブロックし、
  // 一度バスが固まると二度と戻らない（既定は timeout=1000ms / reset=false）。
  Wire.setTimeout(I2C_DAC_TIMEOUT_MS, true);

  appendStartupLog("DAC setup...");
  hostLog("DAC setup...");

  bool first_fail = true;

  while (true) {
    bool all_initialized = true;
    for (uint8_t i = 0; i < DAC_COUNT; ++i) {
      if (!initDacDevice(*dacs[i], dac_labels[i])) {
        all_initialized = false;
      }
    }

    // 全てのDACが正常に応答した場合
    if (all_initialized) {
      for (uint8_t i = 0; i < DAC_COUNT; ++i) {
        dacs[i]->setDACOutRange(dacs[i]->eOutputRange10V);
      }
      break;
    }

    // いずれかのDAC初期化に失敗した場合の処理（初回のみ画面書き換え）
    if (first_fail) {
      appendStartupLog("[Error] DAC Failed.");
      appendStartupLog("Check DAC Power.");

      showDacErrorDisplay();

      first_fail = false;
    }

    hostLog("DAC Init Failed! Check DAC Power. Retrying in 3s...");
    delay(3000); // 3秒待機して再度DACを確認する
  }

  appendStartupLog("DAC setup completed.");
  hostLog("DAC setup completed.");
}

// 変化した DAC チャンネルだけを書き込み、失敗値は次回ループで再試行する。
static void writeDacChannelIfChanged(uint8_t dac_index, uint8_t channel,
                                     uint16_t value, bool force) {
  const uint8_t data_index = (uint8_t)(dac_index * 2 + channel);
  if (!force && value == last_output_dac_data[data_index]) return;

  dacs[dac_index]->setDACOutVoltage(value, channel);
  Wire.beginTransmission(dac_addresses[dac_index]);
  if (Wire.endTransmission() == 0 && !Wire.getTimeoutFlag()) {
    last_output_dac_data[data_index] = value;
  } else {
    last_output_dac_data[data_index] = 0xffff;
  }
}

static void updateStrobe(uint8_t strobe_val);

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

  // ライブラリが書き込み結果を返さないため、各チャンネルの後に ACK をプローブする。
  Wire.clearTimeoutFlag();
  const bool full_rewrite = !dac_output_primed;

  for (uint8_t i = 0; i < DAC_COUNT; ++i) {
    const uint8_t a = (uint8_t)(i * 2);
    const uint8_t b = (uint8_t)(a + 1);

    writeDacChannelIfChanged(i, 0, output_dac_data[a], full_rewrite);
    writeDacChannelIfChanged(i, 1, output_dac_data[b], full_rewrite);

    // バスのタイムアウト後は、その DAC の両チャンネルを次回再送する。
    if (Wire.getTimeoutFlag()) {
      Wire.clearTimeoutFlag();
      last_output_dac_data[a] = 0xffff;
      last_output_dac_data[b] = 0xffff;
    }
  }

  dac_output_primed = true;
}

// ===== Strobe Timer (core0 の outDAC から呼ぶ) =====
static void updateStrobe(uint8_t strobe_val) {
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

// 開始アドレス変更時など、全チャンネルを次回の outDAC() で書き直させる。
void resetDacOutputCache() {
  dac_output_primed = false;
}
