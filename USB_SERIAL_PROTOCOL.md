# USB シリアル DMX プロトコル (LCS Serial Protocol v1)

追加ハード無しで、PC の自作ソフト（`DMX-Controller`）から **Pico W のネイティブ USB (CDC)** 経由で
DMX 値を流し込むための電文仕様と、ホスト側（Electron アプリ）の改修点をまとめる。

対象ファームウェア: `LightingControllSystem.ino` (`ENABLE_USB_DMX 1`) — ブランチ `usb-serial`

---

## 1. なぜ独自プロトコルなのか

| 方式 | 追加ハード | 可否 |
| --- | --- | --- |
| Art-Net (現行) | 不要（ただし WiFi 必須） | 現行どおり動く |
| Enttec Open DMX USB 互換 | **FT232R が必要** | Open DMX の実体は FTDI チップだけ。DMX のタイミング(250kbaud/8N2/BREAK) は PC が D2XX/libftdi で直接作るので、Pico のネイティブ USB では化けられない |
| **本方式: CDC + 独自電文** | **不要** | Pico が USB シリアルとして見え、自作ソフトが値を投げるだけ |

自作ソフト専用なので、DMX の物理層（BREAK / 250kbaud）を真似る必要は無い。
CDC の上に「長さ + チェックサム付きの小さな電文」を乗せるのが最も単純で確実。

## 2. 物理層

- Pico W のネイティブ USB CDC。Windows では `COMx` として見える（ドライバ不要 / Zadig 不要）。
- **VID:PID = `2E8A:000A`**（Raspberry Pi / Pico SDK CDC）。ポートの自動判別に使える。
- **ボーレートは名目値**。CDC なので `Serial.begin(115200)` の値は実効速度に関係しない。
  ホスト側は何を指定しても良い（`115200` 推奨）。データビット 8 / パリティ無し / ストップ 1。
- **DTR を上げること**。ファーム側は `if (!Serial) return;` で送信をガードしており、
  これは arduino-pico では「USB がマウント済み **かつ DTR アサート済み**」を意味する。
  DTR が上がっていないと INFO/STATUS/LOG が返らない（受信側＝ DMX 投入は DTR 無しでも動く）。
  Node の `serialport` は既定で DTR を上げるので、通常は何もしなくてよい。
- フロー制御なし。

## 3. 電文フォーマット

すべての電文（双方向）は同じ枠に入る。

```
+------+------+------+--------+--------+---------------+-------+
| 0xA5 | 0x5A | type | len_lo | len_hi | payload (len) | cksum |
+------+------+------+--------+--------+---------------+-------+
```

- `len` は **リトルエンディアンの 16bit**。payload の長さ（0〜512）。
- `cksum` = `type ^ len_lo ^ len_hi ^ payload[0] ^ … ^ payload[len-1]`（初期値 0 の XOR）。
- 固定オーバーヘッドは 6 バイト。
- payload に 0xA5 が現れてもよい（バイトスタッフィング不要）。長さで区切るため。
- 同期ずれは受信側の状態機械が SOF 探索へ戻って自動復帰する（`len > 512` / cksum 不一致は破棄）。

### 3.1 Host → Device

| type | 名前 | payload | 意味 |
| --- | --- | --- | --- |
| `0x01` | `DMX` | 1〜512 バイト | `payload[i]` = DMX ch `g_start_ch + i` の値 (0-255)。開始チャンネルは既定 1（Web ダッシュボードで変更可。現在値は `INFO` の `start` を見る） |
| `0x02` | `PING` | 0 バイト | 機器情報を要求。`INFO` が返る |
| `0x03` | `BLACKOUT` | 0 バイト | 全チャンネルを 0 にする |

`DMX` は **短くてもよい**。送られなかった上位チャンネルは直前の値を保持する（Art-Net と同じ扱い）。
本機が実際に使うのは ch1〜11 だけなので、512 バイト丸ごと送っても 11 バイトだけ送っても結果は同じ。

> **重要 — モードスイッチが優先される。**
> 本体のモードスイッチが Art-Net 側（`INFO`/`STATUS` の `mode` が `"artnet"`）にあるとき、
> `DMX` と `BLACKOUT` は**受信されるが黙って捨てられる**。エラーは返らない。
> `PING` はどちらのモードでも応答するので、ポート判別は常に可能。
> ホスト側は接続時に `PING` して `mode` を確認し、`"artnet"` なら「本体スイッチが
> Art-Net 側です」と表示して送出を止めるのが正しい振る舞い。`STATUS`（1Hz）にも
> `mode` が入るので、運転中の切り替わりもそこで検知できる。
> なお本体はスイッチを倒すと約 1.5 秒後に再起動するため、`mode` が変わった直後に
> USB ポートは一度切断される。

