#!/bin/sh
# Dev deploy: build, stop a running daemon, copy the module to the Move.
#   scripts/install.sh [--no-build] [host]     (host default: move.local)
set -eu

MODULE_DIR=$(cd "$(dirname "$0")/.." && pwd)
BUILD=1
if [ "${1:-}" = "--no-build" ]; then BUILD=0; shift; fi
HOST=${1:-move.local}
DEST=/data/UserData/schwung/modules/tools/move-display

[ "$BUILD" = 1 ] && "$MODULE_DIR/scripts/build.sh"

# Stop first: the running binary would otherwise keep the old version alive.
ssh "ableton@$HOST" "if [ -x $DEST/move-display-d ]; then $DEST/move-display-d --stop; fi"
tar -C "$MODULE_DIR/dist" -cf - move-display \
    | ssh "ableton@$HOST" "mkdir -p $DEST && tar -C $(dirname $DEST) -xf -"
echo "Installed to $HOST:$DEST"
echo "First install: restart Schwung (or rescan modules) so Tools lists it."
