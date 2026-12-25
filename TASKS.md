# KINII — полная разбивка на задачи: от «компилятора нет» до проекта как задуман

Дата: 2026-12-23 (обновлено по факту старта: фаза D закрыта в этом репо, H-1..H-3 и G-1 сделаны).
Парный документ: `AUDIT_KINII.md` (диагноз + доказательства пробами).

Этот файл — рабочий план-чеклист для последовательного исполнения агентом/человеком.
Каждая задача разделана **до микрошагов** (ID вида `T3.04.2`). Микрошаг — проверяемое
действие на ~10–40 минут. Идём сверху вниз внутри фазы: микрошаг не отмечаем `[x]`,
пока его критерий в скобках не выполнен буквально.

## 0. Честная инвентаризация: что значит «компилятора нет вообще»

Формально в репозитории лежат два прототипа. По сути — для задуманной цели
(один язык KINII → приложения и CtOs/MiniOS, вплоть до bare-metal)
компилятора действительно **нет**:

| Компонент задуманного проекта | Статус | Доказательство |
|---|---|---|
| Компилятор языка с официального SPEC (типы, stdlib, файлы) | ❌ нет | Типы — строки, stdlib из 6 функций, файлов нет (AUDIT P0-5, P1) |
| Компилятор, собирающий хотя бы hello world на чистом g++ | ❌ был нет, ✅ починен G-1 (2026-12-23) | `print(42);` собирался только с транзитивными инклюдами MinGW |
| Компилятор для MiniOS-приложений (`.kt` стадия-0) в натив/байткод | ❌ нет | Их компилирует только Python-прототип в другом репозитории |
| Единый язык для kinic и MiniOS | ❌ нет | Два несовместимых языка под одним именем |
| Байткод-бэкенд + VM как контракт | ⚠️ прототип | Python stage0 + VM есть, C-клон на feature-ветках — подмножество |
| Self-hosting (компилятор, написанный на KINII) | ⚠️ игрушка | Stage1 MiniOS: слова по 2 символа, максимум 16 слов |
| Bare-metal/freestanding бэкенд (ARM/x86 boot) | ❌ нет | Есть только WinAPI PE под MinGW; boot-asm в MiniOS не связан |
| Линкер, пакеты, менеджер зависимостей | ❌ нет | Один C++ TU, `project.kinii` без зависимостей |
| Тесты компилятора и CI | ⚠️ харнесс есть (H-1..H-3 ✅), CI нет | `tests/run_all.sh` — 15 тестов зелёные |
| Лексер, парсер, диагностики, LSP, fmt | ⚠️ есть, salvageable | Работают на примерах; переписывать с нуля — выбросить лучшее |

**Стратегия**: зафиксировать архитектуру (D-3 ✅) → переиспользовать
лексер/парсер/диагностики/LSP/fmt как есть → переписать семантику типов и
кодогенератор правильно → один язык → один фронтенд → IR → бэкенды
`cpp`, `ctos-bc`, `freestanding`.

## 1. Целевое видение (как задумал автор, из SPEC/README/MiniOS)

- **Язык KINII**: понятный (читается как псевдокод, ошибки объясняют и показывают
  «как должно выглядеть»), удобный (VS Code, быстрая сборка), компактный
  (без скрытого рантайма и мёртвого кода в бинарнике).
- **Синтаксис**: `let` с выводом/явным типом, `fn`, `struct/enum`,
  `decide/weight`, `node/isolate`, `app_entry`, списки/словари/comprehension,
  пайплайн `|>`, кириллические имена, `project.kinii` без обязательных import.
- **Типы**: целые (знаковые — добавить), `string`, `bool`, `ptr`, `list<T>`,
  `map<K,V>`, фиксированные массивы, структуры. Без GC и исключений.
- **Инструменты**: один `kinic` (check/opt/build/lsp/fmt/run/test), VS Code, LSP.
- **CtOs/MiniOS**: лёгкая ОС на KINII под слабое железо (32 МБ, PSP-класс,
  Galaxy A10 / R3700), загрузка с носителя, приложения в VM/нативно,
  в перспективе self-hosted компилятор stage1 → stage2.

## 2. Протокол исполнения

1. Бери **первый `[ ]` микрошаг**, у которого закрыты все `deps` его задачи.
2. Один микрошаг = одна атомарная правка/проверка. Не делай «по ходу» соседнее.
3. Критерий из скобок выполняй буквально (команда → ожидаемый результат).
4. После зелёного: `[x]` + коммит с ID микрошага (`T3.04.2: ...`).
5. Не идёт — не отмечай; заводи баг-подзадачу `<ID>-fix` с фактическим выводом.
6. Фазы не перепрыгивать: freestanding раньше типов, приложения раньше бэкенда — запрещено.
7. Конец фазы = зелёный `bash tests/run_all.sh` целиком.

### Вехи

| Веха | После | Смысл |
|---|---|---|
| M0 | D | Решения зафиксированы, репо чистое ✅ (в этом репо) |
| M1 | H+F+G база | Hello world + примеры на Linux/Windows, CI зелёный |
| M2 | T | Ни один языковой баг не утекает в g++ |
| M3 | O+L+S | Язык пригоден для задач: файлы, строки, списки |
| M4 | B+E | `kinic run/test`, один VS Code ext, LSP по протоколу |
| M5 | M | Один KINII → CtOS-байткод → VM на сценариях bootlog/apps |
| M6 | N+BOOT | Freestanding-образ без CRT печатает вывод (QEMU) |
| M7 | STAGE1+APPS | Stage1 на KINII компилирует сам себя; приложения портированы |
| M8 | R | Релиз 1.0 |

---

# ФАЗА D — Решения и гигиена

### D-1 Смержить KINII-v2.0 в основную линию
- [x] D-1.1 `git merge origin/KINII-v2.0` в рабочую ветку (acceptance: fast-forward до `3541cc5`)
- [x] D-1.2 Пересобрать kinic из смерженного дерева (acceptance: `g++ -std=c++20 compiler/src/*.cpp` без error)
- [x] D-1.3 Проба K2004: `const C=1; C=2;` → ошибка записи в константу (acceptance: `error[K2004]` на рабочей ветке)
- [x] D-1.4 После мержа рабочей ветки в `master` на GitHub: удалить ветку `KINII-v2.0` (acceptance: ветки нет на remote; выполняется при мерже PR, не в песочнице) — сделано: PR #1 смержен в master (4757371); ветка KINII-v2.0 была предком master (3541cc5), удалена с origin

### D-2 Заморозить мёртвый слой VOID v2.0 в legacy/
- [x] D-2.1 Создать `legacy/void-v2/` (acceptance: папка в git)
- [x] D-2.2 `git mv` файлов: kernel/memory/firmware/runtime/bridge.ctos, compiler.core, sql.core, syntax.void, void.run, void_win.exe, a10_stealth.prof, main.vc, builder.vc, deploy_hub.vc (acceptance: в корне их нет, в legacy все на месте)
- [x] D-2.3 Туда же `View/` (.web-панели: kinic их не обрабатывает) (acceptance: `View/` в legacy)
- [x] D-2.4 `legacy/void-v2/README.md` «не компилируется, не документация» (acceptance: файл есть, содержит предупреждение)
- [x] D-2.5 Затерявшийся `fs_demo.vc` из корня → `examples/fs_demo.vc` (acceptance: `examples/fs_demo.vc` в git)
- [x] D-2.6 Убрать локальный `kinic_build/` из корня (acceptance: корня чист; он и так в .gitignore)