### 3.2 Device → Host

| type | 名前 | payload | 送出タイミング |
| --- | --- | --- | --- |
| `0x81` | `INFO` | ASCII JSON | `PING` への応答 |
| `0x82` | `STATUS` | ASCII JSON | 1Hz。**ホストから 1 度でも正しい電文を受けた後だけ** |
| `0x8F` | `LOG` | ASCII テキスト（改行なし） | 起動ログ・DAC 初期化結果など随時 |

`STATUS` を握手後に限っているのは、シリアルモニタ等で開かれただけのポートへバイナリを
垂れ流さないため。

```jsonc
// INFO
{"id":"LCS","proto":1,"fw":"1.0.0","mode":"usb","start":1,"ch":11,"strobe":11,"univ":0,"wifi":1}
//  id     : 機器識別子。"LCS" 固定。ポート判別はこれで確定させる
//  proto  : プロトコル版数（この文書は 1）
//  mode   : 本体スイッチの位置 "usb" | "artnet"。"artnet" の間 DMX は捨てられる
//  start  : DMX 開始チャンネル（payload[0] が指す ch。Web ダッシュボードで変更されるので、変更後は PING し直す）
//  ch     : 使用チャンネル数（ストロボ含む）
//  strobe : ストロボチャンネル番号
//  univ   : Art-Net ユニバース（同上）
//  wifi   : ファームが WiFi/Art-Net 付きでビルドされているか

// STATUS
{"in":40,"out":912,"mode":"usb","src":"usb","link":1,"strobe":1,"ip":"192.168.1.23"}
//  in     : 受信フレーム/秒   out : DAC 出力ループ/秒
//  mode   : 本体スイッチの位置 "usb" | "artnet"（INFO と同じ。運転中の変化検知用）
//  src    : 最後に値を書いた経路 "usb" | "artnet" | "none"
//  link   : USB DMX が届き続けているか（2 秒無通信で 0）
//  strobe : ストロボゲートの現在値
//  ip     : WiFi 接続時のみ。未接続は ""
```

## 4. 推奨シーケンス

```
1. ポート列挙 → VID 2E8A のポートを優先候補に
2. open (115200, 8N1, DTR on)
3. PING を送る
4. 1 秒以内に INFO が返り id === "LCS" なら本機と確定（返らなければ別デバイス → 次の候補へ）
5. 以降 40Hz で DMX を送り続ける
6. 終了時は BLACKOUT → close
```

- 送出レートは **40Hz（25ms 間隔）を推奨**。上限ではないが、DAC 出力ループ側が
  ストロボ処理を含めて数百 Hz で回っているため、これ以上速く送っても見た目は変わらない。
- ハートビート不要。ファームは 2 秒無通信で `link=0` にするが、**出力値は保持する**
  （本番中に通信が一瞬途切れて暗転するのを避けるため）。
  途切れたら消したい場合はファームの `USB_TIMEOUT_BLACKOUT` を 1 にしてビルドする。
- Art-Net と USB を同時に流すと「後から来た方が勝つ」。**どちらか一方だけを使うこと。**

## 5. `DMX-Controller` 側の改修点

現行の `src/main/openDmx.ts`（Open DMX USB ドライバ）とほぼ同じ構造で動かせる。
**接続管理・再接続・レート計測・IPC・UI の骨格はそのまま流用でき、差分は「ポートの開き方」と
「1 フレームの書き方」だけ**にできる。

### 5.1 `src/shared/types.ts`

`OpenDmxSettings` に出力先の種別を足す。

```ts
export type DmxDeviceKind = 'opendmx' | 'pico';

export interface OpenDmxSettings {
  enabled: boolean;
  portPath: string;
  /** 出力先の種別。'opendmx'=FTDI 直叩き / 'pico'=Pico W の CDC 独自電文。 */
  kind: DmxDeviceKind;
}

export function defaultOpenDmxSettings(): OpenDmxSettings {
  return { enabled: false, portPath: '', kind: 'opendmx' };
}
```

