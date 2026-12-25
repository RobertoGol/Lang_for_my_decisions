# История изменений KINII

Собрано из `git log`. Новые записи — сверху.

## 1.0.0 — 2026-12-25

Первый релиз языка KINII и компилятора kinic.

- Компилятор: лексер/парсер/семантика/оптимизатор, LSP, CLI (run/test/fmt/project.kinii, коды выхода 0/1/2/3)
- Язык: списки/словари/структуры/enum, лямбды как значения, каналы, строки и stdlib, знаковые типы и char
- Бэкенды: C++ (hosted + freestanding Win/Linux), ctos-bc (.ctos v1.1), KINII-S и stage-1 bootstrap-цепочка
- Документация: SPEC, README, GLOSSARY, CONTRIBUTING, learn-сниппеты с тестами
- Повторный аудит без открытых P0 (AUDIT_KINII.md §12); харнесс 155/0, CI linux+windows

- 2026-12-25 — A-1.1/A-1.2: полный порт bootlog на KINII-S + кап list-блоков 4096
- 2026-12-25 — ST-4.4: порт stage1_selftest MiniOS на KINII-S целиком (фаза ST закрыта)
- 2026-12-25 — ST-3.1/3.2 + ST-5.1/5.2: bootstrap-цепочка и снятие лимитов stage1
- 2026-12-25 — ST-2.1/2.2/2.3: компилятор стадии-1 на KINII-S (лексер, парсер, кодогенератор)
- 2026-12-24 — ST-1/ST-2.4/ST-4.1-4.3: списки и sys-поток в ctos-bc, глава KINII-S в SPEC
- 2026-12-24 — Phase N (minus ARM): freestanding Linux flavour (_start+syscalls, asm stack alignment), bump heap 64KiB + kn::string/vector unlock, SPEC table, fs harness tests wi…
- 2026-12-24 — Phase M (this repo): ctos-bc backend --backend ctos-bc (.ctos v1.1 + CRC, honest K3001 subset), docs/ctos-bc-spec.md single-source contract verified vs MiniOS VM/c…
- 2026-12-24 — Phase L-12: channel<T> queues (send/recv/try_recv/close/size, non-copyable K2003), isolate race warning K2026, SPEC §5; L-12.1 spawn deferred by design
- 2026-12-24 — Phase L-5: lambdas as values - fn-expressions, fn-types, capture-by-value snapshot (K2025), calls via var/list/field, std::function codegen; SPEC §4 syntax
- 2026-12-24 — CI fix: stray quote in run_all.ps1 summary broke parsing (unbalanced braces)
- 2026-12-24 — Phase B: --target/--force, kinic run (exit passthrough), kinic test + harness filter, human-readable help with exit-code table, project.kinii docs; SPEC one-TU not…
- 2026-12-24 — Phase B WIP checkpoint: project.kinii parser (B-3.1 drive-letter keys, B-3.2 glob/dir expansion, B-3.3 inline comments), target exe-suffix (B-2.1), B-8 skip-rebuil…
- 2026-12-24 — Revert _setmode (breaks MinGW build); fmt idempotency fixed by lexer CR-strip alone
- 2026-12-24 — CI diagnostics: annotate build failure and harness summary in run_all.ps1
- 2026-12-24 — CI diagnostics: annotate every harness FAIL in run_all.ps1 with ::error::
- 2026-12-24 — Fix fmt idempotency on Windows/CRLF: strip CR from comment tokens, binary stdio (_setmode)
- 2026-12-24 — CI: restore fmt idempotency checks with ::error:: annotations for diagnostics
- 2026-12-24 — CI bisect: disable ps1 fmt idempotency loop temporarily
- 2026-12-24 — CI fix: byte-exact fmt idempotency check in run_all.ps1 (Start-Process + hashes)
- 2026-12-24 — Fix CI build: include <algorithm> in lsp.cpp (std::reverse)
- 2026-12-24 — Ignore fs probe artifacts (probe_data.txt/demo_data.txt)
- 2026-12-24 — Phase E: LSP completion/formatting/references/rename, per-file diagnostics, watched files; client delegates to server; fmt honest on broken input
- 2026-12-24 — Remove stray probe_data.txt artifact
- 2026-12-24 — Phase S: stdlib (sys.args, sys.fs/FsResult, string/list/map methods, math, panic, sleep) + SPEC §8 sweep
- 2026-12-24 — B-1: run external compiler without shell (fork/exec, CreateProcess), --cxx/KINII_CXX
- 2026-12-24 — Phase L: signed types, char, compound assign, ranges, methods on results, async removed (ADR-002)
- 2026-12-24 — Analysis after phases F/G/O: state, risks, recommended order
- 2026-12-24 — Phase O (O-1..O-5): recursive purity, scoped dead code, safe folding, opt barrier
- 2026-12-24 — Phase G (G-4..G-11): gen order, scopes, no silent zeros, entry discipline
- 2026-12-24 — Phase F (F-3..F-9): no cascades, parser recovery, honest reserved words
- 2026-12-24 — T-7/T-11/T-12/T-13 + G-3: two-phase decls, fn prototypes, priv, roots, shadowing — phase T closed
- 2026-12-24 — T-1..T-6,T-8..T-10: real resolved Type, literal inference, call/return/condition checks
- 2026-12-24 — ci: MINGW64 -> UCRT64 (deprecation), mark H-4.1-H-4.3 done
- 2026-12-24 — ci: setup-msys2 v3 tag does not exist; pin v2 major
- 2026-12-24 — F-1/F-2+H-4/H-5: nested generics >> split, array elem type + K1015, CI, known-failures
- 2026-12-23 — D+H+G-1: merge v2.0 above, freeze dead layer, ADR-001, test harness 15/15, prelude fix
- 2026-10-23 — SPEC section 11: full honest K-code tables from verified source (lexer/parser/sema/backend, rule one-code-one-meaning); code-collision fixes found while writing th…
- 2026-10-21 — fix: honest fixes B-04..B-11 (K2004/K2005/K0010/K1015/K3004/K4005, decide-sync, @sys slice, override resolve)
- 2026-10-20 — Freestanding доведён до честной полноты + дедуп диагностик: sys.rnd.next в fs честно на xorshift64 (Марсалья…
- 2026-10-20 — Freestanding: честный режим --freestanding доведён до рабочей сборки — main.cpp: разбор флага --freestanding (пря…
- 2026-10-20 — 2.6