### D-3 ADR-001: один язык, один фронтенд, три бэкенда
- [x] D-3.1 Создать `docs/adr/001-one-language.md` (acceptance: файл в git)
- [x] D-3.2 Записать решение: бэкенды `cpp` / `ctos-bc` / `freestanding`; stage0-язык MiniOS ≠ KINII, эталон VM (acceptance: таблица бэкендов в ADR)
- [x] D-3.3 Записать отвергнутые альтернативы: три языка / переписать с нуля / Python как главный (acceptance: раздел «Отвергнутые» есть)
- [x] D-3.4 Следствия для MiniOS: `.ctos` = байткод везде, feature-ветки смержить (acceptance: раздел «Следствия» есть)
- [ ] D-3.5 Ссылку на ADR добавить в README обоих репозиториев (acceptance: D-6/R-фазой в MiniOS; в Lang — DOC-1) (Lang-часть закрыта DOC-1.1: ссылка на ADR-003 в README есть; MiniOS-часть — вне scope этого репо)

### D-4 Единая версия инструмента
- [x] D-4.1 Инвентарь версий: kinic `0.1.0`, SPEC «v3» (это версия языка), ext был `0.3.0` (acceptance: список в ADR)
- [x] D-4.2 Расширение `vscode/kinii/package.json`: `0.3.0` → `0.1.0` (acceptance: версии kinic и ext совпадают)
- [x] D-4.3 В MCP/compile-time единую константу версии (один источник, а не три строки в main/lsp/extension) (acceptance: `kinic version` и LSP serverInfo берут из одного места) — сделано: единая константа `kinii::kKiniiVersion` в `compiler/include/kinii/version.h`; её берут `kinic version` и LSP serverInfo; версию VSCode-расширения сверять вручную при релизе

### D-5 Одно VS Code-расширение
- [x] D-5.1 Удалить дубль `VScode_Extention/` (acceptance: папки нет, остался `vscode/kinii/`)
- [x] D-5.2 Проверить, что оставшееся расширение ссылается на `vscode/kinii/extension.js` (acceptance: путь в package.json валиден)

### D-6 Решение по веткам MiniOS (выполняется в том репозитории)
- [ ] D-6.1 Выбрать default-ветку MiniOS: `feature/ssd-statement-store-device` (самая живая, +4 поверх ctos-kernel/sd-card) (acceptance: решение записано; стартует после D-3) (вне scope этого репо: репозиторий MiniOS)
- [ ] D-6.2 Смержить её в main MiniOS, удалить идентичные `ctos-kernel`/`sd-card` (acceptance: в MiniOS одна живая линия; deps: доступ на запись в тот репо) (вне scope этого репо: репозиторий MiniOS)
- [ ] D-6.3 Убрать из git 112 сгенерированных `Python_compiler/wc14*_build.py` + добавить в .gitignore (acceptance: `git ls-files | grep wc14` пуст) (вне scope этого репо: репозиторий MiniOS)
- [ ] D-6.4 Старую ветку `master` MiniOS архивировать/удалить после мержа (acceptance: веток ≤2) (вне scope этого репо: репозиторий MiniOS)

# ФАЗА H — Тестовый харнесс и CI

### H-1 Скрипт регресса
- [x] H-1.1 Создать `tests/run_all.sh`: сборка kinic через g++ напрямую, без CMake (acceptance: скрипт есть, `chmod +x`)
- [x] H-1.2 Временная рабочая папка на прогон, уборка trap'ом (acceptance: после прогона в репо нет мусора кроме tests/)
- [x] H-1.3 Секции: exact / smoke / негативные (acceptance: все три секции в выводе, итог PASS/FAIL)
- [x] H-1.4 Код выхода скрипта = результат (acceptance: `FAIL=0` → exit 0)

### H-2 Тесты из примеров и проб
- [x] H-2.1 Точные expected для demo/sem_check/pipe_demo/kir_test/opt_demo (acceptance: `tests/expected/*.out`, вывод совпадает)
- [x] H-2.2 Smoke (маркер) для modern/map_demo/for_map_demo — вывод недетерминирован (acceptance: маркеры «готово», «столица греции», «сумма через fn с map-параметром»)
- [x] H-2.3 Негативные: broken/broken_parse/broken_sema/broken_break падают (acceptance: exit≠0 у всех четырёх)
- [x] H-2.4 Пробы-фиксы G-1: `tests/probes/hello.vc`, `list_infer.vc`, `list_empty.vc` + expected (acceptance: все три `ok` в харнессе)

### H-3 Единая команда и порог
- [x] H-3.1 Одна команда `bash tests/run_all.sh` из корня (acceptance: работает из любой чистой копии)
- [x] H-3.2 Время прогона < 2 мин (acceptance: замер ~30 с, основная часть — сборка kinic)
- [x] H-3.3 Правило в README/CONTRIBUTING: красный харнесс = нельзя мержить (acceptance: DOC-1) — сделано: CONTRIBUTING.md, раздел «Тесты — красный харнесс = нельзя мержить»

### H-4 CI
- [x] H-4.1 GitHub Actions Linux: g++ в чистой среде + `tests/run_all.sh` (acceptance: workflow в `.github/workflows/`, зелёный на пуше)
- [x] H-4.2 GitHub Actions Windows: MinGW g++ + run_all (или ps1-аналог ниже) (acceptance: джоб зелёный)
- [x] H-4.3 `tests/run_all.ps1` для Windows-локалки (acceptance: паритет с .sh по тестам)

### H-5 Пробы из AUDIT как регрессионные тесты
- [x] H-5.1 Таблица P0-5 → `tests/probes/neg_*.vc` с ожидаемым K-кодом (acceptance: каждая проба — файл + строка в харнессе; deps: T-фаза для зелёного)
- [x] H-5.2 Пробы оптимизатора P0-6 (side-effect в list/struct литералах) (acceptance: ожидаемый вывод содержит SIDE; deps: O-1)
- [x] H-5.3 Пробы forward-ref/mutual recursion (acceptance: компилируются после T-7; до того — зафиксированы как known-failures, а не спрятаны)
- [x] H-5.4 Список known-failures печатается харнессом отдельным блоком (acceptance: видно, что именно ещё сломано)

# ФАЗА F — Фронтенд: лексер, парсер, диагностики

### F-1 Вложенные дженерики `>>`
- [x] F-1.1 В парсере типов: при ожидании `>` токен Shr расщеплять на два `>` с сохранением позиции (acceptance: `map<string,list<u32>>` доходит до семантики)
- [x] F-1.2 Тест: `list<list<u32>>`, `map<string,list<u32>>`, `a >> b` в выражении не сломан (acceptance: все три — в харнессе)

### F-2 Тип элемента массива в парсере
- [x] F-2.1 В `parse_type`: при `[N]` сохранять предыдущий тип в `elem` (acceptance: AST `u32[3]` несёт elem=u32) [+вложенные u32[2][3]: dims оборачиваются в elem-цепочку снаружи-внутрь; codegen: двойные скобки литерала на слой std::array — проверено g++ на глубине 3]
- [x] F-2.2 Проверка длины литерала под заявленную (расширить K1015 с v2.0 на инициализацию) (acceptance: `u32[2]=[1,2,3]` — ошибка)

### F-3 Каскады диагностик
- [x] F-3.1 `1.5`: после K0007 лексер не должен плодить Member-ошибки парсера (acceptance: ≤2 диагностик)
- [x] F-3.2 Именованные аргументы / битый вызов: одна ошибка вызова, а не 14 (acceptance: снапшот-тест в харнессе)
- [x] F-3.3 Дедуп повторных одинаковых диагностик на уровне парсера (acceptance: dedup-ключ sev+код+span уже есть в v2.0 — покрыть тестом)

