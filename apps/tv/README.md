> ビルドとインストールのコマンドは utilities リポジトリのルートで実行してください。TV は `-Dtv=enabled` を指定します。

# bananui-tv

KYF31 のワンセグ (ISDB-T) を見る bananui アプリ。受信は `kyf31-isdbt`
（FC8180 チューナーを spidev で動かし TS を標準出力に出す）に任せ、
TS を libavformat/libavcodec で H.264 映像と AAC 音声にデコードする。
音声は ALSA の `default` へ、映像は音声のクロックに合わせて表示する。

## 操作

| 画面 | キー | 動作 |
| --- | --- | --- |
| テレビ | ↑ / ↓ | 次 / 前のチャンネル（押し終わって 0.6 秒後に選局） |
| テレビ | ← / → | 音量（設定アプリと同じ `audio.ini` と音声ブリッジ） |
| テレビ | 1〜9 | 一覧の N 番目の局 |
| テレビ | 決定 | 局名表示の切り替え（局がなければスキャン） |
| テレビ | 右ソフト | チャンネル一覧 |
| 一覧 | 決定 / 右ソフト | その局を見る / スキャンし直す |
| 全画面 | 戻る / 終話 | 一つ前の画面 / 終了 |

初回起動時はチャンネル一覧がないので `kyf31-isdbt -S -n` で 13〜62ch を
スキャンし、受信できた局と局名（SDT のサービス名）を
`$XDG_DATA_HOME/bananui-tv/channels`（新しいディレクトリがなく旧 `kyf31-tv` がある場合は旧ディレクトリ） に保存する。最後に見た局は同じ場所の
`last` に残る。

再生中は `$XDG_RUNTIME_DIR/keep-awake/bananui-tv` に自分の pid を書き、
bananui-shell に画面の減光と消灯を止めてもらう。

## 環境変数

- `BANANUI_TV_TUNER`（旧名 `KYF31_ISDBT` も使用可）: 受信プログラム（既定は PATH の `kyf31-isdbt`）
- `BANANUI_AUDIO_CONFIG`: 音量設定（既定 `/etc/bananui/audio.ini`）
- `BANANUI_AUDIO_REQUEST`: 音声ブリッジの FIFO（既定 `/run/bananui/audio-request`）
- `BANANUI_TV_DEBUG`（旧名 `KYF31_TV_DEBUG` も使用可）: 5 秒ごとにデコード数・ALSA の xrun・待ち行列を標準エラーへ出し、
  ffmpeg の警告も表示する

## ビルド

```sh
meson setup _build --prefix=/usr/local
ninja -C _build
meson test -C _build
```

依存: bananui2, gio-unix-2.0, pangocairo, libavformat, libavcodec, libavutil,
libswscale, libswresample, alsa。

## ライセンス

MIT（`COPYING.md`）。
