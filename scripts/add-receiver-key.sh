#!/bin/sh
# Adds a receiver's public key (e.g. the Tab5's move-display.key.pub) to the
# Move, the same way the tool does: into ableton's authorized_keys, limited
# to starting the daemon (docs/SSH_START.md in move-display-tab5).
#   scripts/add-receiver-key.sh KEY.pub [host]     (host default: move.local)
set -eu

KEY=${1:?usage: $0 KEY.pub [host]}
HOST=${2:-move.local}
STATE=/data/UserData/move-display
DAEMON=/data/UserData/schwung/modules/tools/move-display/move-display-d

# The daemon accepts plain names ending in .pub only.
NAME=$(basename "$KEY" | tr -c 'A-Za-z0-9._\n-' '_')
case "$NAME" in *.pub) ;; *) NAME=$NAME.pub ;; esac

ssh "ableton@$HOST" "mkdir -p $STATE/keys && cat > $STATE/keys/$NAME" <"$KEY"
if ssh "ableton@$HOST" "$DAEMON --key-add $NAME"; then
    echo "Added $NAME on $HOST. Test: ssh -i ${KEY%.pub} ableton@$HOST (prints started/running/stopped)"
else
    code=$?
    case $code in
        3) echo "$KEY is not a public key line (type base64 [comment])" >&2 ;;
        *) echo "adding failed ($code); see $STATE/daemon.log on the Move" >&2 ;;
    esac
    exit $code
fi
