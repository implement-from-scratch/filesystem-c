#!/bin/sh
# Integration tests: drive minifs on an image and compare with a model.
# Usage: tests/integration.sh ./minifs [wrapper...]
set -eu
APP=$1
shift
case "$APP" in
    /*) ;;
    *) APP="$(pwd)/$APP" ;;
esac
HERE=$(cd "$(dirname "$0")" && pwd)
exec python3 "$HERE/integration.py" "$APP" "$@"