### 5.2 `src/shared/appSettings.ts`

`normalizeOpenDmx` に `kind` を追加する。**旧 settings.json には無いフィールドなので、
未定義は `'opendmx'` へ倒す**（既存ユーザーの挙動を変えない）。

```ts
export function normalizeOpenDmx(raw: unknown): OpenDmxSettings {
  const def = defaultOpenDmxSettings();
  if (!isObject(raw)) return def;
  return {
    enabled: typeof raw.enabled === 'boolean' ? raw.enabled : def.enabled,
    portPath: str(raw.portPath, def.portPath),
    kind: raw.kind === 'pico' ? 'pico' : def.kind,
  };
}
```

### 5.3 `src/main/openDmx.ts`

#### (a) ポートを開くときの設定を種別で分ける

Pico は CDC なので 250kbaud / ストップ 2bit は不要（指定しても無害だが、意味が無い上に
一部の環境で弾かれる）。

```ts
const PICO_BAUD_RATE = 115_200; // CDC なので名目値

const defaultPortFactory = async (portPath: string, kind: DmxDeviceKind) => {
  const SerialPort = await loadSerialPort();
  const opts =
    kind === 'pico'
      ? { baudRate: PICO_BAUD_RATE, dataBits: 8 as const, stopBits: 1 as const, parity: 'none' as const }
      : { baudRate: BAUD_RATE, dataBits: 8 as const, stopBits: 2 as const, parity: 'none' as const };
  return new Promise<DmxSerialPort>((resolve, reject) => {
    const port = new SerialPort({ path: portPath, ...opts, rtscts: false, xon: false, xoff: false },
      (err) => (err ? reject(err) : resolve(port as unknown as DmxSerialPort)));
  });
};
```

`DmxSerialPortFactory` の型と、テスト（`openDmx.driver.test.ts`）のフェイク実装にも
第 2 引数を足す。

#### (b) 1 フレームの書き方を種別で分ける

`writeFrame()` を分岐させる。Pico 側は BREAK も start code も不要。

```ts
/** LCS プロトコルの 1 電文を組み立てる。 */
export function encodeLcsPacket(type: number, payload: Uint8Array): Buffer {
  const out = Buffer.allocUnsafe(6 + payload.length);
  out[0] = 0xa5;
  out[1] = 0x5a;
  out[2] = type;
  out[3] = payload.length & 0xff;
  out[4] = (payload.length >> 8) & 0xff;
  payload.length && Buffer.from(payload).copy(out, 5);
  let ck = out[2] ^ out[3] ^ out[4];
  for (let i = 0; i < payload.length; i++) ck ^= payload[i];
  out[5 + payload.length] = ck;
  return out;
}

private async writeFrame(port: DmxSerialPort): Promise<void> {
  this.pending.copy(this.outgoing);
  if (this.kind === 'pico') {
    // outgoing[0] は start code。Pico へは ch1..512 の実データだけを渡す。
    await write(port, encodeLcsPacket(0x01, this.outgoing.subarray(1)));
    await drain(port);
    return;
  }
  await setBreak(port, true);
  await delay(BREAK_MS);
  await setBreak(port, false);
  await delay(MAB_MS);
  await write(port, this.outgoing);
  await drain(port);
}
```

`setFrame()` / `pending` / `outgoing` / 送出ループ / `MIN_FRAME_INTERVAL_MS`(25ms=40Hz) は
**そのまま流用できる**。

#### (c) `apply()` の比較に `kind` を含める

種別だけ変えたときに開き直されるようにする。

```ts
apply(settings: { enabled: boolean; portPath: string; kind: DmxDeviceKind }): void {
  if (settings.enabled === this.enabled && settings.portPath === this.portPath
      && settings.kind === this.kind) return;
  this.kind = settings.kind;
  // …以降は現行どおり
}
```

#### (d) `listSerialPorts()` の候補判定に Pico を足す

```ts
const FTDI_VENDOR_ID = '0403';
const PICO_VENDOR_ID = '2e8a';   // Raspberry Pi

likelyDmx: vendorId === FTDI_VENDOR_ID || vendorId === PICO_VENDOR_ID
           || /ftdi/i.test(manufacturer ?? ''),
```

`SerialPortInfo` に `kindHint?: DmxDeviceKind`（`2e8a` なら `'pico'`）を足しておくと、
UI でポートを選んだ瞬間に種別を自動で合わせられて親切。

