#!/bin/sh
set -eu
export LANG=C.UTF-8
cd "$(dirname "$0")/../../.."
: "${BANANUI_SMS_DIR:?テスト専用の保存先を指定してください}"
: "${BANANUI_CONTACTS_DIR:?テスト専用の電話帳保存先を指定してください}"
_build-suite/apps/messages/fake-wroomd --demo &
fake=$!
_build-suite/apps/messages/bananui-smsd --session-bus &
daemon=$!
app=
cleanup() { kill "$fake" "$daemon" ${app:+"$app"} 2>/dev/null || true; wait "$fake" "$daemon" ${app:+"$app"} 2>/dev/null || true; }
trap cleanup EXIT INT TERM
_build-suite/apps/messages/bananui-messages --session-bus &
app=$!
wait "$app"
