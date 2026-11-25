#!/bin/sh
# Use only the private bus made by shot.sh; there is no modem in this preview.
set -eu
export DBUS_SYSTEM_BUS_ADDRESS="$DBUS_SESSION_BUS_ADDRESS"
repo=$(CDPATH= cd -- "$(dirname -- "$0")/../../.." && pwd)
exec "$repo/_build-suite/apps/contacts/bananui-contacts" --session-bus