#### (e) （任意）ハンドシェイクで機器確認

open 直後に `PING`(0x02) を投げ、`INFO`(0x81) の `id === "LCS"` を確認してから
`state:'open'` にすると、間違ったポートを選んだときにすぐ気づける。
受信は `port.on('data')` で 3 章の枠をパースする（送信と同じ XOR 検査）。
`OpenDmxStatus` に `deviceInfo?: { fw: string; ch: number }` を足して UI に出すとなお良い。
**この機能は必須ではない。** 無くても DMX 送出は成立する。

### 5.4 `src/renderer/components/PreferencesModal.tsx`

OpenDMX 設定欄に種別セレクトを 1 つ追加する。

```
出力先: ( ) Open DMX USB (FTDI)   (•) Pico W (USB シリアル)
ポート: [COM7  ▼]
```

選択を `updateOpenDmxSettings({ enabled, portPath, kind })` で送るだけ。
IPC (`Cmd.updateOpenDmxSettings`) と `engineHost.ts` の配線は**変更不要**（設定オブジェクトに
フィールドが 1 つ増えるだけで、既存の経路をそのまま通る）。

### 5.5 テスト

- `src/main/openDmx.test.ts` — `encodeLcsPacket` の単体テスト（SOF / len のリトルエンディアン /
  XOR / 空 payload）を追加。
- `src/main/openDmx.driver.test.ts` — フェイクポートで `kind:'pico'` のとき
  `set({brk})` が **呼ばれない**ことと、書かれたバッファが `A5 5A 01 00 02 …` で始まることを確認。
- `src/shared/appSettings.test.ts` — 旧形式（`kind` 無し）が `'opendmx'` へ正規化されること。

## 6. 動作確認手順

1. ファームを書き込む（`arduino-cli compile --fqbn rp2040:rp2040:rpipicow .` → upload）。
2. OLED (display_A) に `USB DMX ready.` が出ることを確認。
3. Pico を USB で PC につなぎ、デバイスマネージャで `COMx` を確認。
4. 下のスクリプトで疎通確認（`DMX-Controller` ディレクトリで実行すると `serialport` が使える）。
5. OLED の `SRC:` が `USB` になり、display_B の ch1 の値が動けば成功。
   送信を止めて 2 秒経つと `USB(idle)` に変わる（値は保持されたまま）。

```js
// smoke.mjs — node smoke.mjs COM7
import { SerialPort } from 'serialport';

const enc = (type, payload = new Uint8Array(0)) => {
  const out = Buffer.allocUnsafe(6 + payload.length);
  out[0] = 0xa5; out[1] = 0x5a; out[2] = type;
  out[3] = payload.length & 0xff; out[4] = payload.length >> 8;
  Buffer.from(payload).copy(out, 5);
  let ck = out[2] ^ out[3] ^ out[4];
  for (const b of payload) ck ^= b;
  out[5 + payload.length] = ck;
  return out;
};

const port = new SerialPort({ path: process.argv[2], baudRate: 115200 });
port.on('open', () => {
  port.write(enc(0x02));            // PING
  let v = 0;
  setInterval(() => {               // 40Hz で ch1 をフェード
    v = (v + 4) & 0xff;
    port.write(enc(0x01, Uint8Array.from([v, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0])));
  }, 25);
});
// 返ってきた電文を素朴に表示（LOG/INFO/STATUS は ASCII なのでそのまま読める）
port.on('data', (d) => process.stdout.write(d.toString('latin1').replace(/[^\x20-\x7e]/g, '.') + '\n'));
```

## 7. ファーム側の設定値

`LightingControllSystem.ino` 冒頭。

| define | 既定 | 意味 |
| --- | --- | --- |
| `ENABLE_USB_DMX` | `1` | USB シリアル DMX の有効/無効 |
| `ENABLE_WIFI` | `1` | `0` にすると WiFi/Art-Net をビルドから外す（USB 専用機にする） |
| `WIFI_BOOT_RETRY` | `1` | WiFi 接続の試行回数（1 回 ≒ 15 秒）。使い切ったら USB 単独で起動を続ける |
| `USB_LINK_TIMEOUT_MS` | `2000` | この時間 DMX が来なければ `link=0`（表示のみ） |
| `USB_TIMEOUT_BLACKOUT` | `0` | `1` にするとリンク断で全 ch を 0 にする |
