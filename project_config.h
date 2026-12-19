#pragma once

// ===== 機能スイッチ =====
// USB シリアル DMX: 追加ハード無しで、PC の自作ソフトから Pico のネイティブ USB(CDC)
// 経由で DMX 値を流し込む。電文仕様と PC 側の改修点は docs/DEVELOP.md を参照。
#ifndef ENABLE_USB_DMX
#define ENABLE_USB_DMX 1
#endif

// WiFi: Art-Net 受信・Web ダッシュボード・設定用 AP・設定スイッチをまとめて落とす。
// USB だけで運用するなら 0 にすると CYW43 ごと落とせる。
#ifndef ENABLE_WIFI
#define ENABLE_WIFI 1
#endif

// USB の通信が途切れたとき、出力値を保持するか 0 にするか。
// 0=直前の値を保持（DMX の慣例／本番中の暗転を避ける）
#ifndef USB_TIMEOUT_BLACKOUT
#define USB_TIMEOUT_BLACKOUT 0
#endif
