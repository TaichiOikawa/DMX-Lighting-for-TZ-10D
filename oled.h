// 圧縮データを指定した OLED のバッファに直接解凍する関数
void drawRLEBitmap(Adafruit_SSD1306 &target_display, const uint8_t* rle_data, size_t rle_len) {
  uint8_t* buffer = target_display.getBuffer();
  if (!buffer) return;

  size_t in_idx = 0;
  size_t out_idx = 0;
  const size_t max_out = target_display.width() * target_display.height() / 8; // 128x64なら1024バイト

  while (in_idx < rle_len && out_idx < max_out) {
    int8_t header = (int8_t)pgm_read_byte(&rle_data[in_idx++]);
    if (header >= 0) {
      // 非圧縮区間: (header + 1) バイトをそのままコピー
      int count = header + 1;
      for (int i = 0; i < count && in_idx < rle_len && out_idx < max_out; i++) {
        buffer[out_idx++] = pgm_read_byte(&rle_data[in_idx++]);
      }
    } else if (header != -128) {
      // 連続区間: 次の1バイトを (-header + 1) 回繰り返し
      int count = -header + 1;
      if (in_idx < rle_len) {
        uint8_t val = pgm_read_byte(&rle_data[in_idx++]);
        for (int i = 0; i < count && out_idx < max_out; i++) {
          buffer[out_idx++] = val;
        }
      }
    }
  }
}
