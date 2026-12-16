#!/bin/bash
# PC stats viewer window over noVNC (plans/PC_STATS_VIEWER_PLAN.md D20).
# Usage: ./viewer.sh [BATCH ...]      e.g. ./viewer.sh bc_l4macro_6k bc_l4macro_6k_b7c
# Then open http://localhost:6080/vnc.html
#
# Reuses the image's display stack unchanged: /entrypoint.sh with no arguments keeps
# Xvfb (:99), x11vnc and noVNC up; it runs in the background and the viewer draws on :99.

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
CONTAINER_DIR="/home/user${SCRIPT_DIR#$HOME}"

# noVNC takes one viewer at a time: don't start while something (the game) holds 6080.
if docker ps --format '{{.Ports}}' | grep -q ':6080->'; then
    echo "[!] A running container already publishes port 6080 (the game?). Stop it first."
    exit 1
fi

ARGS=""
for b in "$@"; do ARGS+=" $(printf '%q' "$b")"; done

echo "[*] PC stats viewer: http://localhost:6080/vnc.html  (Ctrl+C to stop)"
# 6080 is an unauthenticated x11vnc session: bind it to loopback only.
docker run --rm -it -v "$HOME":/home/user -p 127.0.0.1:6080:6080 rpg_map -c "
  /entrypoint.sh '$CONTAINER_DIR' >/dev/null 2>&1 &
  for i in \$(seq 50); do [ -S /tmp/.X11-unix/X99 ] && break; sleep 0.2; done; sleep 1
  cd '$CONTAINER_DIR' && DISPLAY=:99 python3 analysis/viewer$ARGS"
