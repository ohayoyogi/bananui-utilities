# メッセージ

KYF31・bananui向けの日本語SMSアプリ `kyf31-messages` と、常駐保存サービス `kyf31-smsd` です。GPL-3.0-or-later。

## ビルドと導入

Meson、Ninja、Cコンパイラ、pkg-config、GLib/GIO、Pango/Cairo、インストール済みのbananui2が必要です。

```sh
meson setup build --prefix=/usr/local
meson compile -C build -j2
meson test -C build --print-errorlogs
meson install -C build
```

アプリ、保存デーモン、日本語のdesktopファイル、root向けのシステムD-Bus所有権設定を導入します。
D-Bus設定を新しく導入した場合は、既存の起動方法で設定を再読込するか、次の起動時から使用してください。
wroomdには `sms-send` ブランチの送信機能が必要です。シェルの変更は不要です。

システムD-Busが利用可能になってから、wroomdより先に、一度だけ次を起動スクリプトで実行します。

```sh
umask 077
mkdir -p /var/lib/bananui
LANG=C.UTF-8 BANANUI_SMS_DIR=/var/lib/bananui /usr/local/bin/kyf31-smsd &
```

デーモンはシステムバスを使います。非標準のバスを使う構成では、wroomdと同じ `DBUS_SYSTEM_BUS_ADDRESS` を渡してください。
`XDG_RUNTIME_DIR` は不要です。異常終了した保存サービスは既存の監視機構で再起動する構成にしてください。
保存エラーは標準エラーに記録し、黙って捨て続けず終了します。送信結果は受付番号とQMI詳細を標準出力にも記録します。

アプリは既存のWaylandセッションで起動します。

```sh
XDG_RUNTIME_DIR=/run/bananui BANANUI_SMS_DIR=/var/lib/bananui /usr/local/bin/kyf31-messages
```

`WAYLAND_DISPLAY` などはシェルと同じ環境を継承します。
`--session-bus` は私有D-Busでのテスト専用です。アプリは保存・通信サービスの両方を確認できるまで送信を許可しません。

## キー操作

- 会話一覧：新しい順。●は未読。上下で選択、決定で会話、左ソフトで新規、右ソフトで会話削除。
- 会話：新しいメッセージから表示。決定で全文、左ソフトで返信。開いた会話は既読になります。
- 本文：上下で全文スクロール。左ソフトで返信、失敗・結果不明なら「再送」。右ソフトで1件削除。
- 新規作成：宛先を入力して決定、本文を入力して左ソフト。設定アプリと同じ `bInputWidget` とシェルの入力方式を使います。
- 入力：＃で入力モード切替。かな・変換は導入済みのシェルの対応範囲です。クリアは1文字削除、右ソフトは取消。本文入力中の決定は改行、左ソフトで確認画面へ進みます。
- 確認画面：宛先や本文を選んで編集。右ソフトで最終確認。複数の利用可能SIMがある場合は回線を選びます。
- 最終確認：最初は「取り消す」を選択。「送信する」へ移動して決定すると1回送信します。料金の通数と、再送時の重複リスクを表示します。
- 削除にも確認があり、最初は「取り消す」を選択します。終了キーで終了します。

カウンターは文字数、符号化後の文字分、通数を表示します。GSM-7は160 septets、連結時153 septets、
UCS-2は70文字、連結時67文字です。GSM-7拡張表の記号は2文字分で、途中では分割しません。
補助文字（絵文字など）と255通を超える本文は送信できません。

「送信済み」はQMIがすべての部分を受け付けた意味です。配達確認ではありません。
失敗詳細はQMIコード、RP/TP cause（通知された場合）、既に受け付けた通数を本文画面に表示します。
応答待ちでアプリを閉じても、保存デーモンが結果を記録します。自動再送・自動フォールバックはありません。
結果不明や分割途中失敗を手動再送すると、元の本文全体を送るため重複して課金される場合があります。

## 保存形式と電話帳

`BANANUI_SMS_DIR` の既定値は `/var/lib/bananui`。アプリとデーモンに同じ値を渡してください。
保存ファイルはUTF-8のGKeyFile形式 `sms.ini`、形式版1です。メッセージをグループ単位で保存します。
受信IDはUUID、送信IDはwroomdの受付番号です。

各グループのキーは `slot`, `number`, `text`, `time`, `direction`, `status`, `detail`, `created`, `unread`。
`created` は最初に観測した時点のUnixマイクロ秒、`time` は受信SMSC時刻または送信観測時刻です。
`direction` は `received` / `sent`、`status` は `received`, `partial`, `pending`, `sent`, `failed`, `unknown`。
連結受信は `reference`, `total`, `part-N` に各部分を保管し、不足箇所を本文に表示します。
重複通知の照合値は各グループの `seen-<SHA256>` に保存します。

書込みは0600の同一ディレクトリ内一時ファイル→fsync→rename→親ディレクトリfsyncです。
`sms.lock` で読直しと更新を排他し、アプリ削除とデーモン追記が互いの変更を消さないようにしています。
`smsd.lock` と `messages-app.lock` が二重起動を防ぎます。ロックファイルも0600です。
共用ディレクトリが既存なら権限を変更しません。読み取れない・破損したファイルを空ファイルで上書きしません。

電話帳は `BANANUI_CONTACTS_DIR`（既定 `/var/lib/bananui`）の `contacts.ini` を読みます。
contacts-appの形式版1、UUIDグループの `name` と `number0`〜`number2` に対応します。
ハイフン・空白などを除去し、国内先頭0と+81を同一視します。照合処理は `sms_contact_name` に分離しています。
電話帳ファイルへの書込みは行いません。

保存デーモンにはポーリング・定期タイマー・wake lockはありません。
wroomdの `MessageReceived`, `MessageSending`, `MessageSent` と名前所有者の変化だけを監視します。
アプリも履歴の変化はファイル監視、回線の変化はD-Bus通知で検出します。

## 制約

保存デーモンが停止していた間の通知は遡って取り込みません。wroomd自身の受信JSONLは引き続き別途保存されます。
電源断などで最終結果が得られなかった `pending` は、デーモンの再起動またはwroomd消失時に `unknown` にします。
送信を繰り返す前にログと受信先を確認してください。アプリの要求エラーも、自動再送せず履歴とログの確認を案内します。

連結受信の照合はスロット、送信元、参照番号、通数、24時間以内の未完成メッセージを使います。
同じ8ビット参照番号を同じ相手が同時に再利用する場合は誤結合の可能性があります。
削除後の再受信は新規として記録され、送信中の項目を削除した後に結果通知が来た場合は履歴に再出現します。
端末の時刻が変更されると観測順の表示に影響します。件数上限・自動削除・配達確認はありません。
実機のIMS送信、かな入力、長文入力時の表示、スリープ復帰、複数SIMは端末で最終確認してください。

## テスト

保存テストと私有D-Busテストは実際のモデムに接続しません。
`fake-wroomd` は送信要求を実送信せず、固定のQMI 55失敗通知に置き換えます。
実端末でこのテスト用番号へ発信・送信しないでください。

画面用の架空データを使用する場合は専用ディレクトリを指定します。

```sh
BANANUI_SMS_DIR="$PWD/build/demo-state" BANANUI_CONTACTS_DIR="$PWD/build/demo-contacts" \
  dbus-run-session -- build/fake-wroomd --demo
```

`tests/shot-app.sh` は既存の私有セッションバスの中で偽物、保存サービス、アプリをまとめて起動する補助スクリプトです。
`BANANUI_SMS_DIR` と `BANANUI_CONTACTS_DIR` に、必ずテスト用の専用ディレクトリを渡してください。