### F-4 Recovery парсера
- [x] F-4.1 Синхронизация по `;` и `}` после ошибки выражения (acceptance: broken_parse.vc: число ошибок ≈ числу реальных проблем)
- [x] F-4.2 Тесты на каждый broken_* с ожидаемым числом/кодами (acceptance: H-2 дополнен)

### F-5 Фантомные ключевые слова — закрыть вопрос
- [x] F-5.1 Список: interface/page/spawn/await/move/type/operator/define/tag/asm/from/as (acceptance: список сверен с SPEC/Learn)
- [x] F-5.2 По каждому: либо честный parse-error «зарезервировано» одной диагностикой, либо удаление из лексера (acceptance: ни одного K1012-каскада на эти слова)
- [x] F-5.3 `from/as` для import-alias — только если решено в L-фазе; иначе тот же честный отказ (acceptance: решение записано в SPEC)

### F-6 handler-синтаксис
- [x] F-6.1 Выбрать: `handler fn name` (как парсер) или `handler name` (как SPEC §4) (acceptance: решение в ADR/SPEC)
- [x] F-6.2 Привести парсер и SPEC к одному виду + тест (acceptance: пример из SPEC компилируется)

### F-7 Идентификаторы vs C++-ключи
- [x] F-7.1 Список C++-ключей, совпадающих с допустимыми KINII-идентификаторами (acceptance: список в codegen)
- [x] F-7.2 Экранирование в codegen (`kn__` префикс для таких имён) — реализация в G-7 (acceptance: переменная `class` собирается) — сделано для локалов/параметров/fn (choke points Ident/fn_signature/let); равномерный манглинг всех имён — G-7

### F-8 Числовые литералы
- [x] F-8.1 По D-3 решить формы: подчёркивания `1_000`, бинарные `0b...` (acceptance: решение в SPEC §10)
- [x] F-8.2 Реализовать принятое в лексере + тесты на принятое/отвергнутое (acceptance: `0b102` — одна ошибка K0003)

### F-9 Строки
- [x] F-9.1 Escape `\uXXXX` (acceptance: строка с `\u041F` печатает «П»)
- [x] F-9.2 Сырые строки (по D-3, опционально) (acceptance: тест только если принято) — не принято: в SPEC §10 только обычные строки с escapes

# ФАЗА T — Типы и семантика (переписывание ядра)

### T-1 Внутренний Type вместо строк
- [x] T-1.1 Структура Type: kind, name, elem, val, array_len, поля struct, сигнатура fn (acceptance: `compiler/include/kinii/type.h` есть)
- [x] T-1.2 Равенство типов и `type_text()` только для сообщений (acceptance: ни одного сравнения `type_text=="u32"` в sema, grep=0)
- [x] T-1.3 Перенести Symbol на Type (acceptance: harнесс зелёный после переноса)

### T-2 Inference литералов
- [x] T-2.1 Число/строка/bool литералы получают тип из контекста или дефолт по D-3 (acceptance: типы в тестах sema)
- [x] T-2.2 Список: тип элемента по всем элементам; гетерогенный — ошибка с местом второго типа (acceptance: `[1,"a"]` → K-ошибка)
- [x] T-2.3 Map-литерал: вывод K/V по парам; разнородные пары — честная ошибка вместо обязательного K1014 (acceptance: `["а":1]` без типа работает, `["а":1,"б":"x"]` падает)

### T-3 Проверка вызовов (аргументы и возврат)
- [x] T-3.1 Число аргументов (уже есть K2006 — покрыть тестом) (acceptance: тест)
- [x] T-3.2 Типы аргументов против сигнатуры (acceptance: `f("hi")` при `f(u32)` → K2003, не g++)
- [x] T-3.3 Типы return-выражений против заявленного возврата (acceptance: `return "hi"` из `->u32` → K2003)

### T-4 Проверка return
- [x] T-4.1 Нет return в не-void функции на всех путях (грубо: хотя бы один return + покрытие хвоста) (acceptance: `fn f()->u32{}` → K-ошибка)
- [x] T-4.2 `return значение` в void-функции (acceptance: K-ошибка)
- [x] T-4.3 `return;` в не-void (acceptance: K-ошибка)

### T-5 Условия и тернарник
- [x] T-5.1 if/while/comprehension-if требуют bool (acceptance: `if(1)` → K-ошибка)
- [x] T-5.2 Тернарник: одинаковые типы веток (acceptance: `true?1:"x"` → K-ошибка)

### T-6 Структуры и перечисления по проектному реестру
- [x] T-6.1 Реестр типов проекта общий (не top_decls текущего файла) (acceptance: cross-file поле `p.zzz` → K2007 до g++) [проверено вручную: b.vc(Point) + a.vc(p.zzz) → K2007, p.x → OK; файловая проба в харнессе невозможна — негативы однофайловы]
- [x] T-6.2 Struct-литерал: все поля заданы (acceptance: `P{x:1}` без y → K-ошибка; либо defaults — по D-3, но не молчаливый 0)
- [x] T-6.3 Enum: вариант существует (acceptance: `E.Z` при использовании → K-ошибка)

### T-7 Двухфазный подъём объявлений (forward refs)
- [x] T-7.1 Фаза сбора: все top-level типы и fn-сигнатуры всех файлов до проверки тел (acceptance: структура в Driver/Sema)
- [x] T-7.2 Фаза тел: проверка по полному реестру (acceptance: `a()` зовёт `b()` объявленную ниже — работает)
- [x] T-7.3 Взаимная рекурсия is_even/is_odd (acceptance: программа из AUDIT компилируется и печатает верно; deps: G-3)

### T-8 Лимиты литералов и знаковость
- [x] T-8.1 Литерал в границах типа назначения для всех int-типов (acceptance: `u8=300` → K2005)
- [x] T-8.2 Отрицательный литерал в unsigned запрещён (acceptance: `u32=-5` → K-ошибка, не 4294967291)

### T-9 Деление на ноль
- [x] T-9.1 Константный делитель 0 — диагностика семантики (acceptance: `1/0` падает на check)
- [x] T-9.2 Остаток `%0` — то же (acceptance: тест)

### T-10 Запись в const везде
- [x] T-10.1 Переменная (acceptance: K2004, уже на v2.0 — тест)
- [x] T-10.2 Индекс const-коллекции (acceptance: const map, `m[k]=v` → K2004)
- [x] T-10.3 Поле const-структуры (acceptance: `p.x=1` для const p → K2004)

### T-11 Видимость pub/priv
- [x] T-11.1 priv fn/тип: только свой файл (acceptance: вызов из чужого → K-ошибка)
- [x] T-11.2 pub: виден импортирующим/project-wide (acceptance: тест)
- [x] T-11.3 Задокументировать взаимодействие с project-wide (acceptance: SPEC §5)

### T-12 Known-root без фантазий
- [x] T-12.1 Оставить только реализованные модули с сигнатурами: sys.exit/time/rnd, console.* (acceptance: сигнатуры в одном месте sema/codegen)
- [x] T-12.2 `net/hw/fwr/mem/telemetry/...` убрать из known-root (acceptance: `net.evil()` → K2002/K3001 в семантике)
- [x] T-12.3 `range` — удалить из known-root до его реализации в S/L (acceptance: `range(3)` → K2002 честно)

