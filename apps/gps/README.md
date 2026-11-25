# 現在地

KYF31 用の位置情報サービス `kyf31-locd` と、キー操作専用の `kyf31-gps` です。
既存のモデム設定（スタンドアロン）で QRTR LOC のみを利用します。
ネットワーク支援の設定変更やサーバーへの接続、QMUX デバイスへのアクセスはありません。

## ビルド・設置

```sh
meson setup build
meson compile -C build -j 2
meson test -C build --print-errorlogs
meson install -C build
```

既定の prefix は `/usr/local` です。実行ファイル２個、デスクトップファイル、
`/etc/dbus-1/system.d/de.abscue.obp.Location.conf` を設置します。
バスのポリシー反映後、起動スクリプトから root で次を起動してください。
自動起動用ユニットや D-Bus activation は設置しません。

```sh
mkdir -p /run/bananui
/usr/local/bin/kyf31-locd --nmea-fifo=/run/bananui/location.nmea
```

UI は `XDG_RUNTIME_DIR=/run/bananui /usr/local/bin/kyf31-gps`。
左ソフトキー・左右・決定で現在地／衛星一覧、上下で衛星を選択します。
右ソフトキーで終了、クリアで一覧から現在地へ戻り、現在地では終了します。
開いている間だけシェルの `keep-awake/kyf31-gps-<pid>` を使用します。
ウェイクロックは取得しません。

## D-Bus

システムバスのサービス名・インターフェースは `de.abscue.obp.Location`、
オブジェクトは `/de/abscue/obp/Location` です。既定では root のみ許可します。

`Start()` は呼び出し元の一意なバス名に参照を１個追加します。
`Stop()` は同じ利用者の参照を１個減らします（０個なら何もしません）。
バス切断でその利用者の全参照を解放します。開始要求の返答は参照の受理を表し、
測位開始の完了は `Active` で確認します。全利用者の合計が０なら GNSS を停止します。
アプリはサービス再起動後に再度 Start します。

| プロパティ | 型・単位 |
|---|---|
| Fix | s: `none` / `2D` / `3D` |
| Latitude, Longitude | d: 度 |
| Altitude | d: 海抜高度 m（GGA） |
| Speed, Course | d: m/s、真北からの度（RMC） |
| HDOP | d: 水平精度の指標。測位誤差 m ではありません |
| UTC | s: 協定世界時、ISO 8601、未取得なら空 |
| LastFixAge | d: 最終有効位置からの秒数、未取得は -1 |
| SatellitesInView, SatellitesUsed | u: 完了した GSV の重複なし衛星数、GGA の使用数 |
| Satellites | a(sudddb): 系統、PRN、仰角°、方位角°、信号強度、使用中 |
| Active, Available | b: 開始応答済み、LOC サービス発見済み |
| References | u: 全利用者の参照数 |
| Status | s: 日本語の動作状況 |

未取得の数値は NaN です。衛星の信号強度の空欄は NaN、明示された 0 は 0 とします。
位置は５秒間更新がないと無効化し、衛星は１５秒で破棄します。
GGA・RMC の有効位置と GSA の次元・使用衛星、GSV の各衛星を使用します。
未確認の LOC バイナリ位置情報・衛星情報は復号しません。
`PropertiesChanged` は変更をまとめて最大１秒に１回です。
`Stop` の参照解放とモデムへの要求は通知間隔を待たずに処理します。

QRTR は実行時にローカルノードの制御ポートで service 16 / version 2 / instance 0
を検索します。Linux の通知値４と実機試験で報告された値２の両方を受理します。
削除通知では再検索、ソケット障害では３秒後に再接続します。
QMI の応答待ちは５秒、失敗した操作の再試行は３秒後です。
開始応答が失われた場合も同じクライアントへ停止を要求し、不明な稼働状態を放置しません。
SIGTERM / SIGINT / バス切断では停止応答を待ちます（上限８秒）。
応答がないまま終了した場合、GNSS が停止した保証はなく、標準エラーに記録します。

## 生の測位文

既定の `/run/bananui/location.nmea` は所有者だけが読める FIFO です。
`--nmea-fifo=別のパス` または `--nmea-fifo=` で変更／無効化できます。
親ディレクトリは事前に作成してください。読み手や満杯の FIFO を待ちません。
遅い読み手では文を落とします。複数の読み手には分配されるため、一つの読み手を想定します。
NMEA は `$...*hh\r\n` で流れます。gpsd などの NMEA 入力へ利用できます。
FIFO の利用自体は測位の参照を追加しないため、ツール利用中も D-Bus の参照が必要です。
例えば UI を開いたまま `cat /run/bananui/location.nmea` で確認できます。
実測の位置をログへ保存する際は取扱いに注意してください。

## 実機なしの試験・撮影

```sh
meson test -C build --print-errorlogs
cc -shared -fPIC ../tools/headless-shm.c -o build/headless-shm.so -ldl
mkdir -p -m 700 /tmp/xdg-gps/shm
BANANUI_TEST_SHM_DIR=/tmp/xdg-gps/shm LD_PRELOAD=/work/bananui-src/gps-app/build/headless-shm.so \
SHOT_RUNTIME_DIR=/tmp/xdg-gps \
 APP='/work/bananui-src/gps-app/build/fake-loc --demo /work/bananui-src/gps-app/build/kyf31-locd /work/bananui-src/gps-app/build/kyf31-gps' \
 /work/bananui-src/tools/shot.sh /work/bananui-src/shots/gps/gps '-k F1'
```

偽 LOC は `socketpair(AF_UNIX, SOCK_DGRAM)` を使います。
`--session-bus --transport-fd=3` が試験専用のデーモン起動オプションです。
各データグラムはリトルエンディアン u32 node、u32 port、実際の QRTR ペイロードです。
通信インターフェースは `src/transport.h` に分離しています。
テストは実パケットとの完全比較、複数利用者・入れ子の開始・過剰停止・切断、
開始途中での停止、モデム再告知、古い削除通知、測位文出力、通知間隔、
デーモン終了時の停止を確認します。
座標データは35度・135度等の架空の値です。

GPL-3.0-or-later。描画補助は同じツリーの messages-app の `ui.h` に基づきます。
