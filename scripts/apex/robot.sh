#!/usr/bin/env bash
# APEX Mesh OS 0.4.8: the simulator robot under every condition (src/ui-touch/apex/ApexSimRobot.inc).
#   scripts/apex/robot.sh [--sec N] [--walk-sec N] [--jobs N] [--only cond,cond] [--out DIR]
# Each condition runs the walk (every button once) and the seeded monkey. Fails on: a crash (exit
# status, sanitizer), a hang (no DONE), the setup wizard opening by itself, a stuck screen, an
# upstream name / LAN address / 0,0 position on screen. WARN lines are listed for review.
# Exit 0 only when every run passed. Results: OUT/summary.txt, OUT/<cond>-<mode>.log
set -uo pipefail
ROOT="$(cd "$(dirname "$0")/../.." && pwd)"
WEB="$ROOT/web"
SEC=1800; WSEC=300; JOBS=3; ONLY=""; OUT="${TMPDIR:-/tmp}/apex-robot"
while [ $# -gt 0 ]; do case "$1" in
  --sec) SEC="$2"; shift 2;; --walk-sec) WSEC="$2"; shift 2;; --jobs) JOBS="$2"; shift 2;;
  --only) ONLY="$2"; shift 2;; --out) OUT="$2"; shift 2;; *) echo "unknown $1"; exit 2;; esac; done
BIN="$WEB/build-small/wadamesh-host"
[ -x "$BIN" ] || { echo "no simulator: build web/build-small first"; exit 2; }
# 2026-12-19: the build machine filled its disk (232 GB, 100 %). A long job needs room: refuse under 20 GB free.
FREE_GB=$(df -P -BG "$ROOT" | awk 'NR==2{gsub("G","",$4); print $4}')
if [ "${FREE_GB:-0}" -lt "${APEX_MIN_FREE_GB:-20}" ] && [ "${APEX_DISK_OK:-0}" != 1 ]; then
  echo "only ${FREE_GB} GB free on the disk (need ${APEX_MIN_FREE_GB:-20}): free space first (APEX_DISK_OK=1 overrides)"; exit 3; fi
OUT="$(realpath -m -- "${OUT:?}")"
case "$OUT" in /|/home|/home/*/|"$HOME"|"$ROOT"|"$ROOT"/*) echo "refusing to use $OUT"; exit 2;; esac
mkdir -p -- "$OUT"; rm -f -- "${OUT:?}"/*.log "${OUT:?}"/*.res
# A copy of the simulator: a rebuild during the run must not change it under the test.
cp -- "$BIN" "$OUT/wadamesh-host"; BIN="$OUT/wadamesh-host"
GPS='WADA_GPS=1 APEX_SIM_GPS=fix APEX_SIM_AT=25.7712,-80.1893'
# condition : environment (fresh data dir each run unless the condition brings one)
CONDS="fresh:
wifi:WADA_NET=1
nosd:APEX_SIM_SD=none
sdempty:APEX_SIM_SD=empty
sdflorida:APEX_SIM_SD=florida APEX_SIM_LISTING=1
nogps:APEX_SIM_GPS=off
gpsfix:$GPS
sleepwake:APEX_ROBOT_SLEEP=1
nosd-nowifi-gps:APEX_SIM_SD=none WADA_NET=0 $GPS
catalog-live:APEX_SIM_CATALOG=$ROOT/test/fixtures/apex/catalog-2026-12-17.txt APEX_SIM_SD=florida APEX_SIM_LISTING=1
catalog-3x:APEX_SIM_CATALOG=$OUT/catalog-3x.txt APEX_SIM_SD=florida APEX_SIM_LISTING=1
sd-damaged-pack:APEX_SIM_SD=damaged APEX_SIM_LISTING=1
sd-half-download:APEX_SIM_SD=halfdl
safe-mode:APEX_SIM_SAFE=1 APEX_SIM_SD=halfdl
soak-12h:APEX_SIM_TIME_SCALE=120 APEX_SIM_SD=florida APEX_SIM_LISTING=1 $GPS"
# 0.4.8.3: soak-12h = the T-Deck left on for 12 device hours (clocks x120, ~6 real minutes), once, in
# "soak" mode: every periodic timer fires; FAIL on a loop pass gap over 2 real s or the heap growing.
# 0.4.8 (B22): the catalog three times its 2026-12-17 size (unique ids), for headroom.
awk '/^#/ {next} {print "x0" $0; print "x1" $0; print "x2" $0}' "$ROOT/test/fixtures/apex/catalog-2026-12-17.txt" > "$OUT/catalog-3x.txt"
for d in "$ROOT"/scripts/apex/robot-data/*/; do   # data dirs saved by older releases (upgrade test)
  [ -d "$d" ] && CONDS="$CONDS