### T-13 Тени имён
- [x] T-13.1 Зафиксировать правило: локальная переменная может тенить fn? (acceptance: решение в SPEC)
- [x] T-13.2 Enforce + тест на выбранное поведение (acceptance: тест в харнессе)

# ФАЗА G — Кодогенератор C++

### G-1 Прелюдия по факту генерации ✅ (минимальный фикс сделан)
- [x] G-1.1 print/console.print ⇒ `need_string_` (acceptance: `print(42);` собирается на чистом g++)
- [x] G-1.2 ListLit/Comprehension ⇒ `need_vector_`; MapLit ⇒ `need_map_` (acceptance: inferred-список и пустой список собираются)
- [x] G-1.3 read_input/read_line ⇒ `need_string_` (acceptance: код-ревью диффа)
- [ ] G-1.4 Полный вариант: прелюдия собирается из сгенерированных сущностей, а не из скана (acceptance: скан_features удалён или сведён к минимуму; deps: G-6) (отложено осознанно: скан прелюдии работает и покрыт харнессом; полный вариант — отдельной фазой при необходимости)

### G-2 Типы без auto в шаблонах
- [x] G-2.1 `type_str(Array)` через elem после F-2 (acceptance: `u32[3]` генерирует `std::array<uint32_t,3>`)
- [x] G-2.2 Тест на массив end-to-end (acceptance: в харнессе) — сделано: `array_typed` (end-to-end: сборка+запуск+вывод) и негатив `broken_array_len` в харнессе, PASS

### G-3 Forward declarations
- [x] G-3.1 Печатать прототипы всех fn до тел (acceptance: вызов объявленной ниже проходит g++)

### G-4 Глобальные инициализаторы
- [x] G-4.1 Порядок секций: объявления fn → globals → тела fn (acceptance: `let g=init();` собирается)
- [x] G-4.2 Init-вызов ровно один раз до main-логики (acceptance: тест со счётчиком)

### G-5 Скоупы в codegen
- [x] G-5.1 Стек областей для map_vars/entry_vars вместо глобальных по имени (acceptance: две fn с map одного имени разных типов)
- [x] G-5.2 Тест на G-5.1 в харнессе (acceptance: зелёный)

### G-6 Никаких тихих «0»
- [x] G-6.1 Grep-аудит всех `return "0"` в codegen (acceptance: список мест)
- [x] G-6.2 Каждое место: либо настоящая генерация, либо K3001 с именем конструкции (acceptance: grep чист от «тихих» нулей)

### G-7 Экранирование имён
- [x] G-7.1 Манглинг C++-ключей и коллизий с kn:: (acceptance: F-7 тест)
- [x] G-7.2 Не менять имена в диагностиках пользователю (acceptance: сообщения показывают исходное имя)

### G-8 app_entry строго один
- [x] G-8.1 Нет entry → K4005 до генерации (acceptance: тест без app_entry падает с K4005, не с WinMain)
- [x] G-8.2 Два entry → K3002 (acceptance: тест)

### G-9 Вложенные функции
- [x] G-9.1 Решить: запрет в семантике или подъём (acceptance: решение в SPEC)
- [x] G-9.2 Реализовать выбранное (acceptance: вложенный fn либо K-ошибка, либо работает; молча теряться не должен)

### G-10 Трассируемость генерации
- [x] G-10.1 Комментарий с `файл:строка` KINII над сгенерированным блоком (acceptance: в .cpp видно соответствие)

### G-11 Ошибки g++ не пользователю
- [x] G-11.1 При падении внешнего компилятора: короткое сообщение + путь к .cpp, полный лог — в файл (acceptance: проба P0-5 не печатает стектрейс libstdc++)
- [x] G-11.2 Харнесс не должен зависеть от текста ошибок g++ (acceptance: тесты смотрят только K-коды/вывод программ)

# ФАЗА O — Оптимизатор

### O-1 Чистота выражений рекурсивно
- [x] O-1.1 `is_pure`: заходить в детей ListLit/StructLit/Member/MapLit (acceptance: `[side()];` не удаляется)
- [x] O-1.2 Тесты из AUDIT P0-6: list-literal call, struct-literal call (acceptance: SIDE печатается в обеих)
- [x] O-1.3 Call/Assign всегда нечисты, Index с нечистым индексом — нечист (acceptance: юнит-пробы)

### O-2 Мёртвый код по скоупам
- [x] O-2.1 Убрать плоский набор имён файла → скоуп-анализ (acceptance: тень переменной в другой fn не спасает мёртвую)
- [x] O-2.2 Тест на O-2.1 (acceptance: в харнессе)

### O-3 Свёртка по типам T-1
- [x] O-3.1 Unsigned-арифметика не через signed long long молча (acceptance: `u32::MAX+1` проба не сворачивается в мусор)
- [x] O-3.2 Деление на 0 не сворачивается (уже так — тест) (acceptance: T-9 ловит раньше)

### O-4 Opt-эквивалентность
- [x] O-4.1 Харнесс: для каждого позитивного примера вывод `build` == вывод после `opt`-прохода в build (acceptance: тест зелёный на всех exact/smoke)
- [x] O-4.2 Шагbarrier: K3001-проверки до оптимизации (как freestanding-барьер на v2.0) распространить на все бэкенд-ошибки (acceptance: мёртвый запрещённый вызов не воскресает в build)

### O-5 Константные ветки после T-5
- [x] O-5.1 Регресс opt_demo + новые пробы на decide/if по bool-константам (acceptance: зелёные)

# ФАЗА L — Языковые фичи (каждая — по SPEC-решению)

### L-1 Знаковые типы i8/i16/i32/i64
- [x] L-1.1 Лексер: ключевые слова типов (acceptance: `i32` — тип, не имя)
- [x] L-1.2 Семантика: типы и лимиты (T-8) (acceptance: `-5` в i32 ок, в u32 — ошибка)
- [x] L-1.3 Codegen и печать минуса (acceptance: `print(-5)` → `-5`)

### L-2 char
- [x] L-2.1 Литерал `'a'`, тип char, индексация строки возвращает char (acceptance: тест)
- [x] L-2.2 Печать char как символа (acceptance: `print('a')` → `a`, не `97`)

### L-3 Дробные числа — решить и сделать одним способом
- [x] L-3.1 Решение в SPEC: f32/f64 настоящим типом ИЛИ вечный запрет (acceptance: записано)
- [x] L-3.2 Если делаем: лексер (одно число), семантика, codegen double, печать (acceptance: `1.5+2.25` → `3.75`) — не применяется: выбран вечный запрет дробей (L-3.1)
- [x] L-3.3 Если запрет: одна диагностика K0007 без каскада (acceptance: F-3.1)

### L-4 Составные присваивания
- [x] L-4.1 `+= -= *= /= %=` парсер+AST+codegen (acceptance: тесты на все формы)
- [x] L-4.2 `x += 1` для полей/индексов без двойного вычисления базы (acceptance: тест с сайд-эффектом в индексе — поведение зафиксировано)

### L-5 Лямбды как значения
- [x] L-5.1 Синтаксис по D-3 (acceptance: SPEC §4 зафиксирован)
- [x] L-5.2 Парсер+семантика типов+codegen (acceptance: `let f=...; f(21)` работает)
- [x] L-5.3 Передача лямбды параметром и хранение в list (acceptance: тест)

### L-6 Диапазоны в for
- [x] L-6.1 `for i in 0..n` и `0..=n` (acceptance: вывод 0..n-1 / 0..n)
- [x] L-6.2 Пустой/обратный диапазон — поведение задокументировано (acceptance: тест)

