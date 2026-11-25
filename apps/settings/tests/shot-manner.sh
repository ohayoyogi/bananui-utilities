#!/bin/sh
set -eu
cd "$(dirname "$0")/../../.."
_build-suite/apps/settings/settings-mock-feedback &
mock=$!
app=
cleanup() {
    [ -z "$app" ] || kill "$app" 2>/dev/null || true
    kill "$mock" 2>/dev/null || true
}
trap cleanup EXIT INT TERM
sleep 1
_build-suite/apps/settings/bananui-settings &
app=$!
wait "$app"
