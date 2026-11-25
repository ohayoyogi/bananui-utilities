KYF31 用のカメラ画面です。C、bananui2、GLib/GIO、Pango/Cairo を使います。
撮影処理と音声機器の操作はアプリに含めず、外部ブリッジに要求します。

```
meson setup _build --prefix=/usr/local
ninja -C _build
meson test -C _build --print-errorlogs
ninja -C _build install
```

ブリッジの通信仕様、操作方法、端末への導入方法と検証結果は、ワークスペースの
`codex/apps-report.md` を参照してください。
