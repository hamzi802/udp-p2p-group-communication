#!/bin/sh
set -eu

# Optional command-line mode:
# docker run IMAGE --cli --port 9000 ...
if [ "${1:-}" = "--cli" ]; then
    shift
    exec /app/build/apps/peer/peer "$@"
fi

# Default mode: launch the browser GUI.
exec python3 /app/apps/peer/gui.py \
    --peer-bin /app/build/apps/peer/peer \
    --web-port "${WEB_PORT:-6080}" \
    --data-dir "${PEER_DATA_DIR:-/data}" \
    --no-browser \
    "$@"
