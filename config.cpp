#include "app.h"
#include "secrets.h"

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

static bool isValidUniverse(uint16_t universe) {
  return universe <= 32767;
}

static bool isValidStartCh(uint16_t ch) {
  return ch >= 1 && ch <= MAX_START_CH;
}

static void setConfigDefaults(AppConfig& cfg) {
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
  if (tmp.magic == CONFIG_MAGIC &&
      tmp.version == CONFIG_VERSION &&
      configCrc(tmp) == tmp.crc &&
      isValidUniverse(tmp.universe) &&
      isValidStartCh(tmp.start_ch)) {
    tmp.ssid[sizeof(tmp.ssid) - 1] = '\0';
    tmp.password[sizeof(tmp.password) - 1] = '\0';
    g_config = tmp;
    return true;
  }

  setConfigDefaults(g_config);
  return false;
}

bool saveConfig(const AppConfig& source) {
  if (!isValidUniverse(source.universe) || !isValidStartCh(source.start_ch)) {
    return false;
  }

  // パディングを含めて初期化し、保存データと CRC を再現可能にする。
  AppConfig persisted;
  memset(&persisted, 0, sizeof(persisted));
  persisted.magic = CONFIG_MAGIC;
  persisted.version = CONFIG_VERSION;
  persisted.universe = source.universe;
  persisted.start_ch = source.start_ch;
  memcpy(persisted.ssid, source.ssid, sizeof(persisted.ssid));
  memcpy(persisted.password, source.password, sizeof(persisted.password));
  persisted.ssid[sizeof(persisted.ssid) - 1] = '\0';
  persisted.password[sizeof(persisted.password) - 1] = '\0';
  persisted.crc = configCrc(persisted);

  EEPROM.put(0, persisted);
  if (!EEPROM.commit()) {
    return false;
  }

  // 保存成功後にだけ RAM 上の設定を確定する。
  g_config = persisted;
  return true;
}

// 開始アドレス変更を即時反映する。旧アドレスの残値が出力に残らないよう
// 受信バッファをクリアし、DAC の差分書き込みキャッシュも無効化する。
void applyStartCh(uint16_t start_ch) {
  g_start_ch = start_ch;
  for (int i = 0; i < USE_CH_VALUE; ++i) {
    light_ch_data[i] = 0;
    display_ch_data[i] = 0;
  }
  resetDacOutputCache();
  dmx_display_version++;
}
