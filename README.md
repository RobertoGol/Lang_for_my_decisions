# KINII — язык и компилятор kinic

KINII (VOID-Core v3) — компилируемый язык со статической типизацией:
структуры, перечисления, списки, словари, замыкания, каналы,
`node`/`isolate` для параллелизма и бэкенд байткода CtOs.

**Этот репозиторий — только язык и его инструменты**: компилятор
`kinic` (C++20), спецификация, тесты и bootstrap-компоненты.
Операционная система CtOs и её приложения живут в отдельном
репозитории MiniOS; приложений ОС здесь нет — только то, что нужно
языку: бэкенд `ctos-bc`, подмножество KINII-S и компилятор стадии-1
на нём (`bootstrap/`).

## Быстрый старт

Собрать компилятор из исходников (нужен только g++ с C++20):

```bash
g++ -std=c++20 -O2 -Icompiler/include compiler/src/*.cpp -o kinic
```

На Windows — тот же `g++` из MinGW/MSYS2 UCRT64 в PowerShell
(точный рецепт — в [CONTRIBUTING.md](CONTRIBUTING.md) и CI).

Hello world (`hello.vc`):

```vc
app_entry {
    print("Привет, KINII!");
    print(1 + 2);
}
```

```bash
kinic run hello.vc        # собрать и запустить
kinic check hello.vc      # только проверить: лексер+парсер+семантика
```

Полное демо синтаксиса — [`examples/demo.vc`](examples/demo.vc),
короткие уроки — [`examples/learn/`](examples/learn/).

## Команды kinic

| Команда | Что делает |
|---|---|
| `kinic lex <файлы...>` | разбор на токены (отладка лексера) |
| `kinic check <файлы...>` | проверить код без сборки |
| `kinic opt <файлы...>` | оптимизатор с отчётом «что и почему» |
| `kinic build <файлы...> [-o имя]` | собрать программу (внутри — g++) |
| `kinic run <файлы...> [-- args...]` | собрать и запустить; код выхода программы — код выхода kinic |
| `kinic test [подстрока]` | регрессионный харнесс; с аргументом — только совпавшие тесты |
| `kinic fmt <файлы...> [-i]` | форматирование (битый код не трогаем) |
| `kinic lsp` | языковой сервер для VS Code (stdio) |
| `kinic version` / `kinic help` | версия / справка |

Без файлов команды работают по `project.kinii` (`files:` — файлы,
папки и глобы вида `src/**/*.vc`; `entry:` — точка входа).

Флаги `build`/`run`: `-o <имя>`, `--cxx <путь>`, `--target <host|win|linux>`,
`--tiny`, `--backend <cpp|ctos-bc>`, `--freestanding`.
Полный список — `kinic help`. Коды выхода: **0** успех, **1** ошибки
в коде, **2** ошибка использования, **3** внутренний сбой.

## Бэкенды

- **cpp** (по умолчанию) — нативная программа: кодогенерация в C++
  (один TU на программу, см. SPEC §9) и сборка g++.
- **ctos-bc** — бинарный `.ctos` v1.1 под VM MiniOS: подмножество
  языка честно ограничено, неподдерживаемое — ошибка K3001 без
  записи файла. Контракт — [docs/ctos-bc-spec.md](docs/ctos-bc-spec.md).
- **freestanding** (`--freestanding`) — без CRT/libc: Windows
  (WinAPI PE) и Linux (static, raw syscalls). Таблица возможностей —
  SPEC §9, решение по ARM — [ADR-003](docs/adr/003-freestanding-boot.md).

## Bootstrap

В [`bootstrap/`](bootstrap/) лежит компилятор стадии-1, написанный
на подмножестве KINII-S и собираемый бэкендом `ctos-bc`:
лексер, парсер и кодогенератор (собирает `.ctos`, который работает
в VM), плюс порт стенда `stage1_selftest` и bootlog — их трассы
и артефакты побайтово совпадают с эталонами MiniOS.
Подмножество описано в SPEC, глава «Подмножество KINII-S».

## Документация

- [SPEC.md](SPEC.md) — язык целиком: синтаксис, семантика, диагностика (K-коды).
- [TASKS.md](TASKS.md) — дорожная карта; выполненные пункты честно отмечены.
- [docs/GLOSSARY.md](docs/GLOSSARY.md) — термины одной страницей.
- [docs/ctos-bc-spec.md](docs/ctos-bc-spec.md) — контракт байткода CtOs.
- [docs/adr/](docs/adr/) — архитектурные решения: 001 один язык,
  002 удалённый `async`, 003 загрузка freestanding/ARM.
- [CONTRIBUTING.md](CONTRIBUTING.md) — как собирать, тестировать и коммитить.
- [CHANGELOG.md](CHANGELOG.md) — история по фазам.
- `legacy/` — исторические материалы v2.0 (не документация языка).

Тесты: `kinic test` или напрямую `bash tests/run_all.sh`
(Windows — `tests/run_all.ps1`); CI гоняет оба харнесса.
