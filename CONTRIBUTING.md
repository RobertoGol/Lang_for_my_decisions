# Contributing: сборка, тесты, коммиты

Этот репозиторий — **только язык KINII и компилятор kinic**.
ОС CtOs, её приложения и `build_all` живут в репозитории MiniOS;
задачи оттуда здесь помечаются аннотацией «вне scope этого репо»,
а не «выполняются» полумерами.

## Сборка

```bash
g++ -std=c++20 -O2 -Icompiler/include compiler/src/*.cpp -o kinic
```

Windows: MinGW g++ из MSYS2 UCRT64 в PowerShell (как в CI:
`C:\msys64\ucrt64\bin` в PATH). CMake не нужен.

## Тесты — красный харнесс = нельзя мержить

```bash
bash tests/run_all.sh              # Linux: полный прогон
bash tests/run_all.sh array_typed  # только тесты с подстрокой в имени
kinic test [подстрока]             # то же через kinic
pwsh tests/run_all.ps1             # Windows-паритет
```

Харнессы (`tests/run_all.sh` / `.ps1`) обязаны оставаться
зеркальными: новый тест добавляется в оба. Автодискавери:
`tests/probes/*.vc` против `tests/expected/*.out`, `broken_*.vc` —
must-fail-on-check (предупреждающие пробы **не** называть `broken_`).
Байткод `ctos-bc` проверяется золотыми `.ctos` (байт-в-байт),
поведение — настоящей VM MiniOS локально при разработке.

## TASKS-протокол

- Работа идёт по [TASKS.md](TASKS.md) фазами по порядку; пункт
  закрывается только с честным acceptance (тест/прогон — не обещание).
- Чужие/внешние пункты (MiniOS-сторона, железо, решение владельца)
  не «выполняются», а аннотируются: `(делается в …)`, `(отложено: …)`.
- Счётчик выполненного — `grep -c '^- \[x\]' TASKS.md`.

## Коммиты

- Один коммит = одна фаза или один связный пункт; тема — по-русски,
  с ID пунктов: `ST-2.1/2.2: …`, в теле — что именно проверено
  (прогоны, PASS=…, VM-сверки) и честные ограничения.
- `git push` только в текущую ветку сессии; PR — с явным номером.

## Версии и зеркала документации

- Версия компилятора — **один источник**: `kinii::kKiniiVersion`
  в `compiler/include/kinii/version.h` (используют `kinic version`
  и LSP `serverInfo`). При бампе версии синхронно правь
  `vscode/kinii/package.json` (JS не может включить C++-заголовок).
- Формат `.ctos` описан в одном месте — `docs/ctos-bc-spec.md`;
  правки контракта зеркалятся в оба генератора (Python-эталон
  MiniOS и `codegen_ctos.cpp`) и в VM-тесты.
- SPEC-примеры должны компилироваться: мёртвые конструкции
  (удалённое и т.п.) из SPEC не возвращать — только в legacy.

## Архитектурные решения (ADR)

- [ADR-001](docs/adr/001-one-language.md) — один язык, без диалектного дрейфа.
- [ADR-002](docs/adr/002-async-removed.md) — `async` удалён; параллелизм — `node`/`isolate`.
- [ADR-003](docs/adr/003-freestanding-boot.md) — freestanding и загрузка (QEMU `virt`, ARM отложен).
