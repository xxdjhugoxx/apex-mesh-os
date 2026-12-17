#!/usr/bin/env bash
# APEX Mesh OS 0.4.8: the first-boot setup wizard, every way out, in the simulator.
# 0.4.7 field bugs: Later on Offline maps / Skip on page 1 brought the wizard back at Welcome.
# Each path must close the wizard with setup done, still ask for the time zone, and the next
# start must NOT open it again. Run with no SD card and with a card; never with Wi-Fi.
#   scripts/apex/test-wizard-walk.sh [outdir]
set -uo pipefail
ROOT="$(cd "$(dirname "$0")/../.." && pwd)"; WEB="$ROOT/web"; BIN="$WEB/build-small/wadamesh-host"
OUT="${1:-${TMPDIR:-/tmp}/apex-wizard}"
OUT="$(realpath -m -- "${OUT:?}")"
case "$OUT" in /|/home|/home/*/|"$HOME"|"$ROOT"|"$ROOT"/*) echo "refusing to clear $OUT"; exit 2;; esac
[ "$(basename -- "$OUT")" != "" ] || exit 2
rm -rf -- "${OUT:?}"; mkdir -p -- "$OUT"
[ -x "$BIN" ] || { echo "no simulator: build web/build-small first"; exit 2; }
fail=0; n=0
# Taps on the 320x240 screen (see the docs shots): Welcome: Skip 60,162 / Get Started 212,162;
# Next 248,210; Back 48,210; a time zone row 150,95; maps step Later 132,210; channels Next 278,15.
FULL_LATER='tap 212 162|wait 1200|tap 248 210|wait 1200|tap 248 210|wait 1200|tap 150 95|wait 800|tap 248 210|wait 1500|tap 132 210|wait 2000|tap 278 15|wait 1500|tap 248 210|wait 2500'
SKIP_P1='tap 60 162|wait 1500|tap 150 95|wait 800|tap 248 210|wait 2500'
BACK_THEN_LATER='tap 212 162|wait 1200|tap 248 210|wait 1200|tap 48 210|wait 1000|tap 248 210|wait 1200|tap 248 210|wait 1200|tap 150 95|wait 800|tap 248 210|wait 1500|tap 48 210|wait 1200|tap 248 210|wait 1500|tap 132 210|wait 2000|tap 278 15|wait 1500|tap 248 210|wait 2500'
HALF='tap 212 162|wait 1200|tap 248 210|wait 1200|tap 248 210|wait 1500'   # then the power goes
run() {   # name env script -> log
  local name="$1" envs="$2" steps="$3" data="$4"
  printf 'wait 6000\n%s\nshot %s\nquit\n' "$(tr '|' '\n' <<<"$steps")" "$name" > "$OUT/$name.wada"
  ( cd "$WEB" && env ASAN_OPTIONS=detect_leaks=0:replace_intrin=0 WADA_DATA_DIR="$data" $envs timeout 90 "$BIN" \
      --headless --size 320x240 --script "$OUT/$name.wada" --shots "$OUT" ) > "$OUT/$name.log" 2>&1
  echo $?
}
check() {   # name cond...
  local name="$1"; shift; n=$((n + 1))
  local why=""
  for c in "$@"; do case "$c" in
    rc0)      [ "$(cat "$OUT/$name.rc")" = 0 ] || why="$why crash(exit $(cat "$OUT/$name.rc"))";;
    done)     grep -q "^\[setup\] close, done=1" "$OUT/$name.log" || why="$why not-finished";;
    tz)       grep -q "^\[setup\] step 3" "$OUT/$name.log" || why="$why no-time-zone-step";;
    noopen)   grep -q "^\[setup\] open" "$OUT/$name.log" && why="$why wizard-reopened";;
    open)     grep -q "^\[setup\] open" "$OUT/$name.log" || why="$why wizard-did-not-resume";;
    once)     [ "$(grep -c "^\[setup\] open" "$OUT/$name.log")" -le 1 ] || why="$why wizard-opened-twice";;
  esac; done
  if [ -z "$why" ]; then echo "PASS $name"; else echo "FAIL $name:$why"; fail=$((fail + 1)); fi
}
for sd in none card; do
  envs="WADA_NET=0"; [ $sd = none ] && envs="$envs APEX_SIM_SD=none"
  for path in FULL_LATER SKIP_P1 BACK_THEN_LATER; do
    d="$OUT/data-$sd-$path"; mkdir -p "$d"
    run "$sd-$path" "$envs" "${!path}" "$d" > "$OUT/$sd-$path.rc"
    check "$sd-$path" rc0 done tz once
    run "$sd-$path-relaunch" "$envs" "wait 3000" "$d" > "$OUT/$sd-$path-relaunch.rc"
    check "$sd-$path-relaunch" rc0 noopen
  done
  # The power goes in the middle of setup: the wizard comes back (not done), finishes, and stays closed.
  d="$OUT/data-$sd-half"; mkdir -p "$d"
  run "$sd-half" "$envs" "$HALF" "$d" > "$OUT/$sd-half.rc"; check "$sd-half" rc0 once
  run "$sd-half-resume" "$envs" "$SKIP_P1" "$d" > "$OUT/$sd-half-resume.rc"; check "$sd-half-resume" rc0 open done tz
  run "$sd-half-after" "$envs" "wait 3000" "$d" > "$OUT/$sd-half-after.rc"; check "$sd-half-after" rc0 noopen
done
echo "wizard walk: $((n - fail))/$n passed (shots and logs in $OUT)"
[ $fail -eq 0 ]
