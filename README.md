KYF31 用の設定アプリです。C、bananui2、GLib/GIO、Pango/Cairo を使います。

```
meson setup _build --prefix=/usr/local
ninja -C _build
meson test -C _build --print-errorlogs
ninja -C _build install
```

操作方法、設定ファイル、端末への導入方法と検証結果は、ワークスペースの
`codex/apps-report.md` を参照してください。
