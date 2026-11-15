KYF31 用の設定アプリです。C、bananui2、GLib/GIO、Pango/Cairo を使います。

```
meson setup _build --prefix=/usr/local
ninja -C _build
meson test -C _build --print-errorlogs
ninja -C _build install
```

「モバイルデータ」ページでは、データ通信のオン・オフ、APN の編集（決定で保存、クリアで1字消し、空のときクリアで
取り消し。空で保存すると端末の既定）、機内モードの切り替えができ、wwan0 の状態とアドレスを
表示します。どれも `shell.ini` の `[cellular] data`、`apn` と `[radio] airplane` に書くだけで、
実際の接続や無線のオン・オフはシェルが行います。

操作方法、設定ファイル、端末への導入方法と検証結果は、ワークスペースの
`codex/apps-report.md` を参照してください。
