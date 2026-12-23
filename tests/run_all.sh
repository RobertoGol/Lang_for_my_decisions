#!/usr/bin/env bash
# Регрессионный харнесс KINII (задача H-1/H-2 из TASKS.md).
# Собирает kinic напрямую g++ (CMake не обязателен), гоняет:
#  - точные тесты: examples/*.vc + tests/probes/*.vc против tests/expected/*.out
#  - smoke-тесты: modern/map_demo/for_map_demo (вывод содержит маркер)
#  - негативные тесты: broken_*.vc обязаны падать с кодом != 0
# Использование: bash tests/run_all.sh   (из корня репозитория)
set -u
cd "$(dirname "$0")/.." || exit 2
CXX="${CXX:-g++}"
WORK="$(mktemp -d)"
trap 'rm -rf "$WORK"' EXIT
KINIC="$WORK/kinic"
echo "== сборка kinic =="
"$CXX" -std=c++20 -O2 -Icompiler/include compiler/src/*.cpp -o "$KINIC" || { echo "FAIL: kinic не собрался"; exit 1; }

PASS=0; FAIL=0
ok()   { PASS=$((PASS+1)); echo "ok   $1"; }
bad()  { FAIL=$((FAIL+1)); echo "FAIL $1"; }

# --- точные тесты ---
run_exact() {
  local src="$1" name="$2"
  local dir="$WORK/$name"; mkdir -p "$dir"
  cp examples/*.ctos "$dir"/ 2>/dev/null
  cp "$src" "$dir/prog.vc"
  (cd "$dir" && "$KINIC" build prog.vc -o prog >/dev/null 2>&1) \
    || { bad "$name (build)"; return; }
  local out; out="$("$dir/prog" 2>&1)" || { bad "$name (run)"; return; }
  if [ "$out" = "$(cat "tests/expected/$name.out")" ]; then ok "$name"; else
    bad "$name (output)"; echo "--- ожидается:"; cat "tests/expected/$name.out"; echo "--- получено:"; echo "$out"
  fi
}
for f in tests/probes/*.vc; do
  n="$(basename "$f" .vc)"
  [ -f "tests/expected/$n.out" ] && run_exact "$f" "$n"
done
for n in demo sem_check pipe_demo kir_test opt_demo; do
  run_exact "examples/$n.vc" "$n"
done

# --- smoke-тесты (маркер в выводе; полный вывод недетерминирован: rnd/время/порядок map) ---
run_smoke() {
  local n="$1" marker="$2"
  local dir="$WORK/$n"; mkdir -p "$dir"; cp examples/*.ctos "$dir"/
  cp "examples/$n.vc" "$dir/prog.vc"
  (cd "$dir" && "$KINIC" build prog.vc -o prog >/dev/null 2>&1) \
    || { bad "$n (build)"; return; }
  if "$dir/prog" 2>&1 | grep -qF "$marker"; then ok "$n (smoke)"; else bad "$n (smoke: нет маркера)"; fi
}
run_smoke modern "готово"
run_smoke map_demo "столица греции"
run_smoke for_map_demo "сумма через fn с map-параметром"

# --- негативные тесты: check обязан падать ---
for n in broken broken_parse broken_sema broken_break; do
  if "$KINIC" check "examples/$n.vc" examples/util.ctos examples/util2.ctos >/dev/null 2>&1; then
    bad "$n (должен падать, а проходит)"
  else ok "$n (негатив)"; fi
done

echo "== итог: PASS=$PASS FAIL=$FAIL =="
[ "$FAIL" -eq 0 ]