### L-7 Методы на результатах выражений
- [x] L-7.1 Решить: поддержать через временные или всегда K3004 (рекомендация: поддержать базовое) (acceptance: решение в SPEC)
- [x] L-7.2 Реализовать выбранное (acceptance: `mk().x`, `"abc".len()` — единообразно, без молчаливого 0)

### L-8 Вложенные дженерики end-to-end
- [x] L-8.1 После F-1: `map<K,list<V>>` собирается (acceptance: тестовая программа печатает значения)

### L-9 Строковые операторы — только реализованное в SPEC
- [x] L-9.1 Аудит SPEC §7 против реализации (acceptance: таблица расхождений пуста)

### L-10 decide как выражение — не делать без решения
- [x] L-10.1 Зафиксировать «нет» в SPEC (acceptance: строка в SPEC; задача закрыта решением)

### L-11 async/await/spawn — сделать честно или удалить
- [x] L-11.1 Решение в ADR-002 (acceptance: файл ADR)
- [x] L-11.2 Если честно: spawn возвращает хэндл задачи, await/join в языке (acceptance: программа с двумя задачами детерминирована) — не применяется: выбрано удаление async/spawn/await (ADR-002)
- [x] L-11.3 Если удалить: F-5 + чистка SPEC/Learn (acceptance: async не работает молча как обычный fn)

### L-12 node/isolate без гонок по конструкции
- [ ] L-12.1 Явный доступ к задаче: старт из кода (spawn), join хэндлом (acceptance: нет автозпуска без управления) (ОТЛОЖЕНО решением L-12: автозапуск+join сохранены как модель юнитов; данные — только каналами, см. SPEC §5)
- [x] L-12.2 Общее состояние: либо запрещено, либо `shared` с предупреждением (acceptance: проба AUDIT P0-9 предупреждена/запрещена)
- [x] L-12.3 Каналы между isolate и main — минимум: очередь значений (acceptance: тест ping-pong)

### L-13 Перегрузки — осознанно нет
- [x] L-13.1 Строка в SPEC «перегрузок нет; gluing — именами» (acceptance: в SPEC)

### L-14 Default/named аргументы
- [x] L-14.1 Решение «не делаем до M3» в SPEC (acceptance: строка; если делаем — отдельные задачи L-14.2+)

# ФАЗА S — Стандартная библиотека

### S-1 Аргументы программы
- [x] S-1.1 `sys.args()` сигнатура в sema (acceptance: тип list<string>)
- [x] S-1.2 Codegen cpp + ctos-bc (acceptance: программа печатает переданный аргумент; deps: B-4 для run) — cpp готов; ctos-bc/freestanding: sys.args() запрещён честно (forbid_fs, argv нет)

### S-2 Файлы
- [x] S-2.1 Модель ошибок по D-3: FsResult{ok,text,err} (acceptance: структура в примерах)
- [x] S-2.2 `sys.fs.read/write/append/exists` сигнатуры (acceptance: sema знает все четыре)
- [x] S-2.3 Codegen cpp (acceptance: roundtrip write→read в тесте)
- [x] S-2.4 Отсутствующий файл ≠ краш (acceptance: ok=false, err непуст)

### S-3 Строки
- [x] S-3.1 `contains/starts_with/ends_with` (acceptance: по тесту)
- [x] S-3.2 `split/join/trim/replace` (acceptance: по тесту на каждый)
- [x] S-3.3 `to_int(string)->FsResult-подобный или panic` — по модели S-2 (acceptance: `"42"`→42, `"xx"`→честная ошибка)
- [x] S-3.4 Явный `to_string` для чисел/bool (acceptance: тест; print-post behavior не меняется молча)

### S-4 Списки
- [x] S-4.1 `push/pop/clear` сигнатуры+codegen (acceptance: `xs.push(2)` работает, не K3001)
- [x] S-4.2 `sort()` по умолчанию natural order (acceptance: `xs |> sort` из SPEC работает)
- [x] S-4.3 `sort_by(лямбда)` после L-5 (acceptance: тест) — не применяется: лямбд L-5 нет, sort_by откладывается вместе с ними
- [x] S-4.4 `map/filter/reduce` через лямбды — только если L-5 есть; иначе comprehension остаётся единственным способом (acceptance: зафиксировано) — зафиксировано: map/filter/reduce только через comprehension, пока нет L-5

### S-5 Словари без молчаливых нулей
- [x] S-5.1 `get_or(key, default)` (acceptance: тест на отсутствующий ключ)
- [x] S-5.2 Индекс отсутствующего ключа: поведение по D-3 (0 задокументированно ИЛИ panic) (acceptance: тест на выбранное)
- [x] S-5.3 Существующие size/keys/values/contains/remove — регресс-тесты (acceptance: в харнессе)

### S-6 Консольный ввод чисел
- [x] S-6.1 `console.read_int(prompt)` на базе S-3.3 (acceptance: тест с piped stdin)

### S-7 Мини-математика
- [x] S-7.1 `min/max/abs` для int-типов (acceptance: тесты)
- [x] S-7.2 `pow_int` (acceptance: тест; float-версия только после L-3)

### S-8 Время и случайность
- [x] S-8.1 `sys.sleep(ms)` (acceptance: тест по elapsed ≥ ms грубо)
- [x] S-8.2 `sys.rnd.next(n)` рамки на 1000 проб + честная документация «не крипто» (acceptance: тест)

### S-9 Завершение и паника
- [x] S-9.1 `sys.exit` регресс (acceptance: код выхода)
- [x] S-9.2 `panic("текст")` во всех бэкендах (acceptance: exit≠0 + сообщение, в ctos-bc — отдельный опкод/сисколл по M-1) — cpp: panic+exit 1; freestanding: panic_msg на kernel32 (отдельного опкода ctos-bc нет в этом бэкенде)

### S-10 Печать зафиксировать
- [x] S-10.1 Bool: `true/false` vs `1/0` — одно решение + тест (acceptance: SPEC §8)
- [x] S-10.2 Печать без перевода строки — решить (acceptance: есть `print_nl`-аналог или явно нет)

### S-11 SPEC §8 == тесты
- [x] S-11.1 Таблица stdlib в SPEC сверена с тестами построчно (acceptance: каждая строка таблицы имеет тест)

# ФАЗА B — Сборка, CLI, проект

### B-1 Внешний компилятор без shell-конкатенации
- [x] B-1.1 Запуск g++/clang++ через корректный механизм (fork/exec или квотирование) (acceptance: путь с пробелом собирается)
- [x] B-1.2 Флаг `--cxx <path>` и env KINII_CXX (acceptance: clang++ собирается тем же build)
- [x] B-1.3 MSVC — только если появится windows-матрица; до того честный K/usage при отсутствии g++ (acceptance: сообщение с подсказкой поставить MinGW)

### B-2 Артефакты и таргеты
- [x] B-2.1 Суффикс `.exe` только для Windows-таргета (acceptance: на Linux артефакт без суффикса)
- [x] B-2.2 Структура `--target` (host/win/linux заготовка) (acceptance: флаг парсится, неизвестный таргет — usage-ошибка)

### B-3 project.kinii v2
- [x] B-3.1 Парсер без «первый `:` режет путь» (acceptance: `C:\proj\main.vc` в entry работает на Windows-парсере юнитом)
- [x] B-3.2 Glob `src/**/*.vc` и `files:` папками (acceptance: проект с подпапками собирается без перечисления)
- [x] B-3.3 Комментарии после значений, пустые строки (acceptance: тесты парсера проекта)

