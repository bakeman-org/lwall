#!/usr/bin/env bash
# lwall web-plugin smoke tests. Run from the project root.
set -u
cd "$(dirname "$0")/.."
BIN=./lwall
PASS=0 FAIL=0
ok()   { echo "PASS: $1"; PASS=$((PASS+1)); }
fail() { echo "FAIL: $1"; FAIL=$((FAIL+1)); }

echo "== build =="
./build-lwall.sh >/dev/null 2>&1 && ok "build" || fail "build"

echo "== cli =="
$BIN --help  | grep -q -- '--script' && ok "--help" || fail "--help"
$BIN --version | grep -q 'lwall' && ok "--version" || fail "--version"

echo "== static page renders (snapshot produced) =="
timeout 5 $BIN -s tests/pages/01-static.html -g 480x300+0+0 --fps 10 \
  >/tmp/lw-t-static.log 2>&1
grep -q 'serving dist\|loading http' /tmp/lw-t-static.log && ok "static http server" || fail "static http server"

echo "== animated page =="
timeout 5 $BIN -s tests/pages/02-animated.html -g 480x300+0+0 --fps 10 \
  >/tmp/lw-t-anim.log 2>&1
grep -q 'loading http' /tmp/lw-t-anim.log && ok "animated page load" || fail "animated page load"

echo "== interactive page =="
timeout 5 $BIN -s tests/pages/03-interactive.html -g 480x300+0+0 --fps 10 \
  >/tmp/lw-t-int.log 2>&1
grep -q 'interaction on' /tmp/lw-t-int.log && ok "interaction on" || fail "interaction on"

echo "== input coordinate plumbing =="
rm -f /tmp/lwall-input.log
if command -v xdotool >/dev/null; then
  timeout 8 $BIN -s tests/pages/input-probe.lua -g 1920x1080+0+0 -l top --fps 10 \
    >/dev/null 2>&1 & P=$!
  sleep 3
  xdotool mousemove --sync 300 300 2>/dev/null || true
  xdotool mousemove --sync 400 400 2>/dev/null || true
  sleep 2
  kill $P 2>/dev/null; wait $P 2>/dev/null
  grep -q 'EVENT motion x=' /tmp/lwall-input.log 2>/dev/null && \
    ok "input events dispatch with coordinates" || fail "input events dispatch with coordinates"
else
  echo "SKIP: xdotool not available"
fi

echo "== injected click (press/release with coords) =="
rm -f /tmp/lwall-input.log
env LWALL_TEST_CLICK=100,120 timeout 4 $BIN -s tests/pages/input-probe.lua \
  -g 400x300+0+0 --fps 10 >/dev/null 2>&1
grep -q 'EVENT press x=100.0 y=120.0' /tmp/lwall-input.log 2>/dev/null && \
  grep -q 'EVENT release x=100.0 y=120.0' /tmp/lwall-input.log 2>/dev/null && \
  ok "click press/release with coordinates" || fail "click press/release with coordinates"

echo "== wayland button mapping =="
cat > /tmp/lw-btn-test.c <<'EOF'
#include <stdio.h>
#include <assert.h>
#include <stdint.h>
int wl_button_to_gdk(uint32_t b);
int main(void) {
  assert(wl_button_to_gdk(272) == 1);  /* left   */
  assert(wl_button_to_gdk(273) == 3);  /* right  */
  assert(wl_button_to_gdk(274) == 2);  /* middle */
  assert(wl_button_to_gdk(275) == 8);  /* back   */
  assert(wl_button_to_gdk(276) == 9);  /* fwd    */
  puts("button mapping ok");
  return 0;
}
EOF
# Extract the pure mapping function from the source (avoids linking stubs).
sed -n '/^int wl_button_to_gdk/,/^}/p' src/backend_wayland.c >> /tmp/lw-btn-test.c
cc -O2 -o /tmp/lw-btn-test /tmp/lw-btn-test.c 2>/dev/null && \
  /tmp/lw-btn-test | grep -q 'ok' && ok "wayland button mapping" || fail "wayland button mapping"
rm -f /tmp/lw-btn-test /tmp/lw-btn-test.c

echo "== es modules + fetch (page served over http) =="
timeout 5 $BIN -s tests/pages -g 480x300+0+0 --fps 10 \
  >/tmp/lw-t-mod.log 2>&1
grep -q 'serving dist' /tmp/lw-t-mod.log && ok "dist directory serving" || fail "dist directory serving"

echo "== dist directory (lofi-engine) =="
if [ -d lofi-engine-frontend-dist ]; then
  timeout 8 $BIN -s lofi-engine-frontend-dist -g 480x300+0+0 --fps 10 \
    >/tmp/lw-t-lofi.log 2>&1
  grep -q 'serving dist' /tmp/lw-t-lofi.log && ok "lofi dist load" || fail "lofi dist load"
  grep -q 'audio unlock' /tmp/lw-t-lofi.log && ok "audio unlock injected" || fail "audio unlock injected"
else
  echo "SKIP: lofi dist not present"
fi

echo
echo "RESULT: $PASS passed, $FAIL failed"
[ $FAIL -eq 0 ]
