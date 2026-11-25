#!/bin/sh
set -eu
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
"$1" "$tmp/pattern.avi"
"$2" "$tmp/pattern.avi"
