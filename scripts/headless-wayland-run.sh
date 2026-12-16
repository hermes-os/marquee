#!/usr/bin/env bash
# Runs a command inside a headless Weston with its GL renderer, so Qt Quick
# renders through OpenGL (Mesa's llvmpipe without a GPU) and the libmpv render
# path runs: a display-backed run with no monitor. Needs `weston`.
#
#   scripts/headless-wayland-run.sh build/v3-debug/tests/remote/tst_remote_shell
#   MARQUEE_REMOTE_SHOTS=.local/shots/desktop scripts/headless-wayland-run.sh <test>
#
# Window activation never happens in a headless compositor, so a test that
# waits for an active window (rather than an exposed one) fails here.
set -euo pipefail

if [ "$#" -eq 0 ]; then
  echo "usage: $0 <command> [arguments...]" >&2
  exit 64
fi

runtime="$(mktemp -d)"
chmod 700 "${runtime}"
export XDG_RUNTIME_DIR="${runtime}"
socket="marquee-headless"

weston --backend=headless --renderer=gl --width=1920 --height=1080 \
  --socket="${socket}" --idle-time=0 > "${runtime}/weston.log" 2>&1 &
weston_pid=$!
cleanup() {
  kill "${weston_pid}" 2>/dev/null || true
  wait "${weston_pid}" 2>/dev/null || true
  rm -rf "${runtime}"
}
trap cleanup EXIT

for _ in $(seq 1 100); do
  [ -S "${runtime}/${socket}" ] && break
  sleep 0.1
done
if [ ! -S "${runtime}/${socket}" ]; then
  echo "weston did not start:" >&2
  tail -20 "${runtime}/weston.log" >&2
  exit 1
fi

status=0
WAYLAND_DISPLAY="${socket}" QT_QPA_PLATFORM=wayland "$@" || status=$?
exit "${status}"