upgrade-$(basename "$d"):@$d"
done
run_one() {   # cond mode seconds env...
  local cond="$1" mode="$2" sec="$3"; shift 3
  local data="${OUT:?}/data-${cond:?}-${mode:?}"
  case "$data" in "$OUT"/data-?*) ;; *) echo "refusing to clear $data"; return 1;; esac
  rm -rf -- "${data:?}"; mkdir -p -- "$data"
  local envs="$*"
  # upgrade data: the owner's node name from the older version is user data, not our text
  if [[ "$envs" == @* ]]; then cp -a -- "${envs#@}." "$data/"; envs="APEX_ROBOT_OWN_NAME=Kaj"; fi
  local log="$OUT/$cond-$mode.log" seed=$(( $(printf '%s' "$cond$mode" | cksum | cut -d' ' -f1) % 100000 + 1 + ${APEX_ROBOT_SEED_ADD:-0} ))
  # A restart (the robot tapped Restart / Power off, or the firmware restarted itself) relaunches
  # on the same data until the time is used: a reboot in the middle of things is part of the test.
  : > "$log"
  local t0=$SECONDS left=$sec rc=0 restarts=0 round=0
  while [ $left -gt 20 ]; do
    round=$((round + 1))
    ( cd "$WEB" && env ASAN_OPTIONS=detect_leaks=0:replace_intrin=0 WADA_DATA_DIR="$data" APEX_ROBOT="$mode" \
        APEX_ROBOT_SEED="$((seed + round - 1))" APEX_ROBOT_SEC="$left" $envs timeout $((left + 90)) "$BIN" --headless --size 320x240 ) >> "$log" 2>&1
    rc=$?
    [ $rc -ne 0 ] && break
    if tail -n 20 "$log" | grep -q "^\[sim\] restart"; then restarts=$((restarts + 1)); echo "[robot] relaunch after restart $restarts" >> "$log"; left=$((sec - (SECONDS - t0))); continue; fi
    break
  done
  local res="PASS" why=""
  if [ $rc -eq 124 ]; then res="FAIL"; why="hang (no DONE in time)"
  elif [ $rc -ne 0 ]; then res="FAIL"; why="crash (exit $rc) $(grep -m1 -E 'ERROR: AddressSanitizer|runtime error|Assert|abort' "$log" | cut -c1-120)"; fi
  if ! grep -q "^\[robot\] DONE" "$log" && [ "$res" = PASS ] && [ $left -gt 20 ]; then res="FAIL"; why="ended without DONE or restart"; fi
  # The wizard: opens at most once per boot, never after setup was finished, unless the user asked (rerun).
  # (once per launch; never after "done", unless the user asked: Run setup again)
  local reopen; reopen=$(awk '/^\[robot\] relaunch/{n=0} /^\[setup\] rerun/{r=1} /^\[setup\] close, done=1/{d=1} /^\[setup\] open/{ if ((n++ > 0 || d) && !r) print "reopen"; r=0 }' "$log" | head -1)
  [ -n "$reopen" ] && { res="FAIL"; why="$why; the setup wizard opened by itself"; }
  local fails; fails=$(grep -c "^\[robot\] FAIL" "$log")
  [ "$fails" -gt 0 ] && { res="FAIL"; why="$why; $fails robot FAIL lines"; }
  local warns; warns=$(grep -c "^\[robot\] WARN" "$log")
  # Steps over every launch (a relaunch starts its count again): the last beat / DONE of each.
  local steps; steps=$(awk '/^\[robot\] start/{t+=last; last=0} /^\[robot\] beat /{last=$3} /^\[robot\] DONE/{sub(/.*steps=/,""); last=$1+0} END{print t+last+0}' "$log")
  # 0.4.8: a run that did (almost) nothing is not a pass. Minimum steps per minute of run time.
  local per_min; [ "$mode" = walk ] && per_min="${APEX_ROBOT_MIN_WALK:-40}" || per_min="${APEX_ROBOT_MIN_MONKEY:-60}"
  [ "$mode" = soak ] && per_min=20
  local min_steps=$(( sec * per_min / 60 ))
  if [ "$res" = PASS ] && [ "${steps:-0}" -lt "$min_steps" ]; then res="FAIL"; why="$why; only ${steps:-0} steps (minimum $min_steps)"; fi
  printf '%-22s %-6s %-4s steps=%-6s restarts=%-3s warns=%-3s seed=%-6s %s\n' "$cond" "$mode" "$res" "${steps:-0}" "$restarts" "$warns" "$seed" "$why" > "$OUT/$cond-$mode.res"
}
export -f run_one; export OUT WEB BIN
LIST=()
while IFS= read -r line; do
  cond="${line%%:*}"; envs="${line#*:}"
  [ -n "$ONLY" ] && [[ ",$ONLY," != *",$cond,"* ]] && continue
  if [[ "$cond" == soak-* ]]; then LIST+=("$cond soak ${APEX_SOAK_SEC:-400} $envs"); continue; fi
  LIST+=("$cond walk $WSEC $envs" "$cond monkey $SEC $envs")
done <<< "$CONDS"
printf '%s\n' "${LIST[@]}" | xargs -P "$JOBS" -I{} bash -c 'run_one {}'
{ echo "APEX robot $(date -u '+%F %T') UTC  monkey ${SEC}s, walk ${WSEC}s per condition"; cat "$OUT"/*.res; } > "$OUT/summary.txt"
cat "$OUT/summary.txt"
echo "--- WARN (for review)"; grep -h "^\[robot\] WARN" "$OUT"/*.log | sort | uniq -c | sort -rn | head -40
echo "--- FAIL"; grep -h "^\[robot\] FAIL" "$OUT"/*.log | sort | uniq -c | sort -rn | head -40
# 2026-12-19: keep the disk small. A passing run keeps its .res and the summary (and the simulator copy,
# which release.sh compares to reuse a run); its log and data folder go. A FAILED run keeps everything.
for res in "$OUT"/*.res; do
  grep -q " PASS " "$res" || continue
  b="$(basename -- "$res" .res)"; c="${b%-*}"; m="${b##*-}"
  rm -f -- "${OUT:?}/${b:?}.log"
  rm -rf -- "${OUT:?}/data-${c:?}-${m:?}"
done
! grep -q " FAIL " "$OUT"/*.res
