KYF31 用の設定アプリです。C、bananui2、GLib/GIO、Pango/Cairo を使います。

```
meson setup _build --prefix=/usr/local
ninja -C _build
meson test -C _build --print-errorlogs
ninja -C _build install
```

「画面とスリープ」では明るさ、表示サイズ、暗転・消灯・消灯後のスリープ時間、閉じたときの
スリープ時間を設定できます。時間は現在値を表示し、0 は「しない」と表示します。
暗転と消灯は無操作からの時間、スリープは消灯してからの時間です。
`shell.ini` の `[power] dim-after`、`blank-after`、`suspend-after-blank` はシェルが毎秒読み直します。
`suspend-on-close` は外側画面のサービスが読みます。

表示サイズはシステムの `shell.ini` の `[display] scale` に保存します。選択肢は既存の
1.75 / 2 / 2.25 / 2.5 倍を維持し、画面の再起動が必要と表示します。設定アプリは自動で
シェルを終了しません。このツリーの `shell/src/shell.c` には倍率を読む処理や許容値の定義が
ないため、実機の起動処理がこの設定を phoc の DSI-1 出力へ渡すことを別途確認してください。

「モバイルデータ」では、データ通信のオン・オフ、APN の編集、機内モードの切り替えができ、
wwan0 の状態とアドレスを表示します。APN は `/etc/default/wroomd` の `WROOMD_DEFAULT_APN` に保存し、
他の行をそのまま残して原子的に更新します。半角英数字・点・ハイフンの100文字以内です。
数字キーで文字を入力し、＃で入力モードを切り替えます。決定は未確定文字の確定、
確定後の決定は入力終了です。入力終了後は左ソフトで保存、決定で再編集できます。
右ソフトで取消できます。クリアは編集中に1文字削除、700msの長押しで文節削除、
入力終了後は取消です。空欄で保存すると既定 APN の指定を外します。
変更の反映には wroomd の再起動が必要です。シェルの `[cellular] apn` に個別指定が残っている場合や、
モデムのプロファイルに APN がある場合はそちらが優先されます。
通信と機内モードのスイッチは `shell.ini` の `[cellular] data` と `[radio] airplane` を使います。

「端末情報」はカーネル、起動からの時間、電池残量と電圧、`/` の空き容量を表示します。
電池は power_supply 以下の `type=Battery` を自動検出します。端末識別情報は表示しません。

検証時のパスは環境変数 `BANANUI_SYSTEM_SHELL_CONFIG`（既定 `/etc/bananui/shell.ini`）、
`BANANUI_WROOMD_CONFIG`（既定 `/etc/default/wroomd`）、`BANANUI_POWER_SUPPLY_DIR`
（既定 `/sys/class/power_supply`）で指定できます。待機時間などは従来どおり
`$XDG_CONFIG_HOME/bananui/shell.ini` があればそちらを優先します。

操作方法、設定ファイル、端末への導入方法と検証結果は、ワークスペースの
`codex/settings-report.md` を参照してください。