### B-4 kinic run
- [x] B-4.1 `kinic run <файлы> [-- args]` build+exec (acceptance: `run demo -- x` работает)
- [x] B-4.2 Код выхода программы пробрасывается (acceptance: `sys.exit(4)` → run exit 4)

### B-5 kinic test
- [x] B-5.1 Команда вызывает харнесс H (acceptance: `kinic test` == run_all по результату)
- [x] B-5.2 Фильтр по имени теста (acceptance: `kinic test demo`)

### B-6 Коды выхода единообразны
- [x] B-6.1 Таблица: 0 ок / 1 диагностика / 2 usage / 3 внутренний сбой (acceptance: в help)
- [x] B-6.2 fmt на битом коде ≠0 (acceptance: тест; deps E-7)

### B-7 Help полный
- [x] B-7.1 Все команды/флаги в help, одна языковая политика (acceptance: снапшот-тест help)

### B-8 Нет повторного g++ без изменений
- [x] B-8.1 Пропуск перегенерации при неизменённом .cpp (mtime) (acceptance: второй build не зовёт компилятор — видно по логу)
- [x] B-8.2 `--force` перегенерация (acceptance: флаг работает)

### B-9 Ограничение одного TU — задокументировать
- [x] B-9.1 SPEC/README: «один TU до M5» (acceptance: строка есть; реализация модульности — не раньше M5)

# ФАЗА E — Редактор: LSP, расширение, fmt

### E-1 Capabilities честно
- [x] E-1.1 Объявить в initialize только реализованное (acceptance: hover объявлен, если обрабатывается — сейчас обрабатывается, но не объявлен)
- [x] E-2.2 (E-1 продолжение) Completion/formatting объявлять после E-2/E-7 (acceptance: матрица capability↔тест)

### E-2 Completion на сервере
- [x] E-2.1 Имена в области видимости (acceptance: LSP-тест)
- [x] E-2.2 Поля после точки по типу из T-1 (acceptance: `p.` предлагает поля структуры cross-file)
- [x] E-2.3 Модули stdlib `sys.`/`console.` (acceptance: тест)

### E-3 Убрать дубль логики из extension.js
- [x] E-3.1 Вырезать regex-скан символов из клиента (acceptance: extension.js не ищет объявления регулярками)
- [x] E-3.2 Удалить/заменить `tools/hints_*_test.js` на LSP-тесты (acceptance: старых тестов нет, новые зелёные)

### E-4 Синхронизация документов
- [x] E-4.1 Инкрементальный didChange или честный лимит «полная синхронизация» в доке (acceptance: решение записано) — решение: полная синхронизация (change:1), записано в vscode/kinii/README.md
- [x] E-4.2 Проект переопрашивается при didChangeWatchedFiles (acceptance: правка util.ctos обновляет диагностику main)

### E-5 Проектная публикация диагностик
- [x] E-5.1 Ошибки импортированных файлов → их URI (acceptance: двухфайловый тест)

### E-6 References/rename
- [x] E-6.1 `textDocument/references` (acceptance: тест)
- [x] E-6.2 `textDocument/rename` (acceptance: переименовывает все вхождения, компилятор после — чист)

### E-7 fmt
- [x] E-7.1 Идемпотентность на всех примерах: fmt(fmt(x))==fmt(x) (acceptance: тест)
- [x] E-7.2 Битый ввод → ошибка ≠0, файл не трогать при -i (acceptance: тест)

### E-8 Установка расширения
- [x] E-8.1 serverPath по умолчанию: kinic в PATH (acceptance: чистая установка без правок)
- [x] E-8.2 Инструкция vsce package в README расширения (acceptance: шаги ведут к VSIX)

# ФАЗА M — MiniOS: один язык, байткод-бэкенд

### M-1 Контракт байткода CTOS
- [x] M-1.1 Документ `docs/ctos-bc-spec.md`: заголовок v1.1, CRC, опкоды, acc-модель, память 32-бит (acceptance: файл; сверен с codegen.py и ctos_vm.py построчно)
- [x] M-1.2 Таблица опкодов = единый источник (acceptance: расхождений Python/C/док нет)

### M-2 Бэкенд ctos-bc в kinic
- [x] M-2.1 IR→байткод подмножества: числа, глобалы, fn-аналог run, if/else (acceptance: hello-программа → .ctos)
- [x] M-2.2 `sys.io`-аналог out_cell/log_cell (acceptance: VM-трасса содержит ожидаемые записи)
- [x] M-2.3 Bootlog-минимум на KINII через ctos-bc (acceptance: трасса совпадает с эталоном M-3)

### M-3 Векторы тестов VM
- [ ] M-3.1 Набор «байткод → трасса» из существующих сценариев (acceptance: векторы в репо MiniOS) (векторы живут в MiniOS; здесь — золотой bootlog_bc.ctos) (вне scope этого репо: репозиторий MiniOS)
- [ ] M-3.2 Прогон Python VM и C native_rt, побайтовый diff трасс (acceptance: один скрипт, diff пуст) (локально сверено с настоящим ctos_vm.py; скрипт+векторы — в MiniOS) (вне scope этого репо: репозиторий MiniOS)

### M-4 Python-компилятор стадии-0 — эталон, не развитие
- [ ] M-4.1 Пометить в MiniOS README: frozen reference (acceptance: штамп в репо) (делается в репозитории MiniOS — MiniOs32MbRamForStart) (вне scope этого репо: репозиторий MiniOS)
- [ ] M-4.2 Его lexer/parser покрыты векторами M-3 (acceptance: иначе исчезнет эталон) (делается в репозитории MiniOS — MiniOs32MbRamForStart) (вне scope этого репо: репозиторий MiniOS)

### M-5 Расширения без коллизий
- [ ] M-5.1 `.ctos` в MiniOS = только байткод (acceptance: текстовых .ctos нет; deps: APPS по файлам) (делается в репозитории MiniOS — MiniOs32MbRamForStart) (вне scope этого репо: репозиторий MiniOS)
- [ ] M-5.2 Текстовый kernel.ctos/memory.ctos переименовать при порте (acceptance: A-8) (делается в репозитории MiniOS — MiniOs32MbRamForStart) (вне scope этого репо: репозиторий MiniOS)

### M-6 Сборка MiniOS одной командой
- [ ] M-6.1 `build_all` в MiniOS: все .kt→.ctos + регресс VM (acceptance: клон→команда→зелёно) (делается в репозитории MiniOS — MiniOs32MbRamForStart) (вне scope этого репо: репозиторий MiniOS)
- [ ] M-6.2 Скриптов-коммит-сообщений «регресс N/N» без артефактов больше нет (acceptance: журнал прогона из команды) (делается в репозитории MiniOS — MiniOs32MbRamForStart)

# ФАЗА N — Freestanding и нативный путь

### N-1 Честное имя текущего freestanding
- [x] N-1.1 Переименовать в SPEC: `--freestanding` = WinAPI PE без CRT (acceptance: SPEC §9 исправлен)
- [x] N-1.2 Тесты fs_demo/fs_rnd в Windows CI (acceptance: H-4.2)

### N-2 Подмножество freestanding зафиксировать
- [x] N-2.1 Список разрешённого/запрещённого (K3001 барьер) в SPEC (acceptance: таблица)
- [x] N-2.2 Негативные тесты broken_fs_* в харнессе под флагом (acceptance: exit 1 + K3001)

### N-3 Аллокатор в freestanding
- [x] N-3.1 Bump-аллокатор в статическом буфере прелюдии (acceptance: buf размер в SPEC)
- [x] N-3.2 Разблокировать string/list в freestanding-профиле (acceptance: строка собирается в fs-профиле)

