#!/usr/bin/env bash
# Регрессионный харнесс KINII (задача H-1/H-2 из TASKS.md).
# Собирает kinic напрямую g++ (CMake не обязателен), гоняет:
#  - точные тесты: examples/*.vc + tests/probes/*.vc против tests/expected/*.out
#  - smoke-тесты: modern/map_demo/for_map_demo (вывод содержит маркер)
#  - негативные тесты: broken_*.vc обязаны падать с кодом != 0
# Использование: bash tests/run_all.sh [подстрока]   (из корня репозитория)
# С подстрокой гоняются только тесты, чьё имя её содержит (kinic test <имя>).
set -u
cd "$(dirname "$0")/.." || exit 2
FILTER="${1:-}"
want() {
  [ -z "$FILTER" ] && return 0
  case "$1" in *"$FILTER"*) return 0 ;; *) return 1 ;; esac
}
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
  if [ "$out" != "$(cat "tests/expected/$name.out")" ]; then
    bad "$name (output)"; echo "--- ожидается:"; cat "tests/expected/$name.out"; echo "--- получено:"; echo "$out"
    return
  fi
  # O-4.1: сборка без оптимизатора (--no-opt) обязана дать тот же вывод
  if (cd "$dir" && "$KINIC" build prog.vc -o prog_noopt --no-opt >/dev/null 2>&1) \
     && [ "$("$dir/prog_noopt" 2>&1)" = "$out" ]; then
    ok "$name"
  else
    bad "$name (opt-эквивалентность)"
  fi
}
for f in tests/probes/*.vc; do
  n="$(basename "$f" .vc)"
  want "$n" || continue
  [ -f "tests/expected/$n.out" ] && run_exact "$f" "$n"
done
for n in demo sem_check pipe_demo kir_test opt_demo priv_pub_demo; do
  want "$n" || continue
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
want modern && run_smoke modern "готово"
want map_demo && run_smoke map_demo "столица греции"
want for_map_demo && run_smoke for_map_demo "сумма через fn с map-параметром"

# --- негативные тесты: check обязан падать ---
for n in broken broken_parse broken_sema broken_break; do
  want "$n" || continue
  if "$KINIC" check "examples/$n.vc" examples/util.ctos examples/util2.ctos >/dev/null 2>&1; then
    bad "$n (должен падать, а проходит)"
  else ok "$n (негатив)"; fi
done
for f in tests/probes/broken_*.vc; do
  n="$(basename "$f" .vc)"
  want "$n" || continue
  if "$KINIC" check "$f" >/dev/null 2>&1; then
    bad "$n (должен падать, а проходит)"
  else ok "$n (негатив)"; fi
done

# priv из чужого файла (T-11.1): вызов обязан падать K2022 даже с import.
if want priv_call; then
  if "$KINIC" check examples/priv_caller.vc examples/priv_fixture.ctos >/dev/null 2>&1; then
    bad "priv_call (должен падать K2022, а проходит)"
  else ok "priv_call (негатив)"; fi
fi

# F: точные коды и число диагностик — каскадов быть не должно (F-3/F-4/F-5/F-8)
diag_expect() { # файл код ожидаемое_число_ошибок
  want "$1" || return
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
diag_expect broken_signed_overflow K2005 1
diag_expect broken_char_literal K0012 1
diag_expect broken_async K1018 1
diag_expect broken_string_method K3001 1
diag_expect broken_lambda_capture K2025 1
diag_expect broken_list_size_prop K2007 1
diag_expect broken_string_size_prop K2007 1
diag_expect broken_map_bad_prop K2007 1
diag_expect broken_bare_method_len K2007 1
diag_expect broken_chained_size_prop K2007 1
diag_expect broken_map_method_arg K2003 1
diag_expect broken_channel_in_list K2003 1
diag_expect broken_channel_in_map K2003 1
diag_expect broken_print_list K3001 1
diag_expect broken_lambda_channel_capture K2003 1
diag_expect broken_string_plus_list K3001 1
diag_expect broken_comprehension_channel K2003 1
diag_expect broken_channel_param_container K2003 1
diag_expect broken_lambda_selfref K2025 1
diag_expect broken_channel_type K2003 1
diag_expect broken_channel_copy K2003 1

# N-4/N-3: freestanding Linux без libc — образ печатает сам (syscall-прелюдия)
if want "fs_linux_hello"; then
  if "$KINIC" build tests/probes/fs_linux_hello.vc --freestanding --target linux -o "$WORK/fs_linux_hello" >/dev/null 2>&1; then
    got="$("$WORK/fs_linux_hello" 2>/dev/null)"
    exp="$(printf '333\n43\n444\nfs-ok\n42')"
    if [ "$got" = "$exp" ]; then ok "fs_linux_hello (freestanding Linux)"; else bad "fs_linux_hello (вывод разошёлся: '$got')"; fi
  else
    bad "fs_linux_hello (freestanding-сборка упала)"
  fi
fi
# N-2.2: словарь в freestanding — честный K3001 на build под флагом
if want "broken_fs_map"; then
  out="$("$KINIC" build examples/broken_fs_map.vc --freestanding --target linux -o "$WORK/broken_fs_map" 2>&1)"; ec=$?
  if [ "$ec" != "0" ] && printf '%s' "$out" | grep -q "K3001"; then
    ok "broken_fs_map (негатив K3001)"
  else
    bad "broken_fs_map (ждали отказ K3001, exit=$ec)"
  fi
fi

# M-2.3: ctos-bc — золотой байтовый вектор bootlog-минимума (байт-в-байт)
if want "bootlog_bc"; then
  if "$KINIC" build tests/probes/bootlog_bc.vc --backend ctos-bc -o "$WORK/bootlog_bc.ctos" >/dev/null 2>&1 &&
     cmp -s "$WORK/bootlog_bc.ctos" tests/expected/bootlog_bc.ctos; then
    ok "bootlog_bc (ctos-bc золотой вектор)"
  else
    bad "bootlog_bc (ctos-bc: сборка или байты разошлись с эталоном)"
  fi
fi
# ST-2.1: лексер стадии-1 на KINII-S — золотой вектор (поведение — VM MiniOS)
if want "stage1_lexer"; then
  if "$KINIC" build bootstrap/stage1_lexer.vc --backend ctos-bc -o "$WORK/stage1_lexer.ctos" >/dev/null 2>&1 &&
     cmp -s "$WORK/stage1_lexer.ctos" tests/expected/stage1_lexer.ctos; then
    ok "stage1_lexer (ctos-bc золотой вектор)"
  else
    bad "stage1_lexer (ctos-bc: сборка или байты разошлись с эталоном)"
  fi
fi
# ST-2.2/ST-2.3/ST-4.4/A-1: парсер, кодогенератор, selftest и bootlog-порт — золотые векторы (VM MiniOS)
for _p in stage1_parser stage1 stage1_selftest bootlog_full; do
  if want "$_p"; then
    if "$KINIC" build "bootstrap/${_p}.vc" --backend ctos-bc -o "$WORK/${_p}.ctos" >/dev/null 2>&1 &&
       cmp -s "$WORK/${_p}.ctos" "tests/expected/${_p}.ctos"; then
      ok "${_p} (ctos-bc золотой вектор)"
    else
      bad "${_p} (ctos-bc: сборка или байты разошлись с эталоном)"
    fi
  fi
done
# ST-2.4: ctos-bc списки и sys-поток — золотые векторы (поведение — VM MiniOS)
for _p in ctos_list ctos_sys_stream; do
  if want "$_p"; then
    if "$KINIC" build "tests/probes/${_p}.vc" --backend ctos-bc -o "$WORK/${_p}.ctos" >/dev/null 2>&1 &&
       cmp -s "$WORK/${_p}.ctos" "tests/expected/${_p}.ctos"; then
      ok "${_p} (ctos-bc золотой вектор)"
    else
      bad "${_p} (ctos-bc: сборка или байты разошлись с эталоном)"
    fi
  fi
done
# M-2: неподдерживаемое в ctos-bc — честный отказ на build, файла нет
# DOC-3.1: learn-сниппеты собираются и печатают эталонный вывод
for _f in examples/learn/*.vc; do
  _n=$(basename "$_f" .vc)
  if want "learn_$_n"; then
    if "$KINIC" build "$_f" -o "$WORK/$_n" >/dev/null 2>&1 &&
       "$WORK/$_n" > "$WORK/$_n.got" 2>/dev/null &&
       cmp -s "$WORK/$_n.got" "tests/expected/learn_$_n.out"; then
      ok "learn_$_n (сниппет компилируется и работает)"
    else
      bad "learn_$_n (сборка или вывод разошлись с эталоном)"
    fi
  fi
done
if want "ctos_mul_unsupported"; then
  rm -f "$WORK/bad.ctos"
  if "$KINIC" build tests/probes/ctos_mul_unsupported.vc --backend ctos-bc -o "$WORK/bad.ctos" >/dev/null 2>&1; then
    bad "ctos_mul_unsupported (должен отказывать K3001, а собрал)"
  elif [ -e "$WORK/bad.ctos" ]; then
    bad "ctos_mul_unsupported (отказ, но файл записан)"
  else
    ok "ctos_mul_unsupported (честный K3001 без файла)"
  fi
fi

# L-12: гонка в isolate — предупреждение K2026, check при этом успешен (exit 0)
if want "isolate_race_warn"; then
  out="$("$KINIC" check tests/probes/isolate_race_warn.vc 2>&1)"; ec=$?
  n="$(printf '%s' "$out" | grep -c 'warning\[K2026\]' || true)"
  if [ "$n" = "1" ] && [ "$ec" = "0" ]; then
    ok "isolate_race_warn (warning K2026 x1)"
  else
    bad "isolate_race_warn (warning: ждали K2026 x1 и exit 0, получили n=$n exit=$ec)"; printf '%s\n' "$out" | head -5
  fi
fi

# G-8: app_entry строго один — проверяется на build (K3002/K4005), не на check
build_expect() { # файл код
  want "$1" || return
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
build_expect dead_forbidden K3001

# O-2: мёртвый let определяется СВОЕЙ областью, а не файлом целиком
if want opt_dead_scope; then
opt_out="$("$KINIC" opt tests/probes/opt_dead_scope.vc 2>&1)" || true
n_victim="$(printf '%s' "$opt_out" | grep -c "мёртвый код: 'victim'" || true)"
if [ "$n_victim" = "1" ]; then
  ok "opt_dead_scope (scope x1)"
else
  bad "opt_dead_scope (scope: ждали 1 удаление victim, получили $n_victim)"
  printf '%s\n' "$opt_out" | head -5
fi
fi

# S: рантайм-поведение (panic/отсутствующий ключ/stdin/exit) — не точный stdout
run_custom() { # имя -> путь собранного prog или пусто
  local dir="$WORK/custom_$1"; mkdir -p "$dir"
  cp "tests/probes/$1.vc" "$dir/prog.vc"
  if (cd "$dir" && "$KINIC" build prog.vc -o prog >/dev/null 2>&1); then echo "$dir/prog"; else echo ""; fi
}
run_checked() { # имя prog... — запуск с захватом out/rc в переменные OUT/RC
  OUT="$("$@" 2>&1)"; RC=$?
}
if want panic_probe; then
p="$(run_custom panic_probe)"; OUT=""; RC=-1; [ -n "$p" ] && run_checked "$p"
if [ -n "$p" ] && [ $RC -ne 0 ] && printf '%s' "$OUT" | grep -q "panic:"; then ok "panic_probe (panic exit)"; else bad "panic_probe (panic exit: rc=$RC)"; fi
fi
if want missing_key; then
p="$(run_custom missing_key)"; OUT=""; RC=-1; [ -n "$p" ] && run_checked "$p"
if [ -n "$p" ] && [ $RC -ne 0 ] && printf '%s' "$OUT" | grep -q "нет ключа" && ! printf '%s' "$OUT" | grep -q "after"; then ok "missing_key (panic S-5.2)"; else bad "missing_key (panic S-5.2: rc=$RC)"; fi
fi
if want read_int_probe; then
p="$(run_custom read_int_probe)"; OUT=""; RC=-1
if [ -n "$p" ]; then OUT="$(printf '41\n' | "$p" 2>&1)"; RC=$?; fi
if [ -n "$p" ] && [ $RC -eq 0 ] && printf '%s' "$OUT" | grep -qF "число? 42"; then ok "read_int_probe (stdin)"; else bad "read_int_probe (stdin: rc=$RC)"; fi
fi
if want sys_exit_probe; then
p="$(run_custom sys_exit_probe)"; OUT=""; RC=-1; [ -n "$p" ] && run_checked "$p"
if [ -n "$p" ] && [ $RC -eq 4 ] && printf '%s' "$OUT" | grep -q "before" && ! printf '%s' "$OUT" | grep -q "after"; then ok "sys_exit_probe (exit 4)"; else bad "sys_exit_probe (exit 4: rc=$RC)"; fi
fi

# E-7: fmt идемпотентен на всех примерах/пробах; битый ввод — отказ, файл цел
if want fmt; then
fmt_ok=1
for f in examples/*.vc tests/probes/*.vc; do
  case "$f" in *broken*) continue;; esac
  "$KINIC" fmt "$f" > "$WORK/fmt1.out" 2>/dev/null || { fmt_ok=0; echo "::error title=fmt-parse::$f"; break; }
  "$KINIC" fmt "$WORK/fmt1.out" > "$WORK/fmt2.out" 2>/dev/null || { fmt_ok=0; echo "::error title=fmt-second::$f"; break; }
  cmp -s "$WORK/fmt1.out" "$WORK/fmt2.out" || { fmt_ok=0; echo "::error title=fmt-idem::$f"; break; }
done
if [ $fmt_ok -eq 1 ]; then ok "fmt (idempotent)"; else bad "fmt (idempotent)"; fi
fi
if want fmt_broken; then
cp tests/probes/broken_fraction.vc "$WORK/fmt_broken.vc"
sum_before="$(md5sum "$WORK/fmt_broken.vc" | awk '{print $1}')"
"$KINIC" fmt -i "$WORK/fmt_broken.vc" >/dev/null 2>&1; fmt_rc=$?
sum_after="$(md5sum "$WORK/fmt_broken.vc" | awk '{print $1}')"
if [ $fmt_rc -ne 0 ] && [ "$sum_before" = "$sum_after" ]; then ok "fmt_broken (exit!=0, untouched)"; else bad "fmt_broken (exit!=0, untouched: rc=$fmt_rc)"; fi
fi

# Фаза B: CLI — help, --target, kinic run, project.kinii, пропуск пересборки, kinic test
if want help_snapshot; then
  h_out="$("$KINIC" help 2>&1)"; h_ok=1
  for needle in "kinic run" "kinic test" "--target" "--force" "Коды выхода" "kinic fmt"; do
    printf '%s' "$h_out" | grep -qF -- "$needle" || { h_ok=0; echo "::error title=help::$needle отсутствует"; }
  done
  if [ $h_ok -eq 1 ]; then ok "help_snapshot"; else bad "help_snapshot"; fi
fi
if want target_bogus; then
  "$KINIC" build --target bogus examples/demo.vc >/dev/null 2>&1; t_rc=$?
  if [ $t_rc -eq 2 ]; then ok "target_bogus (usage 2)"; else bad "target_bogus (rc=$t_rc, ждали 2)"; fi
fi
if want target_win; then
  tdir="$WORK/target_win"; mkdir -p "$tdir"; cp tests/probes/sys_args.vc "$tdir/prog.vc"
  (cd "$tdir" && "$KINIC" build --target win prog.vc >/dev/null 2>&1)
  if [ -f "$tdir/kinic_build/prog.exe" ]; then ok "target_win (.exe)"; else bad "target_win (.exe не найден)"; ls "$tdir/kinic_build" 2>/dev/null; fi
  (cd "$tdir" && "$KINIC" build prog.vc >/dev/null 2>&1)
  if [ -f "$tdir/kinic_build/prog" ]; then ok "target_default (без .exe)"; else bad "target_default (жду без .exe)"; fi
fi
if want run_cmd; then
  rdir="$WORK/run_cmd"; mkdir -p "$rdir"
  cat > "$rdir/args.vc" <<'EOF'
app_entry {
    let a = sys.args();
    print(a.len());
    if (a.len() > 0) {
        print(a[0]);
    }
}
EOF
  cat > "$rdir/exit4.vc" <<'EOF'
app_entry {
    sys.exit(4);
}
EOF
  r_out="$(cd "$rdir" && "$KINIC" run args.vc -- one two 2>&1)"; r_rc=$?
  if [ $r_rc -eq 0 ] && printf '%s\n' "$r_out" | grep -qx "2" && printf '%s\n' "$r_out" | grep -qx "one"; then ok "run_cmd (args)"; else bad "run_cmd (args: rc=$r_rc)"; printf '%s\n' "$r_out" | tail -5; fi
  r_out2="$(cd "$rdir" && "$KINIC" run args.vc -- --color 2>&1)"; r_rc2=$?
  if [ $r_rc2 -eq 0 ] && printf '%s\n' "$r_out2" | grep -qxF -- "--color"; then ok "run_cmd (аргумент после --)"; else bad "run_cmd (--color после --: rc=$r_rc2)"; fi
  (cd "$rdir" && "$KINIC" run exit4.vc >/dev/null 2>&1); r_rc4=$?
  if [ $r_rc4 -eq 4 ]; then ok "run_cmd (exit passthrough 4)"; else bad "run_cmd (exit: rc=$r_rc4, ждали 4)"; fi
fi
if want project_parse; then
  pdir="$WORK/project_parse"; mkdir -p "$pdir/src/deep" "$pdir/lib"
  printf 'app_entry {\n    print(helper());\n    print(deep_fn());\n}\n' > "$pdir/main.vc"
  printf 'fn helper() -> u32 {\n    return 7;\n}\n' > "$pdir/lib/helper.vc"
  printf 'fn deep_fn() -> u32 {\n    return 9;\n}\n' > "$pdir/src/deep/util.vc"
  cat > "$pdir/project.kinii" <<'EOF'
// проект: глобы, папка, комментарии после значений
files: src/**/*.vc, lib/ // общие модули

