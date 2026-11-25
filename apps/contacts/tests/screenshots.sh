#!/bin/sh
# Development-only screenshots with isolated personal data and shared memory.
set -eu
repo=$(CDPATH= cd -- "$(dirname -- "$0")/../../.." && pwd)
build="$repo/_build-suite"
state="$build/contacts-shot"
mkdir -p "$state/shm" "$state/config/bananui" "$state/data" "$state/contacts" "$repo/../shots/contacts"
cc -shared -fPIC "$repo/../tools/headless-shm.c" -ldl -o "$state/headless-shm.so"
cat > "$state/config/bananui/shell.ini" <<'INI'
[power]
dim-after=0
blank-after=0
suspend-after-blank=0
INI
export BANANUI_CONTACTS_DIR="$state/contacts"
if [ ! -e "$BANANUI_CONTACTS_DIR/contacts.ini" ]; then "$build/apps/contacts/contacts-demo-data"; fi
export SHOT_RUNTIME_DIR=${SHOT_RUNTIME_DIR:-/tmp/xdg-contacts}
export XDG_CONFIG_HOME="$state/config" XDG_DATA_HOME="$state/data"
export BANANUI_TEST_SHM_DIR="$state/shm" LD_PRELOAD="$state/headless-shm.so"
export APP="$repo/apps/contacts/tests/preview-app.sh"
"$repo/../tools/shot.sh" "$repo/../shots/contacts/final" \
 '-k Return -k F1 -k Return' \
 '-k Return' \
 '-k F2 -k BackSpace -k Right' \
 '-k Return' \
 '-k F1 -k Down -k Return'