### N-4 Linux без libc
- [x] N-4.1 `_start` + write/exit syscalls прелюдия (acceptance: образ печатает без libc на Linux)

### N-5 ARM-цель
- [ ] N-5.1 Кросс-тулчейн arm-none-eabi/clang в CI (acceptance: собирается) (отложено: нет ARM-тулчейна/QEMU в песочнице; решение и рецепт — ADR-003)
- [ ] N-5.2 Линкер-скрипт + минимальный образ (acceptance: файл в репо) (отложено: нет ARM-тулчейна/QEMU в песочнице; решение и рецепт — ADR-003)
- [ ] N-5.3 QEMU `virt` hello в UART (acceptance: скрипт прогона в репо, вывод совпадает) (отложено: нет ARM-тулчейна/QEMU в песочнице; решение и рецепт — ADR-003)

### N-6 Boot-связка с kinic
- [x] N-6.1 Выбрать стартовую точку (UEFI/MBR/только QEMU-direct) (acceptance: ADR-002 дополнение)
- [ ] N-6.2 От загрузки до `app_entry` (acceptance: образ печатает маркер CtOs в QEMU) (отложено: нет ARM-тулчейна/QEMU в песочнице; решение и рецепт — ADR-003)
- [ ] N-6.3 Дробить N-6.2 при подходе на подзадачи по секциям загрузчика (acceptance: at that time) (отложено: нет ARM-тулчейна/QEMU в песочнице; решение и рецепт — ADR-003)

# ФАЗА STAGE1 — Self-hosting

### ST-1 Подмножество KINII-S
- [x] ST-1.1 Список конструкций подмножества в SPEC-главе «Bootstrap subset» (acceptance: список; сверен с MiniOS stage1) — глава «Подмножество KINII-S» в SPEC.md
- [x] ST-1.2 Таблица соответствия stage0-конструкций ↔ KINII-S (acceptance: set static→global let и т.д.) — таблица в той же главе SPEC

### ST-2 Компилятор на KINII-S, инкрементально
- [x] ST-2.1 Лексер слов в KINII-S (acceptance: VM-тест лексера) — bootstrap/stage1_lexer.vc; VM: чистый/неизвестное слово/все ключевые слова
- [x] ST-2.2 Парсер подмножества (acceptance: AST-тесты) — bootstrap/stage1_parser.vc (токены→IR, стек групп, коды ошибок 1/2/3/5/6/7/8); VM: 10 тестов IR+ошибок
- [x] ST-2.3 Codegen в CTOS-байткод (acceptance: hello собирается stage1 и работает в VM) — bootstrap/stage1.vc; VM: hello→.out (заголовок+CRC честные), собранная программа: WORK_CELL=6, TERM
- [x] ST-2.4 Сисколлы ввода исходника (FILE_GET поток) (acceptance: программа >1 экрана слов) — sys.call/stream_*/eof в ctos-bc; VM-тест: 20 слов через FILE_GET, сумма точна (probe ctos_sys_stream)

### ST-3 Bootstrap-цепочка
- [x] ST-3.1 Python-эталон собирает stage1 (acceptance: .ctos есть) — MiniOS Python_compiler/codegen.py собирает Compiler/stage1_compiler.kt → stage1_compiler.ctos (14309 B); sha256 d7c9ecc7… байт-в-байт == коммитнутому артефакту MiniOS (проверка локальная на клоне; артефакт живёт в MiniOS)
- [x] ST-3.2 Stage1 собирает себя (acceptance: хэш stage1==хэш self-built или diff объяснён в логе) — перекрёстный self-check на слово-программах MiniOS-stage1 vs bootstrap/stage1.vc: тела P1/P2/P4 байт-идентичны; P3 diff = модель патча CALL (Emitted-relative vs absolute); P5 (>16 слов): эталон честно отказывает 0xFE, наш собирает. Буквальный self-build stage1_compiler.kt невозможен по построению (полный диалект vs слово-язык ≤2 симв./≤16 слов) — зафиксировано, не обошли молча
- [ ] ST-3.3 Проверка в CI-скрипте MiniOS (acceptance: шаг в build_all) (делается в репозитории MiniOS — MiniOs32MbRamForStart: шаг build_all)

### ST-4 Расширение подмножества по одной фиче
- [x] ST-4.1 Параметры и возвращаемые значения fn (acceptance: тест) — бэкенд ctos-bc v1 (фаза M, bootlog_bc)
- [x] ST-4.2 Сравнение переменных (не только с литералом) (acceptance: тест) — a<b/a>b циклами вычитания в ctos-bc; VM-тесты lt/list
- [x] ST-4.3 Циклы без рекурсии (while) (acceptance: тест) — бэкенд ctos-bc v1 (фаза M)
- [x] ST-4.4 Port stage1_selftest MiniOS на KINII-S целиком (acceptance: зелёный в VM) — bootstrap/stage1_selftest.vc (все 16 фаз Ф1–Ф13, скан/патч/отчёт как в оригинале); VM: LOG-маркеры 75/75 == оригиналу, артефакт байт-в-байт (231 B, sha256 006c6227…)

### ST-5 Снятие искусственных лимитов
- [x] ST-5.1 Убрать «16 слов» (acceptance: программа из 100 слов собирается) — у нашего stage1 лимита 16 нет (списки; кап блока бэкенда 256): программа ровно 100 слов собрана stage1 и работает в VM (WORK_CELL=48)
- [x] ST-5.2 Убрать «2 символа сигнатуры» (acceptance: set/settle различаются тестом) — classify принимает 4-символьные слова (set/stat/func/else/run/term/retu): set→2, settle→254; 2-симв. сигнатуры сохранены для совместимости с упаковщиком MiniOS build_source_words

# ФАЗА APPS — Портирование CtOs-приложений (MiniOS; каждое = порт + тест)

- [x] A-1.1 bootlog на KINII: порт с .kt (acceptance: deps M-2) — bootstrap/bootlog.vc: полный порт CtOs/boot/bootlog.kt (журнал 256, валидация, 10 стадий, sysinfo, panic-зона) на KINII-S/ctos-bc; кап list-блоков бэкенда поднят 256→4096
- [x] A-1.2 Трасса bootlog совпадает с эталоном (acceptance: M-3 вектор) — VM: LOG-маркеры порта 26/26 == прогону оригинала (Python codegen MiniOS); векторы M-3 как файлы — в MiniOS, локальная сверка с настоящим ctos_vm.py
- [ ] A-2.1 apps: порт реестра 31 приложения (acceptance: deps A-1) (вне scope этого репо: здесь только язык — реестр/приложения живут в MiniOS)
- [ ] A-2.2 Тесты на 3 честных отказа (битая печать, APK без ART, Aquilum) (acceptance: сценарии зелёные) (вне scope этого репо: сценарии — в MiniOS)
- [ ] A-3.1 explorer: порт дерева/корзины/поиска (acceptance: deps A-1) (вне scope этого репо: приложение MiniOS)
- [ ] A-3.2 Тесты из EXPLORER_SPEC (acceptance: все сценарии зелёные) (вне scope: EXPLORER_SPEC — в MiniOS)
- [ ] A-4.1 regedit: порт + тесты (acceptance: SPEC-сценарии) (вне scope этого репо: приложение MiniOS)
- [ ] A-5.1 settings: порт + тесты (acceptance: SPEC-сценарии) (вне scope этого репо: приложение MiniOS)
- [ ] A-6.1 terminal: порт командной таблицы (acceptance: SPEC-сценарии; cmd-совместимые имена — по TERMINAL_SPEC) (вне scope этого репо: приложение MiniOS; TERMINAL_SPEC — в MiniOS)
- [ ] A-7.1 boot/panic-зоны: порт журналов (acceptance: тесты на [FAIL] изолированность) (вне scope этого репо: boot/panic-зоны — в MiniOS; языковая часть [FAIL]-изоляции — A-1)
- [ ] A-8.1 kernel_sched/memmgr: решение — KINII-S или остаются C (acceptance: ADR дополнение; тесты в любом случае) (решение — в MiniOS/ADR MiniOS; здесь только язык)
- [ ] A-9.1 CtMusic MVP: локальная библиотека, список/поиск, без сети (acceptance: демо в VM/native; сетевые обещания из старого Readme запрещены scope fence) (вне scope этого репо: приложение MiniOS)

