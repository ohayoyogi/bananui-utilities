#!/bin/sh
set -eu
export LANG=C.UTF-8
cd "$(dirname "$0")/.."
: "${BANANUI_SMS_DIR:?テスト専用の保存先を指定してください}"
: "${BANANUI_CONTACTS_DIR:?テスト専用の電話帳保存先を指定してください}"
build/fake-wroomd --demo &
fake=$!
build/kyf31-smsd --session-bus &
daemon=$!
app=
cleanup() { kill "$fake" "$daemon" ${app:+"$app"} 2>/dev/null || true; wait "$fake" "$daemon" ${app:+"$app"} 2>/dev/null || true; }
trap cleanup EXIT INT TERM
build/kyf31-messages --session-bus &
app=$!
wait "$app"