entry: main.vc // точка входа
EOF
  if (cd "$pdir" && "$KINIC" check . >/dev/null 2>&1); then ok "project_parse (glob/dir/comments)"; else bad "project_parse (glob/dir/comments)"; (cd "$pdir" && "$KINIC" check . 2>&1 | head -5); fi
fi
if want project_win_path; then
  wdir="$WORK/project_win"; mkdir -p "$wdir"
  cat > "$wdir/project.kinii" <<'EOF'
entry: C:\proj\main.vc // винда
EOF
  w_out="$(cd "$wdir" && "$KINIC" check . 2>&1)"; w_rc=$?
  if [ $w_rc -ne 0 ] && [ $w_rc -ne 2 ] && printf '%s' "$w_out" | grep -q "C:/proj/main.vc"; then ok "project_win_path (диск в entry)"; else bad "project_win_path (rc=$w_rc)"; printf '%s\n' "$w_out" | head -3; fi
fi
if want build_skip; then
  sdir="$WORK/build_skip"; mkdir -p "$sdir"
  printf 'app_entry {\n    print("skip");\n}\n' > "$sdir/prog.vc"
  (cd "$sdir" && "$KINIC" build prog.vc >b1.log 2>&1)
  (cd "$sdir" && "$KINIC" build prog.vc >b2.log 2>&1)
  (cd "$sdir" && "$KINIC" build prog.vc --force >b3.log 2>&1)
  if grep -q "без изменений" "$sdir/b2.log" && ! grep -q "без изменений" "$sdir/b3.log" && grep -q "собрано" "$sdir/b3.log"; then ok "build_skip (B-8 + --force)"; else bad "build_skip"; cat "$sdir/b2.log" "$sdir/b3.log"; fi
fi
if want kinic_test_smoke; then
  t_out="$("$KINIC" test demo 2>&1)"; t_rc=$?
  if [ $t_rc -eq 0 ] && printf '%s' "$t_out" | grep -q "demo"; then ok "kinic_test_smoke (kinic test demo)"; else bad "kinic_test_smoke (rc=$t_rc)"; printf '%s\n' "$t_out" | tail -5; fi
fi

# known-failures закрыты фазой O: SIDE-пробы переехали в точные тесты (opt_list_side/opt_struct_side)

echo "== итог: PASS=$PASS FAIL=$FAIL =="
if [ -n "$FILTER" ] && [ $((PASS + FAIL)) -eq 0 ]; then
  echo "::error title=harness-filter::по фильтру '$FILTER' ни одного теста не нашлось"
  echo "подсказка: имена тестов — стемы файлов в tests/probes/ и examples/"
  exit 2
fi
[ "$FAIL" -eq 0 ]