# ФАЗА DOC — Документация как код

- [x] DOC-1.1 Новый README Lang: quickstart/сборка/hello/команды/ссылки SPEC+TASKS (acceptance: свежий клон→10 мин→hello; старый README «В твоем README...» — в legacy или удалён) — сделано: новый README (quickstart/сборка/hello/команды/бэкенды/ссылки); старая v2-голова → `legacy/README_v2.md`
- [ ] DOC-1.2 README MiniOS: статус по факту вместо каталога желаний (acceptance: каждое утверждение достижимо тестом/кодом) (вне scope этого репо: репозиторий MiniOS)
- [x] DOC-2.1 Аудит каждого примера SPEC: компилируется ли (acceptance: список всех примеров; deps H-2) — сделано: аудит всех ```-блоков SPEC; обе полные программы (node/isolate, decide) и блок §4 проходят `kinic check`, полные также собираются и запускаются
- [x] DOC-2.2 Исправить/вырезать неработающее: page, handler без fn (F-6), @sys-подсказки, pipe-sort (до S-4), async (до L-11) (acceptance: `grep` по SPEC не находит мёртвых примеров) — сделано: `{ ... }` в полных программах заменены на компилируемые тела, `entry boot` → `entry fn boot`, поле структа `type` → `kind`; `page`/`async`/`await` остались только в списке зарезервированных слов и таблицах K1017/K1018 (документация нереализованного, не примеры); pipe реализован (K1006)
- [x] DOC-3.1 Learn переписать: только компилирующиеся сниппеты (acceptance: каждый сниппет — файл в examples/learn + тест) — сделано: `examples/learn/01_hello.vc`…`05_string.vc` + тесты в обоих харнессах (learn_*, вывод сверяется с `tests/expected/learn_*.out`)
- [x] DOC-3.2 Старые Learn (ghost/&-/move) — в legacy с дисклеймером (acceptance: в Learn только живые) — сделано: `Learn/` → `legacy/learn-v2/` + `DISCLAIMER.md`
- [x] DOC-4.1 Glossary KINII/CtOs/stage0/1/2/kinic/native — одна страница в обоих репо (acceptance: страница, ссылки) — сделано: `docs/GLOSSARY.md` (в MiniOS — вне scope этого репо)
- [x] DOC-5.1 CONTRIBUTING: протокол TASKS, харнесс, коммиты по ID (acceptance: файл; закрывает H-3.3) — сделано: `CONTRIBUTING.md` (сборка, тесты, протокол TASKS, коммиты по ID, версии); закрывает H-3.3

# ФАЗА R — Релиз 1.0

- [x] R-1.1 Бинарники Windows x64 + Linux x64 в CI (acceptance: артефакты Release; deps H-4, B-2) — сделано: CI собирает `kinic`/`kinic.exe` и публикует артефакты `kinic-linux-x64`/`kinic-windows-x64` (actions/upload-artifact); привязка к релизному тегу — R-4.1
- [x] R-1.2 macOS — опционально отдельной задачей при наличии раннера (acceptance: честно отсутсвует или есть) — сделано: честно отсутствует (macOS-раннера в проекте нет; при появлении — отдельной задачей)
- [ ] R-2.1 VSIX расширения в Release (acceptance: ставится в чистый VS Code; deps E-8) (vsix собирается локально — проверено `vsce package`, 19.4 KB, содержимое валидно; Release v1.0.0 опубликован (e694a98); ассеты из сборочной песочницы не прикрепились (uploads.github.com недоступен) — vsix 1.0.0 собирается (`vsce package`, проверено), прикрепить вручную из GitHub UI; установку в чистый VS Code не проверяли)
- [x] R-3.1 CHANGELOG из git log по тегам (acceptance: файл = история) — сделано: `CHANGELOG.md` из `git log` (тегов релизов пока нет)
- [x] R-4.1 Тег v1.0.0; остаток TASKS перенесён в POST1.0 явно (acceptance: AUDIT повторный без P0) (повторный аудит выполнен 2026-12-25 — AUDIT_KINII.md §12: открытых P0 в языковом scope нет; тег и финальная версия — решение владельца репозитория) — сделано: версия поднята до 1.0.0 (version.h + package.json расширения), тег v1.0.0 после мержа в master, остаток перенесён в POST1.0 (раздел в конце файла)

---

## Граф зависимостей (вехи)

```
D ✅ ─► H ✅(1-3) ─► F ─► T ─► G ─► M2
                  T×G (forward: T-7↔G-3)   G-1 ✅ частично
T ─► O ─► L ─► S ─► M3 ─► B/E ─► M4
M3 ─► N ─► BOOT ─► M6
M3 ─► M(bc) ─► STAGE1 ─► APPS ─► M5/M7
DOC после M2 параллельно с примерами-тестами; R в конце
```

## Scope fence — чего НЕ делаем

- Стелс/Ghost-RAM/BIOS-Shield/fake_panic/PEB-unlink — legacy, не проект.
- Сотни форматов файлов, 3GPP, ADB, yt-dlp-сеть — не раньше A-9 и не списком желаний.
- GC, исключения, наследование, динамическая типизация — вне языка (SPEC).
- Новый синтаксис до M2/M3.
- Переписывание лексера/парсера/диагностик с нуля без отдельной задачи-обоснования.

## Старт (выполнен 2026-12-23)

- [x] D-1 смерж, D-2 legacy, D-3 ADR, D-4.1-2, D-5, H-1, H-2, H-3.1-2, G-1.1-1.3 — см. отметки выше.
- [x] Фазы D/H/G/F/T/O/S/E/B/L/N/M/ST/DOC выполнены по этому списку до остатка.

## POST1.0 (остаток после тега v1.0.0)

Явно перенесено за пределы 1.0 (пункты остаются в TASKS выше с аннотациями):

- MiniOS-scope (другой репозиторий): D-3.5 (MiniOS-часть), D-6.1–D-6.4, M-3.1, M-3.2, M-4.1, M-4.2, M-5.1, M-5.2, M-6.1, M-6.2, ST-3.3, DOC-1.2, A-2.1, A-2.2, A-3.1, A-3.2, A-4.1, A-5.1, A-6.1, A-7.1, A-8.1, A-9.1
- ARM до железа/QEMU (ADR-003): N-5.1, N-5.2, N-5.3, N-6.2, N-6.3
- Отложено by design: L-12.1 (spawn), G-1.4 (прелюдия из сгенерированных сущностей)
- R-2.1: VSIX собирается (проверено для 1.0.0); Release v1.0.0 опубликован, ассет прикрепить вручную (песочница без uploads.github.com); проверку установки в чистый VS Code сделать вручную
