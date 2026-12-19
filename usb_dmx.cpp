#include "app.h"
#include <stdarg.h>

// ===== USB シリアル DMX プロトコル =====
// フレーム: A5 5A <type> <len_lo> <len_hi> <payload...> <xor>
//   xor は type / len_lo / len_hi / payload の全バイトの XOR（初期値 0）。
// 仕様の全文と PC 側の実装指針は docs/DEVELOP.md にある。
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
// ===== ホストへの送信 =====
// USB が未接続（ポートが開かれていない / DTR 未アサート）なら捨てる。
// core0 をブロックさせないための必須ガード。
static void sendPacket(uint8_t type, const uint8_t* payload, uint16_t len) {
#if ENABLE_USB_DMX
  if (!Serial) return;

  if (Serial.availableForWrite() < len + 6) {
    return;
  }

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

#if ENABLE_USB_DMX
enum UsbRxState : uint8_t { RX_SOF1, RX_SOF2, RX_TYPE, RX_LEN_LO, RX_LEN_HI, RX_PAYLOAD, RX_CKSUM };
static UsbRxState rx_state = RX_SOF1;
static uint8_t rx_type = 0;
static uint16_t rx_len = 0;
static uint16_t rx_index = 0;
static uint8_t rx_cksum = 0;
static uint8_t rx_payload[PKT_MAX_PAYLOAD];

static bool g_host_seen = false;               // 一度でも正しい電文を受けたか（STATUS 送出の条件）
static volatile bool g_usb_link = false;       // DMX が届き続けているか（表示用）
static unsigned long g_usb_last_frame_ms = 0;  // 最後に DMX を受けた時刻

static void sendInfo() {
  const int wifiFlag = ENABLE_WIFI;  // ホストが Art-Net 併用可否を判断するため
  // mode が "artnet" の間、ホストが送る DMX は捨てられる（本体スイッチが優先）
  char buf[192];
  int n = snprintf(buf, sizeof(buf),
                   "{\"id\":\"DMX-Lighting\",\"proto\":%d,\"fw\":\"%s\",\"mode\":\"%s\","
                   "\"start\":%d,\"ch\":%d,\"strobe\":%d,\"univ\":%d,\"wifi\":%d}",
                   PROTO_VERSION, FW_VERSION, g_mode == MODE_USB ? "usb" : "artnet",
                   (int)g_start_ch, USE_CH_VALUE, STROBE_CH, (int)g_universe, wifiFlag);
  if (n > 0) sendPacket(PKT_D2H_INFO, (const uint8_t*)buf, (uint16_t)n);
}

static void sendStatus() {
  char ipText[20] = "";
#if ENABLE_WIFI
  if (g_sta_connected) {
    String s = g_local_ip.toString();
    strncpy(ipText, s.c_str(), sizeof(ipText) - 1);
  }
#endif
  char buf[160];
  int n = snprintf(buf, sizeof(buf),
                   "{\"in\":%d,\"out\":%d,\"mode\":\"%s\",\"link\":%d,"
                   "\"strobe\":%d,\"ip\":\"%s\"}",
                   in_fps, out_fps, g_mode == MODE_USB ? "usb" : "artnet",
                   g_usb_link ? 1 : 0, strobe_gate ? 1 : 0, ipText);
  if (n > 0) sendPacket(PKT_D2H_STATUS, (const uint8_t*)buf, (uint16_t)n);
}

static void handleHostPacket(uint8_t type, const uint8_t* payload, uint16_t len) {
  g_host_seen = true;
  switch (type) {
    case PKT_H2D_DMX: {
      if (g_mode != MODE_USB) break;  // Art-Net モード中は USB の DMX を受け付けない
      // 送られてこなかった上位チャンネルは現在値を維持（Art-Net と同じ扱い）
      uint8_t values[USE_CH_VALUE];
      for (int i = 0; i < USE_CH_VALUE; i++) values[i] = light_ch_data[i];
      uint16_t n = (len < USE_CH_VALUE) ? len : USE_CH_VALUE;
      for (uint16_t i = 0; i < n; i++) values[i] = payload[i];
      applyDmxValues(values);
      if (n > 0) noteDmxReception();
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
      applyDmxValues(values);
      g_usb_last_frame_ms = millis();
      g_usb_link = true;
      break;
    }
    default:
      break;  // 未知の type は黙って捨てる（前方互換のため）
  }
}

// 1 バイトずつ食わせる状態機械。同期ずれは SOF の探索へ戻るだけで復帰する。
static void feedUsbByte(uint8_t b) {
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
    applyDmxValues(values);
#endif
  }
}

void serviceUsbStatus() {
  if (g_host_seen) sendStatus();
}
#endif  // ENABLE_USB_DMX
