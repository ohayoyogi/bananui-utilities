#!/bin/sh
# Development-only screenshots with isolated fake personal data and shared memory.
set -eu
repo=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
cd "$repo"
mkdir -p build/shot-shm build/shot-config/bananui build/shot-data ../shots/contacts
cc -shared -fPIC ../tools/headless-shm.c -ldl -o build/headless-shm.so
cat > build/shot-config/bananui/shell.ini <<'INI'
[power]
dim-after=0
blank-after=0
suspend-after-blank=0
INI
export BANANUI_CONTACTS_DIR="$repo/build/preview-state"
if [ ! -e "$BANANUI_CONTACTS_DIR/contacts.ini" ]; then build/contacts-demo-data; fi
export SHOT_RUNTIME_DIR=/tmp/xdg-contacts
export XDG_CONFIG_HOME="$repo/build/shot-config" XDG_DATA_HOME="$repo/build/shot-data"
export BANANUI_TEST_SHM_DIR="$repo/build/shot-shm" LD_PRELOAD="$repo/build/headless-shm.so"
export APP="$repo/tests/preview-app.sh"
../tools/shot.sh "$repo/../shots/contacts/final" \
 '-k Return -k F1 -k Return' \
 '-k Return' \
 '-k F2 -k BackSpace -k Right' \
 '-k Return' \
 '-k F1 -k Down -k Return'
