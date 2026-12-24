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
for n in demo sem_check pipe_demo kir_test opt_demo priv_pub_demo; do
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
for f in tests/probes/broken_*.vc; do
  n="$(basename "$f" .vc)"
  if "$KINIC" check "$f" >/dev/null 2>&1; then
    bad "$n (должен падать, а проходит)"
  else ok "$n (негатив)"; fi
done

# priv из чужого файла (T-11.1): вызов обязан падать K2022 даже с import.
if "$KINIC" check examples/priv_caller.vc examples/priv_fixture.ctos >/dev/null 2>&1; then
  bad "priv_call (должен падать K2022, а проходит)"
else ok "priv_call (негатив)"; fi

# F: точные коды и число диагностик — каскадов быть не должно (F-3/F-4/F-5/F-8)
diag_expect() { # файл код ожидаемое_число_ошибок
  local f="tests/probes/$1.vc" code="$2" want="$3" out n
  out="$("$KINIC" check "$f" 2>&1)" || true
  n="$(printf '%s' "$out" | grep -c 'error\[' || true)"
  if [ "$n" = "$want" ] && printf '%s' "$out" | grep -q "$code"; then
    ok "$1 (diag $code x$want)"
  else
    bad "$1 (diag: ждали $code x$want, получили ошибок=$n)"; printf '%s\n' "$out" | head -5
  fi
}
diag_expect broken_fraction K0007 1
diag_expect broken_named_args K1016 1
diag_expect broken_phantom K1017 1
diag_expect broken_bin_digit K0003 1
diag_expect broken_unclosed K1008 1
diag_expect broken_nested_fn K2024 1

# G-8: app_entry строго один — проверяется на build (K3002/K4005), не на check
build_expect() { # файл код
  local dir="$WORK/build_$1"; mkdir -p "$dir"
  cp "tests/probes/$1.vc" "$dir/prog.vc"
  local out rc
  out="$(cd "$dir" && "$KINIC" build prog.vc -o prog 2>&1)"; rc=$?
  if [ $rc -ne 0 ] && printf '%s' "$out" | grep -q "$2"; then
    ok "$1 (build $2)"
  else
    bad "$1 (build: ждали $2, rc=$rc)"; printf '%s\n' "$out" | head -5
  fi
}
build_expect two_entries K3002
build_expect no_entry K4005

# --- known-failures (H-5): пробы AUDIT, ещё сломаны. НЕ влияют на exit code:
# секция честно печатает, что именно ещё не работает; после фаз T/O пробы
# переезжают в точные/негативные тесты (строка FIXED? — сигнал к переносу).
KF_OPEN=0; KF_FIXED=0
run_knownfail() {
  local src="$1" name mode dir
  name="$(basename "$src" .vc)"
  mode="$(head -1 "$src" | sed -n 's|.*expect-mode:[[:space:]]*||p')"
  case "$mode" in
    check-fail)
      if "$KINIC" check "$src" >/dev/null 2>&1; then
        KF_OPEN=$((KF_OPEN+1)); echo "KNOWN-FAIL $name: check проходит, а должен падать (ждёт фазу T)"
      else
        KF_FIXED=$((KF_FIXED+1)); echo "FIXED?     $name: check теперь отклоняет — перенеси в broken_*"
      fi ;;
    run-exact*)
      local marker="${mode#run-exact }"; marker="${marker#run-exact}"
      marker="$(echo "$marker" | sed 's/^ *//')"
      dir="$WORK/kf_$name"; mkdir -p "$dir"; cp examples/*.ctos "$dir"/ 2>/dev/null
      cp "$src" "$dir/prog.vc"
      if (cd "$dir" && "$KINIC" build prog.vc -o prog >/dev/null 2>&1) && \
         "$dir/prog" 2>/dev/null | grep -qxF "$marker"; then
        KF_FIXED=$((KF_FIXED+1)); echo "FIXED?     $name: печатает '$marker' — перенеси в точные тесты"
      else
        KF_OPEN=$((KF_OPEN+1)); echo "KNOWN-FAIL $name: не собирается или не печатает '$marker' (ждёт фазу T/O)"
      fi ;;
    *) echo "KNOWN-FAIL $name: нет expect-mode в первой строке" ;;
  esac
}
for f in tests/probes/knownfail/*.vc; do run_knownfail "$f"; done
echo "== known-failures: открыто=$KF_OPEN, ожидает переноса=$KF_FIXED (на PASS/FAIL не влияют) =="

echo "== итог: PASS=$PASS FAIL=$FAIL =="
[ "$FAIL" -eq 0 ]
