// Семантический анализ KINII.
//
// Находит то, что парсер не может знать:
//   1. Неизвестные имена — с подсказкой «может быть, вы имели в виду X»
//      (Левенштейн по всем видимым символам) и ссылкой, где объявлен похожий.
//   2. Несоответствие типов — «let u32 x = "привет";».
//   3. Дубликаты объявлений, число аргументов вызовов, несуществующие поля.
//   4. Полнота decide (ветка else) и пустые decide.
//   5. Системное окружение: sys.*, host.*, console.*, print(...) и т.п.

#include "kinii/sema.h"
#include "kinii/diagnostic.h"

#include <algorithm>
#include <set>

namespace kinii {

// TypeExpr из выведенного Type — только для write-back в Let без аннотации.
// Кодогенератор регистрирует карты (map_vars_) по аннотации s->type:
// без write-back inferred-карта не попадала в реестр, и m.size (валиден по
// SPEC) умирало в g++ на .kn__size. Неподдерживаемые виды -> nullptr (auto).
static TypeP type_expr_of(const TypePtr& t) {
    if (!t) return nullptr;
    auto named = [](const std::string& n) {
        auto te = std::make_unique<TypeExpr>();
        te->kind = TypeExpr::Named;
        te->name = n;
        return te;
    };
    switch (t->kind) {
        case Type::Bool: return named("bool");
        case Type::Char: return named("char");
        case Type::String: return named("string");
        case Type::Int: return named(t->name.empty() ? "i64" : t->name);
        case Type::Struct:
        case Type::Enum: return named(t->name);
        case Type::List: {
            TypeP e = type_expr_of(t->elem);
            if (!e) return nullptr;
            auto te = std::make_unique<TypeExpr>();
            te->kind = TypeExpr::List;
            te->elem = std::move(e);
            return te;
        }
        case Type::Map: {
            TypeP k = type_expr_of(t->elem);
            TypeP v = type_expr_of(t->val);
            if (!k || !v) return nullptr;
            auto te = std::make_unique<TypeExpr>();
            te->kind = TypeExpr::Map;
            te->elem = std::move(k);
            te->val = std::move(v);
            return te;
        }
        default: return nullptr;
    }
}

// L-12: есть ли канал внутри (вложенно) в типе.
static bool contains_channel_deep(const Type* t) {
    if (!t) return false;
    if (t->kind == Type::Channel) return true;
    if (t->kind == Type::List || t->kind == Type::Array)
        return contains_channel_deep(t->elem.get());
    if (t->kind == Type::Map)
        return contains_channel_deep(t->elem.get()) ||
               contains_channel_deep(t->val.get());
    return false;
}

Symbol* Scope::find(const std::string& name) {
    Scope* s = this;
    while (s) {
        auto it = s->syms.find(name);
        if (it != s->syms.end()) return &it->second;
        s = s->parent;
    }
    return nullptr;
}

const Symbol* Scope::find(const std::string& name) const {
    const Scope* s = this;
    while (s) {
        auto it = s->syms.find(name);
        if (it != s->syms.end()) return &it->second;
        s = s->parent;
    }
    return nullptr;
}

namespace {

// type_size_of/type_text_of переехали в type.cpp (type_byte_size/type_to_text) — T-1.

// Точка-путь вида "console.print" — пусто, если это не цепочка имён через точку.
std::string dotted_path(const Expr* e) {
    if (!e) return "";
    if (e->kind == Expr::Ident) return e->text;
    if (e->kind == Expr::Member && !e->kids.empty()) {
        std::string base = dotted_path(e->kids[0].get());
        if (base.empty()) return "";
        return base + "." + e->field;
    }
    return "";
}

size_t lev(const std::string& a, const std::string& b) {    const size_t n = a.size(), m = b.size();
    std::vector<size_t> prev(m + 1), cur(m + 1);
    for (size_t j = 0; j <= m; ++j) prev[j] = j;
    for (size_t i = 1; i <= n; ++i) {
        cur[0] = i;
        for (size_t j = 1; j <= m; ++j) {
            size_t cost = (a[i - 1] == b[j - 1]) ? 0 : 1;
            cur[j] = std::min({prev[j] + 1, cur[j - 1] + 1, prev[j - 1] + cost});
        }
        std::swap(prev, cur);
    }
    return prev[m];
}

// Имена, приходящие «из платформы» — не требуют объявления в коде.
bool is_known_root(const std::string& name) {
    // T-12.2/T-12.3: только реально реализованные модули. Фантазийные
    // корни (net/hw/mem/telemetry/fwr/...) и нереализованный range честно
    // получают K2002 в семантике, а не молчаливый проход до K3001 бэкенда.
    static const std::set<std::string> roots = {"sys", "console", "print", "len", "channel", "chan",
                                                "write", "panic", "to_int", "to_string",
                                                "min", "max", "abs", "pow_int"};
    return roots.count(name) != 0;
}

// T-12.1: сигнатуры реализованных системных вызовов — ОДНО место на всю
// семантику: число аргументов, тип первого аргумента (если проверяется),
// тип возврата. Вызовы вне таблицы бэкенд честно отвергает K3001.
// S-2.1: результат файловых операций — честная структура вместо исключений:
// ok=false + err непуст означают отказ, text тогда не определён по смыслу.
TypePtr fs_result_type() {
    TypePtr t = type_struct("FsResult");
    t->fields.push_back({"ok", type_bool()});
    t->fields.push_back({"text", type_string()});
    t->fields.push_back({"err", type_string()});
    return t;
}

struct SysSig {
    const char* path;
    int min_args;
    int max_args;
    TypePtr ret; // nullptr = void
    TypePtr arg0; // nullptr = первый аргумент по типу не проверяем
};

const SysSig* find_sys_sig(const std::string& path) {
    static const std::vector<SysSig> table = {
        {"sys.exit", 1, 1, nullptr, type_int(32, "u32")},
        {"sys.time.now", 0, 0, type_int(64, "u64"), nullptr},
        {"sys.rnd.next", 1, 1, type_int(32, "u32"), type_int(32, "u32")},
        {"console.print", 1, 1, nullptr, nullptr},
        {"console.read_input", 0, 1, type_string(), type_string()},
        {"console.read_line", 0, 1, type_string(), type_string()},
        {"console.read_int", 0, 1, type_int(64, "i64", true), type_string()}, // S-6.1
        {"sys.args", 0, 0, type_list(type_string()), nullptr},                // S-1.1
        {"sys.sleep", 1, 1, nullptr, type_int(64, "u64")},                    // S-8.1
        {"sys.fs.read", 1, 1, fs_result_type(), type_string()},               // S-2.2
        {"sys.fs.write", 2, 2, fs_result_type(), type_string()},
        {"sys.fs.append", 2, 2, fs_result_type(), type_string()},
        {"sys.fs.exists", 1, 1, type_bool(), type_string()},
        // ST-2.4: VM-сисколлы стадии-1 (FILE_GET-поток) — только ctos-bc; в cpp — честный panic.
        {"sys.call", 1, 1, type_int(32, "u32"), type_int(32, "u32")},
        {"sys.stream_set", 1, 1, nullptr, type_int(32, "u32")},
        {"sys.stream_word", 0, 0, type_int(32, "u32"), nullptr},
        {"sys.eof", 0, 0, type_int(32, "u32"), nullptr},
    };
    for (const auto& s : table)
        if (path == s.path) return &s;
    return nullptr;
}

class SemaVisitor {
public:
    SemaVisitor(DiagnosticEngine& dg, FileId fid, FileSema& out, SemaResult& res,
                bool collect_only = false)
        : dg_(dg), fid_(fid), out_(out), res_(res), collect_only_(collect_only) {}

    void walk(const StmtP& prog) {
        if (collect_only_) { collect_top(prog.get()); return; }
        // T-7 фаза тел: сеем корневой скоуп объявлениями этого файла из
        // фазы сбора (out_.top_decls заполнил collect-проход драйвера) —
        // вызов функции объявленной ниже и взаимная рекурсия разрешаются
        // по всему проекту до проверки любого тела.
        push_scope();
        seeded_ = !out_.top_decls.empty();
        if (seeded_)
            for (const auto& kv : out_.top_decls)
                cur()->syms[kv.first] = kv.second;
        structs_["FsResult"] = fs_result_type(); // S-2.1 (своя struct FsResult перекроет)
        walk_stmt(prog.get());
        pop_scope();
    }

private:
    DiagnosticEngine& dg_;
    FileId fid_;
    FileSema& out_;
    SemaResult& res_;
    std::vector<std::unique_ptr<Scope>> scopes_;
    int loops_ = 0; // глубина циклов: break/continue живут только в них

    // Реестр структур текущего файла: имя -> Type::Struct с полями (T-1/T-6).
    std::map<std::string, TypePtr> structs_;

    // Контекст текущей функции для проверок return (T-3.3/T-4). Не стек:
    // FnDecl не вкладываются (node-функции — отдельные FnDecl с save/restore).
    struct FnCtx {
        std::string name;
        TypePtr ret; // Void, если '->' в объявлении нет
        Span decl_span;
        bool has_value_return = false;
    };
    FnCtx fn_ctx_{};
    bool in_fn_ = false;
    // L-5: граница лямбды — индекс скоупа её параметров в scopes_.
    // Переменные из скоупов мельче (локальные окружающие) захвачены снимком.
    int lambda_boundary_ = 0;
    std::string init_lambda_name_; // имя переменной, инициализатор которой идём
    bool in_isolate_ = false; // L-12: тело node/isolate (или его fn) — другой поток
    bool chan_init_ = false;  // L-12: идём прямой инициализатор channel() в let
    int fn_nest_ = 0; // G-9: глубина тел fn/app_entry (вложенный FnDecl — K2024)
    bool collect_only_ = false; // фаза сбора T-7: без тел
    bool seeded_ = false;       // корневой скоуп посеян из фазы сбора (T-7)

    Scope* cur() { return scopes_.back().get(); }

    void push_scope() {
        auto s = std::make_unique<Scope>();
        s->parent = scopes_.empty() ? nullptr : scopes_.back().get();
        scopes_.push_back(std::move(s));
    }
    void pop_scope() { if (!scopes_.empty()) scopes_.pop_back(); }

    TypePtr sym_type_of(const Symbol* s) const {
        return (s && s->type) ? s->type : type_unknown();
    }

    TypePtr struct_field_type(const Type& st, const std::string& field) const {
        for (const auto& f : st.fields)
            if (f.first == field) return f.second;
        return nullptr;
    }

    // Тип структуры по имени: реестр этого файла, затем символы проекта
    // (кросс-файловые поля — T-6.1; порядок обхода файлов — T-7).
    TypePtr find_struct_type(const std::string& name) {
        auto it = structs_.find(name);
        if (it != structs_.end()) return it->second;
        const Symbol* s = scopes_.empty() ? nullptr : cur()->find(name);
        if (!s) s = find_global(name);
        if (s && s->kind == Symbol::Struct && s->type &&
            s->type->kind == Type::Struct)
            return s->type;
        auto tit = out_.top_decls.find(name);
        if (tit != out_.top_decls.end() && tit->second.type &&
            tit->second.type->kind == Type::Struct)
            return tit->second.type;
        auto git = res_.global.find(name);
        if (git != res_.global.end() && git->second.type &&
            git->second.type->kind == Type::Struct)
            return git->second.type;
        return nullptr;
    }

    // Гарантированно возвращает значение на этом пути? Грубая проверка
    // T-4.1: хвост блока, обе ветки if, все ветки decide при наличии else.
    bool stmt_guarantees_return(const Stmt* st) {
        if (!st) return false;
        switch (st->kind) {
            case Stmt::Return:
                return !st->kids.empty();
            case Stmt::Block:
                return list_guarantees_return(st->body);
            case Stmt::If:
                return list_guarantees_return(st->body) &&
                       list_guarantees_return(st->else_body);
            case Stmt::Decide: {
                bool has_else = false;
                for (const auto& c : st->cases) {
                    if (!c.value) has_else = true;
                    else if (!list_guarantees_return(c.body)) return false;
                }
                return has_else && !st->cases.empty();
            }
            default:
                return false;
        }
    }
    bool list_guarantees_return(const std::vector<std::unique_ptr<Stmt>>& body) {
        return !body.empty() && stmt_guarantees_return(body.back().get());
    }

    // Условие if/while/тернарника/comprehension обязано быть bool (T-5.1).
    void check_bool_condition(const Expr* e, const char* what) {
        TypePtr t = expr_type_of(e);
        if (t->kind == Type::Unknown || t->kind == Type::Bool) return;
        dg_.error("K2003",
                  std::string(what) + " должно быть bool, а здесь '" +
                      type_to_text(t.get()) + "'",
                  e->span)
            .hint("условия в KINII — только bool: if (x > 0), if (flag)")
            .emit();
    }

    // L-5: присваивание захваченной локальной переменной внутри лямбды —
    // K2025. Захвачен снимок по значению: запись в копию снаружи невидима,
    // а в C++ это ещё и ошибка — честнее запретить на уровне языка.
    // Глобали (индекс скоупа 0) и свои параметры/локальные — можно.
    // L-12: символ живёт в файловом скоупе (глобальный let/const узла/файла)?
    bool symbol_is_global(const Symbol* s, const std::string& name) {
        if (!s) return false;
        size_t file_idx = seeded_ ? 1u : 0u;
        if (scopes_.size() <= file_idx) return false;
        auto it = scopes_[file_idx]->syms.find(name);
        return it != scopes_[file_idx]->syms.end() && &it->second == s;
    }

    // L-12: обращение из тела isolate/node к глобальной mutable переменной —
    // другая нить, данные без синхронизации = гонка. Предупреждение, не ошибка:
    // const и сами каналы безопасны по устройству.
    void check_race(const Symbol* s, const std::string& name, const Span& sp,
                    bool is_global) {
        if (!in_isolate_ || !is_global || !s || s->is_const) return;
        if (s->kind != Symbol::Var) return;
        if (s->type && s->type->kind == Type::Channel) return;
        dg_.warning("K2026",
                    "тело isolate/node обращается к глобальной переменной '" +
                        name + "' без синхронизации — возможна гонка данных",
                    sp)
            .hint("передавайте данные каналом channel<T>: send()/recv(); "
                  "или сделайте переменную const")
            .emit();
    }

    void check_lambda_capture(const std::string& name, const Span& sp) {
        if (lambda_boundary_ <= 0) return;
        int idx = -1;
        for (int i = (int)scopes_.size() - 1; i >= 0; --i)
            if (scopes_[i]->syms.count(name)) { idx = i; break; }
        if (idx > 0 && idx < lambda_boundary_) {
            dg_.error("K2025",
                      "нельзя присваивать захваченной переменной '" + name +
                          "' внутри лямбды: захват — снимок по значению",
                      sp)
                .hint("лямбда читает копию значения на момент создания; "
                      "изменяемое состояние — параметры или глобальная переменная")
                .emit();
        }
    }

    // Регистрация объявлений (T-7): одни хелперы работают и в фазе сбора
    // (collect_top), и в фазе тел (walk_stmt) — расхождения между фазами
    // по построению невозможны.

    Symbol register_struct(const Stmt* st) {
        TypePtr st_t = type_struct(st->name);
        for (const auto& f : st->fields)
            st_t->fields.push_back({f.name, resolve_type(f.type.get())});
        for (const auto& f : st->fields) { // L-12
            TypePtr ft = resolve_type(f.type.get());
            if (ft && ft->kind == Type::Channel) {
                dg_.error("K2003",
                          "поле '" + f.name + "' структуры '" + st->name +
                              "' не может быть каналом: структура копируется "
                              "целиком, а канал — нет",
                          f.span)
                    .hint("держите канал отдельной переменной и передавайте "
                          "параметром рядом со структурой")
                    .emit();
            }
        }
        structs_[st->name] = st_t;
        Symbol s;
        s.kind = Symbol::Struct;
        s.name = st->name;
        s.type = st_t;
        s.is_pub = st->is_pub;
        s.is_priv = st->is_priv;
        s.file = fid_;
        s.span = st->name_span.file != kNoFile ? st->name_span : st->span;
        declare(s);
        for (const auto& f : st->fields) {
            Symbol fs;
            fs.kind = Symbol::Field;
            fs.name = st->name + "." + f.name;
            fs.type = resolve_type(f.type.get());
            fs.file = fid_;
            fs.span = f.span;
            declare(fs);
        }
        return s;
    }

    Symbol register_enum(const Stmt* st) {
        Symbol s;
        s.kind = Symbol::Enum;
        s.name = st->name;
        s.type = type_enum(st->name);
        s.enum_items = st->enum_items;
        s.is_pub = st->is_pub;
        s.is_priv = st->is_priv;
        s.file = fid_;
        s.span = st->name_span.file != kNoFile ? st->name_span : st->span;
        declare(s);
        return s;
    }

    Symbol register_fn(const Stmt* st) {
        Symbol s;
        s.kind = Symbol::Fn;
        s.name = st->name;
        std::vector<TypePtr> params_t;
        for (const auto& pr : st->params)
            params_t.push_back(resolve_type(pr.type.get()));
        s.type = type_fn(params_t,
                         st->ret ? resolve_type(st->ret.get()) : type_void());
        s.is_pub = st->is_pub;
        s.is_priv = st->is_priv;
        s.file = fid_;
        s.span = st->name_span.file != kNoFile ? st->name_span : st->span;
        declare(s);
        return s;
    }

    Symbol register_node(const Stmt* st) {
        Symbol s;
        s.kind = Symbol::Struct;
        s.name = st->name;
        s.type = type_struct(st->name);
        s.is_node = (st->kind == Stmt::NodeDecl);
        s.is_isolate = (st->kind == Stmt::IsolateDecl);
        s.is_pub = st->is_pub;
        s.is_priv = st->is_priv;
        s.file = fid_;
        s.span = st->name_span.file != kNoFile ? st->name_span : st->span;
        declare(s);
        return s;
    }

    // Функции узла — функции проекта: поднимаем на верхний уровень
    // (кодогенерация делает то же самое — честная пара).
    void register_node_fns(const Stmt* st) {
        if (!st->block) return;
        for (const auto& inner : st->block->body) {
            if (!inner || inner->kind != Stmt::FnDecl) continue;
            register_fn(inner.get()); // дотянется и этот файл, и весь проект
        }
    }

    // T-7 фаза сбора: верхнеуровневые объявления файла — без тел.
    void collect_top(const Stmt* prog) {
        if (!prog || prog->kind != Stmt::Block) return;
        push_scope();
        for (const auto& stp : prog->body) {
            const Stmt* st = stp.get();
            if (!st) continue;
            switch (st->kind) {
                case Stmt::StructDecl: register_struct(st); break;
                case Stmt::EnumDecl: register_enum(st); break;
                case Stmt::FnDecl: register_fn(st); break;
                case Stmt::NodeDecl:
                case Stmt::IsolateDecl:
                    register_node(st);
                    register_node_fns(st);
                    break;
                case Stmt::Let:
                case Stmt::Const: {
                    // Имя и заявленный тип; выведенный подтянет фаза тел.
                    Symbol s;
                    s.kind = (st->kind == Stmt::Const) ? Symbol::Const : Symbol::Var;
                    s.name = st->name;
                    s.type = st->type ? resolve_type(st->type.get()) : type_unknown();
                    s.is_const = (st->kind == Stmt::Const);
                    s.file = fid_;
                    s.span = st->name_span.file != kNoFile ? st->name_span : st->span;
                    declare(s);
                    break;
                }
                default:
                    break; // AppEntry/Import: тела проверяются в фазе тел
            }
        }
        pop_scope();
    }

    void declare(const Symbol& s) {
        auto& syms = cur()->syms;
        auto it = syms.find(s.name);
        if (it != syms.end()) {
            auto b = dg_.error("K2001", "имя '" + s.name + "' уже объявлено", s.span);
            if (it->second.file == fid_ && it->second.span.begin.line)
                b.label(it->second.span, "первое объявление здесь");
            b.hint("переименуйте одно из объявлений");
            b.emit();
            return;
        }
        syms[s.name] = s;
        if (scopes_.size() == (seeded_ ? 2u : 1u)) out_.top_decls[s.name] = s; // видно другим файлам
    }

    void reference(const std::string& name, const Span& sp) {
        // L-5: лямбда не ссылается на переменную, которой инициализируется
        // (захват по значению: копия ещё не существует — честный запрет).
        if (lambda_boundary_ > 0 && !init_lambda_name_.empty() &&
            name == init_lambda_name_) {
            dg_.error("K2025",
                      "лямбда ссылается на переменную '" + name +
                          "', которой сама инициализируется: рекурсия через "
                          "переменную-лямбду пока не поддерживается",
                      sp)
                .hint("объявите обычную функцию fn — рекурсия ей доступна")
                .emit();
            return;
        }
        if (Symbol* ls = cur()->find(name)) {
            // L-5/L-12: захват канала в лямбду — снимок по значению копирует
            // канал, а он некопируем: честная K2003 (глобалы не захватываются).
            if (lambda_boundary_ > 0 && ls->type &&
                ls->type->kind == Type::Channel) {
                int cidx = -1;
                for (int i = (int)scopes_.size() - 1; i >= 0; --i)
                    if (scopes_[i]->syms.count(name)) { cidx = i; break; }
                if (cidx >= 0 && cidx < lambda_boundary_) {
                    dg_.error("K2003",
                              "канал '" + name +
                                  "' нельзя захватить в лямбду: захват — снимок по значению, а канал копировать нельзя",
                              sp)
                        .hint("передайте канал параметром лямбды или сделайте его глобальным")
                        .emit();
                }
            }
            check_race(ls, name, sp, symbol_is_global(ls, name)); // L-12
            return;
        }
        if (is_known_root(name)) return;

        // Поиск в других файлах проекта.
        Symbol* gsym = find_global(name);
        if (gsym) {
            if (gsym->is_priv) {
                // T-11.1: priv виден только своему файлу — импорт не помогает.
                std::string other;
                if (gsym->file < res_.files.size()) other = res_.files[gsym->file].path;
                auto b = dg_.error("K2022",
                                   "имя '" + name + "' объявлено в файле " + other +
                                       " как priv — оно видно только в том файле",
                                   sp);
                b.label(gsym->span, "'" + name + "' объявлен priv в другом файле");
                b.hint("уберите priv (сделайте объявление pub) или перенесите использование в тот же файл");
                b.emit();
                gsym->used = true;
                return;
            }
            if (is_imported(gsym->file) || res_.project_wide) {
                gsym->used = true; // пригодится оптимизатору
                check_race(gsym, name, sp, true); // L-12
                return;            // имя из другого файла проекта — корректно
            }
            std::string other;
            if (gsym->file < res_.files.size()) other = res_.files[gsym->file].path;
            auto b =
                dg_.error("K2011", "имя '" + name + "' объявлено в файле " + other +
                                       ", но этот файл не импортирован сюда", sp);
            b.label(gsym->span, "'" + name + "' объявлен в другом файле");
            b.hint("добавьте в начало файла: import \"" + other + "\";");
            b.fix("как должно выглядеть:", "import \"" + other + "\";");
            b.emit();
            return;
        }

        // Кандидаты: всё видимое из текущей области и объявления других файлов.
        std::vector<std::pair<std::string, const Symbol*>> visible;
        for (Scope* s = cur(); s; s = s->parent) {
            for (const auto& kv : s->syms) visible.push_back({kv.first, &kv.second});
            break; // кандидатов берём только из текущей области — иначе шум
        }
        for (const auto& kv : res_.global)
            if (kv.second.file != fid_) visible.push_back({kv.first, &kv.second});

        std::string best;
        const Symbol* best_sym = nullptr;
        size_t bd = SIZE_MAX;
        for (const auto& cand : visible) {
            size_t d = lev(name, cand.first);
            if (d < bd) {
                bd = d;
                best = cand.first;
                best_sym = cand.second;
            }
        }

        res_.unknown_symbols++;
        auto b = dg_.error("K2002", "неизвестное имя '" + name + "'", sp);
        if (bd <= 2 && !best.empty()) {
            b.suggest(best);
            if (best_sym && best_sym->span.begin.line)
                b.label(best_sym->span, "'" + best + "' объявлен здесь");
        } else if (visible.empty()) {
            b.hint("имя нигде не объявлено — создайте переменную: let " + name + " = 0;");
        } else {
            std::string r;
            for (size_t i = 0; i < visible.size() && i < 12; ++i) {
                if (i) r += ", ";
                r += visible[i].first;
            }
            if (visible.size() > 12) r += ", ...";
            b.hint("видимые имена в этой точке: " + r);
        }
        b.emit();
    }

    Symbol* find_global(const std::string& name) {
        for (auto& kv : res_.global)
            if (kv.first == name && kv.second.file != fid_) return &kv.second;
        return nullptr;
    }

    bool is_imported(FileId f) const {
        for (FileId id : out_.imported_ids)
            if (id == f) return true;
        return false;
    }

    // Проверка присваиваемости dst <- src по разрешённым типам (T-1).
    // role — необязательное уточнение («ключ», «значение») для сообщений
    // про словарь: помогает показать, какая именно часть пары не совпала.
    void check_assignable(const Type* dst, const Type* src, const Span& sp,
                          const std::string& role = "") {
        if (!dst || !src) return;
        if (types_assignable(*dst, *src)) return;
        const std::string d = type_to_text(dst);
        const std::string s = type_to_text(src);
        auto b = dg_.error("K2003",
                           role.empty()
                               ? "несоответствие типов: нельзя записать '" + s +
                                     "' в '" + d + "'"
                               : "несоответствие типов в словаре: " + role +
                                     " (" + d + "), а записывается '" + s + "'",
                           sp);
        if (role.empty())
            b.hint("'" + d + "' хранит совсем другое, чем даёт '" + s + "'");
        else
            b.hint("ожидался тип '" + d + "'");
        if (dst->kind == Type::Int && src->kind == Type::String)
            b.hint("строку нельзя записать в целое число — типы должны совпадать");
        b.emit();
    }

    // Присваивание по ВЫРАЖЕНИЮ: литерал списка может инициализировать
    // и list<...>, и честный массив T[N] (его длина — K1015 в парсере).
    // Тип литерала как List<T> против Array дал бы ложный K2003, поэтому
    // для литералов спускаемся рекурсивно к элементам.
    void check_expr_assignable(const Type* dst, const Expr* src_expr,
                               const Span& sp, const std::string& role = "") {
        if (!dst || !src_expr) return;
        if (src_expr->kind == Expr::ListLit &&
            (dst->kind == Type::Array || dst->kind == Type::List)) {
            for (const auto& k : src_expr->kids)
                check_expr_assignable(dst->elem.get(), k.get(), k->span);
            return;
        }
        check_assignable(dst, expr_type_of(src_expr).get(), sp, role);
    }


    // Тип выражения (разрешённый Type). Неизвестное -> Unknown:
    // types_assignable его пропускает — честная тишина лучше ложной ошибки.
    // Функция ЧИСТАЯ (без диагностик): ошибки вывода — гетерогенные
    // литералы, тернарник — эмитит walk_expr один раз в своём месте.
    TypePtr expr_type_of(const Expr* e) {
        if (!e) return type_unknown();
        switch (e->kind) {
            case Expr::Num: return type_int(32, "u32");
            case Expr::Str: return type_string();
            case Expr::Char: return type_char();
            case Expr::Bool: return type_bool();
            case Expr::Ident: {
                const Symbol* s = cur()->find(e->text);
                if (!s) s = find_global(e->text);
                return s ? sym_type_of(s) : type_unknown();
            }
            case Expr::Binary: {
                const std::string& op = e->text;
                if (op == "==" || op == "!=" || op == "<" || op == ">" || op == "<=" ||
                    op == ">=" || op == "&&" || op == "||")
                    return type_bool();
                TypePtr lt = e->kids.size() > 0 ? expr_type_of(e->kids[0].get()) : type_unknown();
                TypePtr rt = e->kids.size() > 1 ? expr_type_of(e->kids[1].get()) : type_unknown();
                if (op == "+" && (lt->kind == Type::String || rt->kind == Type::String))
                    return type_string();
                // L-2: арифметика над char — знаковое целое (код символа).
                if (lt->kind == Type::Char || rt->kind == Type::Char)
                    return type_int(32, "i32", true);
                if (lt->kind == Type::Int) return lt;
                if (rt->kind == Type::Int) return rt;
                return type_int(32, "u32");
            }
            case Expr::Unary: {
                if (e->text == "!") return type_bool();
                TypePtr ot = e->kids.empty() ? type_unknown() : expr_type_of(e->kids[0].get());
                return ot->kind == Type::Int ? ot : type_int(32, "u32");
            }
            case Expr::Ternary:
                return e->kids.size() > 1 ? expr_type_of(e->kids[1].get()) : type_unknown();
            case Expr::Call: {
                const Expr* callee = e->kids.empty() ? nullptr : e->kids[0].get();
                if (!callee) return type_unknown();
                if (callee->kind == Expr::Ident) {
                    const Symbol* s = cur()->find(callee->text);
                    if (!s) s = find_global(callee->text);
                    if (s && s->type && s->type->kind == Type::Fn && s->type->fn_ret)
                        return s->type->fn_ret;
                    if (callee->text == "print") return type_void();
                    if (callee->text == "channel" || callee->text == "chan") // L-12
                    return type_channel(type_unknown());
                if (callee->text == "len") return type_int(32, "u32");
                    if (callee->text == "to_int") return type_int(64, "i64", true); // S-3.3
                    if (callee->text == "to_string") return type_string();          // S-3.4
                    if (callee->text == "panic" || callee->text == "write")
                        return type_void();                                          // S-9.2/S-10.2
                    if ((callee->text == "min" || callee->text == "max" ||
                         callee->text == "abs" || callee->text == "pow_int") &&
                        e->kids.size() > 1)
                        return expr_type_of(e->kids[1].get()); // S-7: тип первого аргумента
                    return type_unknown();
                }
                // L-5: вызываемое значение с Fn-типом (fs[i], h.f) — его возврат.
                {
                    TypePtr ct = expr_type_of(callee);
                    if (ct->kind == Type::Fn && ct->fn_ret) return ct->fn_ret;
                }
                if (const SysSig* sig = find_sys_sig(dotted_path(callee)))
                    return sig->ret ? sig->ret : type_void();
                // S-3/S-4/S-5: возвраты методов строк/списков/словарей по типу базы.
                if (callee->kind == Expr::Member && !callee->kids.empty()) {
                    TypePtr bt = expr_type_of(callee->kids[0].get());
                    const std::string& m = callee->field;
                    if (bt->kind == Type::String) {
                        if (m == "contains" || m == "starts_with" || m == "ends_with")
                            return type_bool();
                        if (m == "trim" || m == "replace") return type_string();
                        if (m == "split") return type_list(type_string());
                        if (m == "len") return type_int(32, "u32");
                    } else if (bt->kind == Type::List) {
                        if (m == "pop") return bt->elem ? bt->elem : type_unknown();
                        if (m == "contains") return type_bool();
                        if (m == "join") return type_string();
                        if (m == "len") return type_int(32, "u32");
                        if (m == "push" || m == "clear" || m == "sort") return type_void();
                    } else if (bt->kind == Type::Map) {
                        if (m == "get_or") return bt->val ? bt->val : type_unknown();
                        if (m == "contains") return type_bool();
                        if (m == "keys") return type_list(bt->elem ? bt->elem : type_unknown());
                        if (m == "values") return type_list(bt->val ? bt->val : type_unknown());
                        if (m == "size") return type_int(64, "u64");
                    } else if (bt->kind == Type::Channel) { // L-12
                        if (m == "recv" || m == "try_recv")
                            return bt->elem ? bt->elem : type_unknown();
                        if (m == "send" || m == "close") return type_void();
                        if (m == "size" || m == "len") return type_int(32, "u32");
                    }
                }
                return type_unknown();
            }
            case Expr::Lambda: {
                std::vector<TypePtr> params;
                for (const auto& pr : e->params)
                    params.push_back(resolve_type(pr.type.get()));
                return type_fn(params, e->ret_type
                                           ? resolve_type(e->ret_type.get())
                                           : type_void());
            }
            case Expr::Index: {
                if (e->kids.empty()) return type_unknown();
                TypePtr bt = expr_type_of(e->kids[0].get());
                if (bt->kind == Type::String) return type_char(); // L-2: s[i] — символ
                if ((bt->kind == Type::List || bt->kind == Type::Array) && bt->elem)
                    return bt->elem;
                if (bt->kind == Type::Map && bt->val) return bt->val;
                return type_unknown();
            }
            case Expr::Member: {
                if (e->kids.empty()) return type_unknown();
                TypePtr ot = expr_type_of(e->kids[0].get());
                if (ot->kind == Type::MapEntry) {
                    if (e->field == "key") return ot->elem ? ot->elem : type_unknown();
                    if (e->field == "value") return ot->val ? ot->val : type_unknown();
                    return type_unknown();
                }
                if (ot->kind == Type::Enum) return ot;
                if (ot->kind == Type::Struct) {
                    TypePtr st = find_struct_type(ot->name);
                    if (st) {
                        TypePtr ft = struct_field_type(*st, e->field);
                        if (ft) return ft;
                    }
                }
                return type_unknown();
            }
            case Expr::ListLit: {
                // T-2.2: тип элемента — по первому известному элементу
                // (однородность проверяет walk_expr).
                for (const auto& k : e->kids) {
                    TypePtr t = expr_type_of(k.get());
                    if (t->kind != Type::Unknown) return type_list(t);
                }
                return type_list(type_unknown());
            }
            case Expr::MapLit: {
                // T-2.3: K/V выводятся по первому известному ключу/значению.
                TypePtr kt = type_unknown(), vt = type_unknown();
                for (size_t i = 0; i + 1 < e->kids.size(); i += 2) {
                    if (kt->kind == Type::Unknown) kt = expr_type_of(e->kids[i].get());
                    if (vt->kind == Type::Unknown) vt = expr_type_of(e->kids[i + 1].get());
                }
                return type_map(kt, vt);
            }
            case Expr::StructLit:
                return type_struct(e->field);
            case Expr::Comprehension: {
                if (e->kids.size() > 1) {
                    TypePtr st = expr_type_of(e->kids[1].get());
                    if ((st->kind == Type::List || st->kind == Type::Array) && st->elem)
                        return type_list(st->elem);
                    if (st->kind == Type::Map)
                        return type_list(type_map_entry(st->elem, st->val));
                }
                return type_list(type_unknown());
            }
        }
        return type_unknown();
    }


    void walk_stmt(const Stmt* st) {
        if (!st) return;

        switch (st->kind) {
            case Stmt::Import:
                out_.imports.push_back(st->name);
                break;

            case Stmt::Let:
            case Stmt::Const: {
                Symbol s;
                s.kind = (st->kind == Stmt::Const) ? Symbol::Const : Symbol::Var;
                s.name = st->name;
                const TypePtr declared =
                    st->type ? resolve_type(st->type.get()) : nullptr;
                s.type = declared ? declared : type_unknown();
                s.is_const = (st->kind == Stmt::Const);
                s.file = fid_;
                s.span = st->name_span.file != kNoFile ? st->name_span : st->span;
                declare(s);
                if (declared && declared->kind == Type::Channel &&
                    st->kind == Stmt::Const) {
                    dg_.error("K2003",
                              "const-канал запрещён: send() меняет внутреннее "
                              "состояние канала",
                              s.span)
                        .hint("объявите канал через let")
                        .emit();
                }

                if (st->init) {
                    std::string saved_init_name = init_lambda_name_;
                    init_lambda_name_ = st->name;
                    bool saved_chan = chan_init_;
                    chan_init_ = st->init->kind == Expr::Call &&
                                 !st->init->kids.empty() &&
                                 st->init->kids[0]->kind == Expr::Ident &&
                                 (st->init->kids[0]->text == "channel" ||
                                  st->init->kids[0]->text == "chan");
                    walk_expr(st->init.get());
                    chan_init_ = saved_chan;
                    init_lambda_name_ = saved_init_name;
                    const TypePtr init_t = expr_type_of(st->init.get());
                    { // L-12: channel() требует явного channel<T> и является
                      // единственным легальным инициализатором канала.
                        bool is_chan_call =
                            st->init->kind == Expr::Call &&
                            !st->init->kids.empty() &&
                            st->init->kids[0]->kind == Expr::Ident &&
                            (st->init->kids[0]->text == "channel" ||
                             st->init->kids[0]->text == "chan");
                        if (is_chan_call &&
                            !(declared && declared->kind == Type::Channel)) {
                            dg_.error("K2003",
                                      "тип канала нужно указать явно",
                                      st->init->span)
                                .hint("пишите: let ch: channel<T> = channel();")
                                .emit();
                        } else if (!is_chan_call && init_t &&
                                   init_t->kind == Type::Channel) {
                            dg_.error("K2003",
                                      "канал нельзя копировать присваиванием: "
                                      "каналы не копируются",
                                      st->init->span)
                                .hint("передайте канал параметром функции")
                                .emit();
                        } else if (declared &&
                                   declared->kind == Type::Channel &&
                                   !is_chan_call) {
                            dg_.error("K2003",
                                      "канал создаётся только через channel() "
                                      "(каналы не копируются)",
                                      st->init->span)
                                .hint("пишите: let ch: channel<T> = channel();")
                                .emit();
                        }
                    }

                    if (!declared) {
                        // Без аннотации тип выводим из инициализатора (T-2.1;
                        // для словаря — T-2.3 вместо обязательного K1014).
                        // Дозаписываем в хранимый символ и top_decls, только
                        // если это именно наше объявление (не дубль K2001).
                        auto same_decl = [&](const Symbol& sym) {
                            return sym.span.begin.line == s.span.begin.line &&
                                   sym.span.begin.col == s.span.begin.col;
                        };
                        if (Symbol* stored = cur()->find(s.name)) {
                            if (same_decl(*stored) &&
                                (!stored->type ||
                                 stored->type->kind == Type::Unknown))
                                stored->type = init_t;
                        }
                        auto tit = out_.top_decls.find(s.name);
                        if (tit != out_.top_decls.end() && same_decl(tit->second))
                            tit->second.type = init_t;
                        // Write-back типа карты/списка в объявление: иначе
                        // кодогенератор не регистрирует inferred-карту в
                        // map_vars_, и валидное m.size умирает в g++.
                        if (init_t && (init_t->kind == Type::Map ||
                                       init_t->kind == Type::List)) {
                            // st — constStmt*: дерево в анализе принадлежит
                            // sema, write-back — её же результат.
                            if (TypeP te = type_expr_of(init_t))
                                const_cast<Stmt*>(st)->type = std::move(te);
                        }
                    } else {
                        auto lit_value = [](const std::string& txt,
                                            unsigned long long& v) -> bool {
                            try {
                                v = std::stoull(txt, nullptr, 0);
                                return true;
                            } catch (const std::exception&) {
                                return false; // сам u64 не вместил
                            }
                        };
                        // Честная проверка B-08 (K2005): литерал обязан
                        // помещаться в объявленный целочисленный тип.
                        if (declared->kind == Type::Int &&
                            st->init->kind == Expr::Num) {
                            // L-1: у знакового типа потолок 2^(bits-1)-1.
                            const unsigned long long mx =
                                declared->is_signed
                                    ? (declared->int_bits >= 64
                                           ? 9223372036854775807ULL
                                           : ((1ULL << (declared->int_bits - 1)) - 1ULL))
                                    : (declared->int_bits >= 64
                                           ? ~0ULL
                                           : ((1ULL << declared->int_bits) - 1ULL));
                            unsigned long long v = 0;
                            if (!lit_value(st->init->text, v) || v > mx) {
                                dg_.error("K2005",
                                          "литерал " + st->init->text +
                                              " не помещается в " +
                                              type_to_text(declared.get()) +
                                              " (честный предел " +
                                              std::to_string(mx) + ")",
                                          st->init->span)
                                    .hint("молчаливое усечение честно запрещено — возьмите более широкий тип")
                                    .emit();
                            }
                        }
                        // T-8.2/L-1: отрицательный литерал в unsigned запрещён;
                        // в знаковый — только в честном пределе -(2^(bits-1)).
                        if (declared->kind == Type::Int &&
                            st->init->kind == Expr::Unary &&
                            st->init->text == "-" && !st->init->kids.empty() &&
                            st->init->kids[0]->kind == Expr::Num) {
                            unsigned long long v = 0;
                            if (lit_value(st->init->kids[0]->text, v) && v != 0) {
                                if (!declared->is_signed) {
                                    dg_.error("K2005",
                                              "отрицательный литерал -" +
                                                  st->init->kids[0]->text +
                                                  " нельзя записать в unsigned " +
                                                  type_to_text(declared.get()),
                                              st->init->span)
                                        .hint("отрицательное значение не помещается в беззнаковый тип")
                                        .emit();
                                } else {
                                    const unsigned long long lim =
                                        declared->int_bits >= 64
                                            ? (1ULL << 63)
                                            : (1ULL << (declared->int_bits - 1));
                                    if (v > lim) {
                                        dg_.error("K2005",
                                                  "литерал -" +
                                                      st->init->kids[0]->text +
                                                      " не помещается в " +
                                                      type_to_text(declared.get()) +
                                                      " (честный минимум -" +
                                                      std::to_string(lim) + ")",
                                                  st->init->span)
                                            .hint("возьмите более широкий знаковый тип")
                                            .emit();
                                    }
                                }
                            }
                        }
                        if (declared->kind == Type::Map &&
                            st->init->kind == Expr::MapLit) {
                            // Словарю с типом проверяем каждую пару честно:
                            // ключ -> K, значение -> V (K2003 с ролью).
                            const Expr* lit = st->init.get();
                            for (size_t i = 0; i + 1 < lit->kids.size(); i += 2) {
                                check_assignable(declared->elem.get(),
                                                 expr_type_of(lit->kids[i].get()).get(),
                                                 lit->kids[i]->span, "ключ");
                                check_assignable(declared->val.get(),
                                                 expr_type_of(lit->kids[i + 1].get()).get(),
                                                 lit->kids[i + 1]->span, "значение");
                            }
                        } else if (declared->kind == Type::Map &&
                                   st->init->kind == Expr::ListLit &&
                                   st->init->kids.empty()) {
                            // Пустой [] с объявленным типом словаря — пустой
                            // словарь (раньше: путанный K2003 list<неизвестно>).
                        } else {
                            check_expr_assignable(declared.get(), st->init.get(),
                                                  st->init->span);
                        }
                    }
                }
                break;
            }
            case Stmt::FnDecl: {
                // G-9: вложенные функции запрещены (решение — SPEC §4).
                // Тело проверяем как обычно, чтобы вызовы не сыпали следом
                // K2002, — но честная K2024 на объявлении обязательна.
                // (Прямые функции node сюда не попадают: node не увеличивает
                // fn_nest_, это его законное место объявления.)
                if (fn_nest_ > 0) {
                    dg_.error("K2024",
                              "вложенная функция '" + st->name +
                                  "' не поддержана: функции объявляются только "
                                  "на верхнем уровне или внутри node",
                              st->span)
                        .hint("вынесите '" + st->name + "' на верхний уровень файла")
                        .emit();
                }
                Symbol s = register_fn(st);
                const TypePtr ret_t = s.type->fn_ret;
                if (ret_t && ret_t->kind == Type::Channel) {
                    dg_.error("K2003",
                              "функция '" + st->name +
                                  "' не может возвращать канал по значению: "
                                  "канал нельзя копировать",
                              s.span)
                        .hint("передавайте канал параметром: fn f(ch: channel<T>)")
                        .emit();
                }

                push_scope();
                for (const auto& pr : st->params) {
                    Symbol ps;
                    ps.kind = Symbol::Param;
                    ps.name = pr.name;
                    ps.type = resolve_type(pr.type.get());
                    // L-12: контейнер с каналом параметром не бывает —
                    // параметры-контейнеры передаются по значению (копия).
                    if (ps.type && ps.type->kind != Type::Channel &&
                        contains_channel_deep(ps.type.get())) {
                        dg_.error("K2003",
                                  "параметр '" + pr.name + "' типа '" +
                                      type_to_text(ps.type.get()) +
                                      "': контейнер с каналом передаётся по значению и копируется, а канал копировать нельзя",
                                  pr.span)
                            .hint("каналы передаются параметрами напрямую, не в контейнерах")
                            .emit();
                    }
                    ps.file = fid_;
                    ps.span = pr.span;
                    declare(ps);
                }
                FnCtx saved_ctx = fn_ctx_;
                bool saved_in_fn = in_fn_;
                fn_ctx_.name = st->name;
                fn_ctx_.ret = ret_t;
                fn_ctx_.decl_span = s.span;
                fn_ctx_.has_value_return = false;
                in_fn_ = true;
                int saved_loops = loops_;
                loops_ = 0; // у функции свои циклы — break не перепрыгивает границы
                fn_nest_++;
                if (st->block) walk_stmt(st->block.get());
                fn_nest_--;
                // T-4.1: не-void функция обязана возвращать на всех путях
                // (грубо: хотя бы return в хвосте или обеих ветках if).
                if (st->ret && st->block &&
                    !stmt_guarantees_return(st->block.get())) {
                    dg_.error("K2015",
                              "функция '" + st->name +
                                  "' объявлена с возвратом '" +
                                  type_to_text(ret_t.get()) +
                                  "', но не все пути возвращают значение",
                              s.span)
                        .hint("добавьте return в конец тела или ветку else с return")
                        .emit();
                }
                loops_ = saved_loops;
                fn_ctx_ = saved_ctx;
                in_fn_ = saved_in_fn;
                pop_scope();
                break;
            }
            case Stmt::StructDecl: {
                register_struct(st);
                break;
            }
            case Stmt::EnumDecl: {
                register_enum(st);
                break;
            }
            case Stmt::NodeDecl:
            case Stmt::IsolateDecl: {
                Symbol s = register_node(st);
                FnCtx saved_ctx = fn_ctx_;
                bool saved_in_fn = in_fn_;
                fn_ctx_.name = st->name;
                fn_ctx_.ret = type_void();
                fn_ctx_.decl_span = s.span;
                fn_ctx_.has_value_return = false;
                in_fn_ = true;
                bool saved_iso = in_isolate_;
                in_isolate_ = true; // L-12: тело узла — отдельный поток
                push_scope();
                if (st->block) walk_stmt(st->block.get());
                pop_scope();
                in_isolate_ = saved_iso;
                fn_ctx_ = saved_ctx;
                in_fn_ = saved_in_fn;
                // Функции узла — функции проекта: поднимаем их на верхний уровень
                // (кодогенерация делает то же самое — честная пара).
                register_node_fns(st);
                break;
            }
            case Stmt::AppEntry: {
                FnCtx saved_ctx = fn_ctx_;
                bool saved_in_fn = in_fn_;
                fn_ctx_.name = "app_entry";
                fn_ctx_.ret = type_void();
                fn_ctx_.decl_span = st->span;
                fn_ctx_.has_value_return = false;
                in_fn_ = true;
                push_scope();
                fn_nest_++;
                bool saved_iso2 = in_isolate_;
                in_isolate_ = false; // L-12: app_entry — главный поток
                if (st->block) walk_stmt(st->block.get());
                in_isolate_ = saved_iso2;
                fn_nest_--;
                pop_scope();
                fn_ctx_ = saved_ctx;
                in_fn_ = saved_in_fn;
                break;
            }
            case Stmt::Block: {
                push_scope();
                for (const auto& b : st->body) walk_stmt(b.get());
                pop_scope();
                break;
            }

            case Stmt::If: {
                if (!st->kids.empty()) {
                    walk_expr(st->kids[0].get());
                    check_bool_condition(st->kids[0].get(), "условие if");
                }
                push_scope();
                for (const auto& b : st->body) walk_stmt(b.get());
                pop_scope();
                push_scope();
                for (const auto& b : st->else_body) walk_stmt(b.get());
                pop_scope();
                break;
            }

            case Stmt::While: {
                if (!st->kids.empty()) {
                    walk_expr(st->kids[0].get());
                    check_bool_condition(st->kids[0].get(), "условие while");
                }
                push_scope();
                loops_++;
                for (const auto& b : st->body) walk_stmt(b.get());
                loops_--;
                pop_scope();
                break;
            }

            case Stmt::Loop: {
                push_scope();
                loops_++;
                for (const auto& b : st->body) walk_stmt(b.get());
                loops_--;
                pop_scope();
                break;
            }

            case Stmt::ForIn: {
                for (const auto& k : st->kids) walk_expr(k.get());
                if (st->is_range) {
                    // L-6: обе границы — целые; переменная цикла — i64.
                    for (const auto& k : st->kids) {
                        TypePtr bt = expr_type_of(k.get());
                        if (bt->kind != Type::Unknown && bt->kind != Type::Int) {
                            dg_.error("K2003",
                                      "границы диапазона должны быть целыми числами",
                                      k->span)
                                .hint("for i in 0..10 — границы вида lo..hi")
                                .emit();
                        }
                    }
                }
                push_scope();
                // Тип переменной перебора — из типа источника (T-1):
                // список/массив -> элемент; словарь -> запись (.key/.value);
                // строка -> string. Раньше стояли псевдостроки
                // «<элемент списка>», ломавшие проверки типов внутри цикла.
                TypePtr elem_t = type_unknown();
                if (st->is_range) {
                    elem_t = type_int(64, "i64", true);
                } else if (!st->kids.empty()) {
                    TypePtr src_t = expr_type_of(st->kids[0].get());
                    if ((src_t->kind == Type::List || src_t->kind == Type::Array) &&
                        src_t->elem)
                        elem_t = src_t->elem;
                    else if (src_t->kind == Type::Map)
                        elem_t = type_map_entry(src_t->elem, src_t->val);
                    else if (src_t->kind == Type::String)
                        elem_t = type_string();
                }
                Symbol v;
                v.kind = Symbol::Var;
                v.name = st->name;
                v.type = elem_t;
                v.file = fid_;
                v.span = st->span;
                declare(v);
                loops_++;
                for (const auto& b : st->body) walk_stmt(b.get());
                loops_--;
                pop_scope();
                break;
            }
            case Stmt::Decide: {
                if (!st->kids.empty()) walk_expr(st->kids[0].get());
                if (st->cases.empty()) {
                    dg_.warning("K2016", "'decide' без веток — он ничего не решает", st->span)
                        .hint("добавьте ветку: weight(значение) => { ... } или else => { ... }")
                        .emit();
                }
                bool has_else = false;
                for (const auto& c : st->cases) {
                    if (!c.value) has_else = true;
                    walk_expr(c.value.get());
                    push_scope();
                    for (const auto& b : c.body) walk_stmt(b.get());
                    pop_scope();
                }
                if (!has_else && !st->cases.empty())
                    dg_.warning(
                        "K2017",
                        "в 'decide' нет ветки 'else' — если ни один weight не совпал, "
                        "выполнение молча перейдёт дальше",
                        st->span)
                        .hint("добавьте: else => { ... } — или оставьте, если «промах» это норма")
                        .emit();
                break;
            }

            case Stmt::Return: {
                if (!st->kids.empty()) walk_expr(st->kids[0].get());
                // Проверки возврата (T-3.3/T-4.2/T-4.3) по контексту функции.
                if (in_fn_ && fn_ctx_.ret) {
                    if (st->kids.empty()) {
                        if (fn_ctx_.ret->kind != Type::Void &&
                            fn_ctx_.ret->kind != Type::Unknown) {
                            dg_.error("K2019",
                                      "return без значения в функции '" +
                                          fn_ctx_.name +
                                          "', которая объявлена с возвратом '" +
                                          type_to_text(fn_ctx_.ret.get()) + "'",
                                      st->span)
                                .hint("верните значение: return <значение>;")
                                .emit();
                        }
                    } else {
                        fn_ctx_.has_value_return = true;
                        if (fn_ctx_.ret->kind == Type::Void) {
                            dg_.error("K2018",
                                      "return со значением в функции '" +
                                          fn_ctx_.name +
                                          "' без объявленного возврата",
                                      st->kids[0]->span)
                                .hint("уберите значение или объявите возврат: fn " +
                                      fn_ctx_.name + "(...) -> <тип>")
                                .emit();
                        } else {
                            check_expr_assignable(fn_ctx_.ret.get(),
                                                  st->kids[0].get(),
                                                  st->kids[0]->span);
                        }
                    }
                }
                break;
            }
            case Stmt::Break:
            case Stmt::Continue:
                // честность: break/continue выходят из ближайшего цикла.
                // decide — ветвление, а не цикл; break внутри него уходит в цикл.
                if (loops_ == 0) {
                    dg_.error(st->kind == Stmt::Break ? "K2013" : "K2014",
                              std::string(st->kind == Stmt::Break ? "break" : "continue") +
                                  " не в цикле — он имеет смысл только внутри "
                                  "while/loop/for",
                              st->span)
                        .hint(st->kind == Stmt::Break
                                  ? "выйти из decide нельзя — он просто выбирает ветку"
                                  : "continue тоже работает только в цикле")
                        .emit();
                }
                break;

            case Stmt::ExprStmt:
                if (!st->kids.empty()) walk_expr(st->kids[0].get());
                break;

            default:
                break;
        }
    }

    void walk_expr(const Expr* e) {
        if (!e) return;
        switch (e->kind) {
            case Expr::Ident:
                reference(e->text, e->span);
                break;

            case Expr::Assign: {
                // L-4: /= и %= на литеральный ноль — та же K2021, что у бинарных.
                if ((e->text == "/=" || e->text == "%=") && e->kids.size() > 1) {
                    const Expr* r0 = e->kids[1].get();
                    if (r0->kind == Expr::Unary && r0->text == "-" && !r0->kids.empty())
                        r0 = r0->kids[0].get();
                    if (r0->kind == Expr::Num) {
                        try {
                            if (std::stoull(r0->text, nullptr, 0) == 0)
                                dg_.error("K2021",
                                          "деление на ноль литерала: так нельзя ещё до запуска",
                                          e->kids[1]->span)
                                    .hint("знаменатель обязан быть ненулевым в рантайме")
                                    .emit();
                        } catch (const std::exception&) {}
                    }
                }
                // Цель присваивания: переменная — имя; поле/элемент — обычный проход,
                // который проверит существование поля.
                const Expr* dst = e->kids[0].get();
                if (dst->kind == Expr::Ident) {
                    // Честная проверка B-06: константа не меняется. is_const
                    // задан при объявлении (Stmt::Const) и раньше никогда
                    // не читался — теперь честная K2004.
                    const Symbol* sym = cur()->find(dst->text);
                    if (!sym) sym = find_global(dst->text);
                    if (sym) check_lambda_capture(dst->text, dst->span);
                    if (sym) // L-12
                        check_race(sym, dst->text, dst->span,
                                   symbol_is_global(sym, dst->text) ||
                                       sym == find_global(dst->text));
                    if (sym && sym->type &&
                        sym->type->kind == Type::Channel) {
                        dg_.error("K2003",
                                  "канал '" + dst->text +
                                      "' нельзя присваивать как значение: "
                                      "каналы не копируются",
                                  dst->span)
                            .hint("передайте канал параметром функции или "
                                  "создайте свой channel()")
                            .emit();
                    }
                    if (sym && sym->is_const) {
                        auto b = dg_.error(
                            "K2004",
                            "нельзя писать в константу '" + dst->text + "'",
                            dst->span);
                        if (sym->span.begin.line)
                            b.label(sym->span, "объявлена константой здесь");
                        b.hint("константа не изменяется: объявите let");
                        b.emit();
                    } else if (sym) {
                        // T-1: присваивание по разрешённым типам (раньше
                        // несоответствие молча текло в g++). Пустой [] в
                        // map-переменную — пустой словарь, а не список.
                        const TypePtr sym_t = sym->type;
                        const bool empty_map =
                            sym_t && sym_t->kind == Type::Map &&
                            e->kids[1]->kind == Expr::ListLit &&
                            e->kids[1]->kids.empty();
                        if (!empty_map)
                            check_expr_assignable(sym->type.get(),
                                                  e->kids[1].get(),
                                                  e->kids[1]->span);
                    } else if (!is_known_root(dst->text)) {
                        reference(dst->text, dst->span);
                    }
                } else if (dst->kind == Expr::Index && dst->kids[0]->kind == Expr::Ident) {
                    // m[ключ] = значение: ключ должен подходить под K,
                    // записываемое — под V. Информацию о K/V несёт тип символа.
                    const Symbol* base = cur()->find(dst->kids[0]->text);
                    if (!base) base = find_global(dst->kids[0]->text);
                    if (base) check_lambda_capture(dst->kids[0]->text, dst->kids[0]->span);
                    if (base && base->is_const) {
                        // Честная K2004 и для индексной записи в константу (T-10.2).
                        auto b = dg_.error(
                            "K2004",
                            "нельзя писать в константу '" + dst->kids[0]->text + "'",
                            dst->kids[0]->span);
                        if (base->span.begin.line)
                            b.label(base->span, "объявлена константой здесь");
                        b.hint("константа не изменяется: объявите let");
                        b.emit();
                    } else if (base && base->type &&
                               base->type->kind == Type::Map) {
                        if (base->type->val &&
                            base->type->val->kind == Type::Channel &&
                            expr_type_of(e->kids[1].get())->kind ==
                                Type::Channel) {
                            dg_.error("K2003",
                                      "канал нельзя записать в словарь: значения словаря копируются, а каналы — нет",
                                      e->kids[1]->span)
                                .hint("каналы живут в переменных и передаются параметрами функций")
                                .emit();
                        }
                        check_assignable(base->type->elem.get(),
                                         expr_type_of(dst->kids[1].get()).get(),
                                         dst->kids[1]->span, "ключ");
                        check_assignable(base->type->val.get(),
                                         expr_type_of(e->kids[1].get()).get(),
                                         e->kids[1]->span, "значение");
                    }
                    reference(dst->kids[0]->text, dst->kids[0]->span);
                    walk_expr(dst->kids[1].get());
                } else {
                    // T-10.3: запись в поле const-структуры — та же K2004.
                    if (dst->kind == Expr::Member && !dst->kids.empty() &&
                        dst->kids[0]->kind == Expr::Ident) {
                        const Symbol* base = cur()->find(dst->kids[0]->text);
                        if (!base) base = find_global(dst->kids[0]->text);
                        if (base) check_lambda_capture(dst->kids[0]->text, dst->kids[0]->span);
                        if (base && base->is_const) {
                            auto b = dg_.error(
                                "K2004",
                                "нельзя писать в константу '" + dst->kids[0]->text + "'",
                                dst->kids[0]->span);
                            if (base->span.begin.line)
                                b.label(base->span, "объявлена константой здесь");
                            b.hint("константа не изменяется: объявите let");
                            b.emit();
                        }
                    }
                    walk_expr(dst); // Member: проверка поля; Index: проверка базы
                    // L-12: запись канала в элемент списка копирует — нельзя.
                    if (expr_type_of(dst)->kind == Type::Channel &&
                        expr_type_of(e->kids[1].get())->kind ==
                            Type::Channel) {
                        dg_.error("K2003",
                                  "канал нельзя записать в элемент списка: элементы копируются, а каналы — нет",
                                  e->kids[1]->span)
                            .hint("каналы живут в переменных и передаются параметрами функций")
                            .emit();
                    } else
                    // Тип поля/элемента против записываемого (T-1).
                    check_expr_assignable(expr_type_of(dst).get(),
                                          e->kids[1].get(),
                                          e->kids[1]->span);
                }
                walk_expr(e->kids[1].get());
                // S-5.2: m[k] = v — вставка (нет panic), составные ops читают — panic остаётся.
                if ((e->text.empty() || e->text == "=") && dst->kind == Expr::Index)
                    const_cast<Expr*>(dst)->map_read_checked = false;
                break;
            }
            case Expr::Lambda: {
                // L-5: своя область параметров, свой контекст возврата.
                // fn_nest_ не трогаем: лямбда — не FnDecl (K2024 не про неё),
                // а вот return внутри принадлежит лямбде, не внешней fn.
                push_scope();
                for (const auto& pr : e->params) {
                    Symbol ps;
                    ps.kind = Symbol::Param;
                    ps.name = pr.name;
                    ps.type = resolve_type(pr.type.get());
                    ps.file = fid_;
                    ps.span = pr.span;
                    declare(ps);
                }
                FnCtx saved_ctx = fn_ctx_;
                bool saved_in_fn = in_fn_;
                fn_ctx_.name = "<лямбда>";
                fn_ctx_.ret = e->ret_type ? resolve_type(e->ret_type.get())
                                          : type_void();
                if (fn_ctx_.ret && fn_ctx_.ret->kind == Type::Channel) {
                    dg_.error("K2003",
                              "лямбда не может возвращать канал по значению",
                              e->span)
                                .hint("передавайте канал параметром лямбды")
                        .emit();
                }
                fn_ctx_.decl_span = e->span;
                fn_ctx_.has_value_return = false;
                in_fn_ = true;
                int saved_loops = loops_;
                loops_ = 0;
                int saved_boundary = lambda_boundary_;
                lambda_boundary_ = (int)scopes_.size() - 1;
                for (const auto& bs : e->body) walk_stmt(bs.get());
                // T-4.1 для лямбды с объявленным возвратом — та же K2015.
                if (e->ret_type && !list_guarantees_return(e->body)) {
                    dg_.error("K2015",
                              "лямбда объявлена с возвратом '" +
                                  type_to_text(fn_ctx_.ret.get()) +
                                  "', но не все пути возвращают значение",
                              e->span)
                        .hint("добавьте return в конец тела или ветку else с return")
                        .emit();
                }
                lambda_boundary_ = saved_boundary;
                loops_ = saved_loops;
                fn_ctx_ = saved_ctx;
                in_fn_ = saved_in_fn;
                pop_scope();
                break;
            }
            case Expr::Call: {
                // Member в позиции callee — вызов метода, а не свойство:
                // Member-обход не должен дублировать ошибку Call-обхода.
                if (!e->kids.empty() && e->kids[0]->kind == Expr::Member)
                    const_cast<Expr*>(e->kids[0].get())->member_as_callee =
                        true;
                walk_expr(e->kids[0].get());
                const Expr* callee = e->kids[0].get();
                // print/write/to_string: бэкенд печатает только скаляры и
                // строки (text_of) — списки/словари/структуры/каналы/enum/fn
                // раньше умирали в g++. Честная K3001 здесь, в sema.
                {
                    bool text_fn = false;
                    if (callee->kind == Expr::Ident &&
                        (callee->text == "print" || callee->text == "write" ||
                         callee->text == "to_string"))
                        text_fn = true;
                    else if (callee->kind == Expr::Member &&
                             dotted_path(callee) == "console.print")
                        text_fn = true;
                    if (text_fn) {
                        auto printable = [](Type::Kind k) {
                            return k == Type::Int || k == Type::Bool ||
                                   k == Type::Char || k == Type::String ||
                                   k == Type::Unknown || k == Type::Void;
                        };
                        for (size_t i = 1; i < e->kids.size(); ++i) {
                            TypePtr at = expr_type_of(e->kids[i].get());
                            if (at && !printable(at->kind)) {
                                dg_.error("K3001",
                                          "значение типа '" +
                                              type_to_text(at.get()) +
                                              "' нельзя напечатать: бэкенд печатает только числа, строки, bool и char",
                                          e->kids[i]->span)
                                    .hint("распечатайте элементы по одному: for по списку, .keys()/.values() у словаря")
                                    .emit();
                            }
                        }
                    }
                }
                if (callee->kind == Expr::Ident) {
                    const Symbol* s = cur()->find(callee->text);
                    if (!s) s = find_global(callee->text);
                    // L-5: переменная с Fn-типом (лямбда) вызывается по типу,
                    // а не по имени: builtin-имена (print/len/...) затеняются.
                    bool var_call = false;
                    if (s && s->kind != Symbol::Fn && s->type &&
                        s->type->kind == Type::Fn &&
                        (s->file == fid_ || is_imported(s->file) ||
                         res_.project_wide)) {
                        var_call = true;
                        const_cast<Expr*>(e)->callee_is_var = true;
                        const size_t nargs = e->kids.size() - 1;
                        const auto& params = s->type->fn_params;
                        if (nargs != params.size()) {
                            auto b = dg_.error(
                                "K2006",
                                "лямбда в переменной '" + callee->text +
                                    "' принимает " +
                                    std::to_string(params.size()) +
                                    " аргумент(ов), передано " +
                                    std::to_string(nargs),
                                e->span);
                            if (s->span.begin.line) b.label(s->span, "объявлена здесь");
                            b.hint("сверьтесь со списком параметров лямбды в её объявлении");
                            b.emit();
                        } else {
                            for (size_t i = 0; i < nargs; ++i)
                                check_expr_assignable(params[i].get(),
                                                      e->kids[i + 1].get(),
                                                      e->kids[i + 1]->span);
                        }
                    }
                    if (!var_call && s && s->kind == Symbol::Fn && s->type &&
                        s->type->kind == Type::Fn &&
                        (s->file == fid_ || is_imported(s->file) || res_.project_wide)) {
                        const size_t nargs = e->kids.size() - 1;
                        const auto& params = s->type->fn_params;
                        if (nargs != params.size()) {
                            // T-3.1 (K2006): число аргументов против сигнатуры.
                            auto b = dg_.error(
                                "K2006",
                                "функция '" + callee->text + "' принимает " +
                                    std::to_string(params.size()) +
                                    " аргумент(ов), передано " +
                                    std::to_string(nargs),
                                e->span);
                            b.label(s->span, "объявлена здесь");
                            b.hint("сверьтесь со списком параметров в объявлении");
                            b.emit();
                        } else {
                            // T-3.2: типы аргументов против сигнатуры (K2003,
                            // а не утечка в g++).
                            for (size_t i = 0; i < nargs; ++i)
                                check_expr_assignable(params[i].get(),
                                                      e->kids[i + 1].get(),
                                                      e->kids[i + 1]->span);
                        }
                    }
                    // len(x): x обязан быть строкой/списком/словарём, не числом.
                    // L-12: channel() легален только в прямом инициализаторе let.
                    if (!var_call && (callee->text == "channel" ||
                                      callee->text == "chan")) {
                        if (!chan_init_) {
                            dg_.error("K2003",
                                      "channel() можно только в инициализаторе: "
                                      "let ch: channel<T> = channel();",
                                      e->span)
                                .hint("канал нельзя создавать молча в выражении — "
                                      "объявите его в let с явным типом")
                                .emit();
                        } else if (e->kids.size() != 1) {
                            dg_.error("K2006",
                                      "channel() не принимает аргументов",
                                      e->span)
                                .emit();
                        }
                    }
                    if (!var_call && callee->text == "len" && e->kids.size() == 2) {
                        TypePtr at = expr_type_of(e->kids[1].get());
                        if (at->kind == Type::Int || at->kind == Type::Bool) {
                            dg_.error("K2003",
                                      "len принимает строку, список или словарь, а не '" +
                                          type_to_text(at.get()) + "'",
                                      e->kids[1]->span)
                                .hint("len(\"abc\") == 3; len(5) смысла не имеет")
                                .emit();
                        }
                    }
                    // T-13.2: имя разрешилось не в функцию (переменная тенью
                    // перекрыла fn) — вызов невозможен. Тень как значение
                    // легальна; вызываемость — нет.
                    // L-5: самоссылка уже получила K2025 в reference() —
                    // второй K2023 поверх был бы каскадом.
                    if (s && s->kind != Symbol::Fn && s->kind != Symbol::Builtin &&
                        !(s->type && s->type->kind == Type::Fn) &&
                        !(lambda_boundary_ > 0 && !init_lambda_name_.empty() &&
                          callee->text == init_lambda_name_)) {
                        const char* what = "не функцию";
                        switch (s->kind) {
                            case Symbol::Var: what = "переменную"; break;
                            case Symbol::Const: what = "константу"; break;
                            case Symbol::Param: what = "параметр"; break;
                            case Symbol::Struct: what = "структуру"; break;
                            case Symbol::Enum: what = "перечисление"; break;
                            case Symbol::Field: what = "поле"; break;
                            default: break;
                        }
                        auto b = dg_.error("K2023",
                                           "имя '" + callee->text +
                                               "' разрешилось в " + what +
                                               ", а не в функцию — вызов невозможен",
                                           callee->span);
                        if (s->span.begin.line) b.label(s->span, "объявлено здесь");
                        b.hint("если нужна функция с тем же именем — переименуйте переменную");
                        b.emit();
                    }
                }
                // L-5: вызываемое значение с Fn-типом не по Ident (элемент
                // списка, поле структуры) — те же честные K2006/K2003.
                if (callee->kind != Expr::Ident) {
                    TypePtr ct = expr_type_of(callee);
                    if (ct->kind == Type::Fn && ct->fn_ret) {
                        const_cast<Expr*>(e)->callee_is_fn = true;
                        const size_t nargs = e->kids.size() - 1;
                        if (nargs != ct->fn_params.size()) {
                            dg_.error("K2006",
                                      "вызываемая лямбда принимает " +
                                          std::to_string(ct->fn_params.size()) +
                                          " аргумент(ов), передано " +
                                          std::to_string(nargs),
                                      e->span)
                                .hint("сверьтесь с сигнатурой: " +
                                      type_to_text(ct.get()))
                                .emit();
                        } else {
                            for (size_t i = 0; i < nargs; ++i)
                                check_expr_assignable(ct->fn_params[i].get(),
                                                      e->kids[i + 1].get(),
                                                      e->kids[i + 1]->span);
                        }
                    }
                }
                // Системные вызовы бэкенда: проверяем число аргументов честно.
                if (callee->kind == Expr::Member) {
                    const std::string path = dotted_path(callee);
                    const size_t nargs = e->kids.size() - 1;
                    if (const SysSig* sig = find_sys_sig(path)) {
                        if ((int)nargs < sig->min_args ||
                            (int)nargs > sig->max_args) {
                            dg_.error("K2006",
                                      "системный вызов '" + path + "' принимает " +
                                          std::to_string(sig->min_args) + "–" +
                                          std::to_string(sig->max_args) +
                                          " аргумент(ов), передано " +
                                          std::to_string(nargs),
                                      e->span)
                                .hint("сверьтесь со списком системных вызовов в SPEC.md")
                                .emit();
                        } else if (sig->arg0 && nargs >= 1) {
                            check_expr_assignable(sig->arg0.get(),
                                                  e->kids[1].get(),
                                                  e->kids[1]->span);
                        }
                    } else if (!callee->kids.empty()) {
                        // S-3/S-4: методы строк/списков проверяются по известному
                        // типу базы; неизвестный тип базы не трогаем (бэкенд решит).
                        TypePtr bt = expr_type_of(callee->kids[0].get());
                        const std::string& meth = callee->field;
                        auto want_args = [&](int want, const std::string& spec) {
                            if ((int)nargs != want) {
                                dg_.error("K2006",
                                          "метод '" + meth + "' принимает " + spec +
                                              ", передано " + std::to_string(nargs),
                                          e->span)
                                    .emit();
                                return false;
                            }
                            return true;
                        };
                        auto want_str = [&](size_t ai) {
                            check_expr_assignable(type_string().get(),
                                                  e->kids[ai + 1].get(),
                                                  e->kids[ai + 1]->span);
                        };
                        if (bt->kind == Type::String) {
                            if (meth == "len") want_args(0, "0 аргументов");
                            else if (meth == "contains" || meth == "starts_with" ||
                                     meth == "ends_with" || meth == "split") {
                                if (want_args(1, "1 аргумент (строку)")) want_str(0);
                            } else if (meth == "trim") want_args(0, "0 аргументов");
                            else if (meth == "replace") {
                                if (want_args(2, "2 аргумента (строки)")) { want_str(0); want_str(1); }
                            } else {
                                dg_.error("K3001", "у строки нет метода '" + meth + "'", callee->span)
                                    .hint("у string есть: len(), contains(s), starts_with(s), ends_with(s), trim(), replace(a, b), split(s)")
                                    .emit();
                            }
                        } else if (bt->kind == Type::List) {
                            TypePtr et = bt->elem;
                            auto want_elem = [&](size_t ai) {
                                if (et && et->kind != Type::Unknown)
                                    check_expr_assignable(et.get(), e->kids[ai + 1].get(),
                                                          e->kids[ai + 1]->span);
                            };
                            if (et && et->kind == Type::Channel &&
                                (meth == "push" || meth == "contains" ||
                                 meth == "pop" || meth == "sort" ||
                                 meth == "join")) {
                                dg_.error("K2003",
                                          "метод '" + meth +
                                              "' недоступен для списка каналов: канал нельзя копировать",
                                          callee->span)
                                    .hint("каналы живут в переменных и передаются параметрами функций")
                                    .emit();
                            } else if (meth == "len" || meth == "pop" || meth == "clear" || meth == "sort")
                                want_args(0, "0 аргументов");
                            else if (meth == "push" || meth == "contains") {
                                if (want_args(1, "1 аргумент (элемент)")) want_elem(0);
                            } else if (meth == "join") {
                                if (want_args(1, "1 аргумент (разделитель)")) want_str(0);
                            } else {
                                dg_.error("K3001", "у списка нет метода '" + meth + "'", callee->span)
                                    .hint("у list<T> есть: len(), push(x), pop(), clear(), sort(), join(sep), contains(x)")
                                    .emit();
                            }
                        } else if (bt->kind == Type::Channel) { // L-12
                            TypePtr et = bt->elem;
                            if (meth == "send") {
                                if (want_args(1, "1 аргумент (значение канала)")) {
                                    if (et && et->kind != Type::Unknown)
                                        check_expr_assignable(
                                            et.get(), e->kids[1].get(),
                                            e->kids[1]->span);
                                }
                            } else if (meth == "recv" || meth == "try_recv" ||
                                       meth == "close" || meth == "size" ||
                                       meth == "len") {
                                want_args(0, "0 аргументов");
                            } else {
                                dg_.error("K3001",
                                          "у канала нет метода '" + meth + "'",
                                          callee->span)
                                    .hint("у channel<T> есть: send(x), recv(), "
                                          "try_recv(), close(), size()")
                                    .emit();
                            }
                        } else if (bt->kind == Type::Map) {
                            TypePtr kt = bt->elem;
                            TypePtr vt = bt->val;
                            auto want_key = [&](size_t ai) {
                                if (kt && kt->kind != Type::Unknown)
                                    check_expr_assignable(
                                        kt.get(), e->kids[ai + 1].get(),
                                        e->kids[ai + 1]->span);
                            };
                            if (meth == "contains" || meth == "remove") {
                                if (want_args(1, "1 аргумент (ключ)")) want_key(0);
                            } else if (meth == "values" && vt &&
                                       vt->kind == Type::Channel) {
                                dg_.error("K2003",
                                          "values() словаря каналов недоступен: значения копируются в список, а каналы — нет",
                                          callee->span)
                                    .hint("читайте каналы по ключам через переменные")
                                    .emit();
                            } else if (meth == "keys" || meth == "values" ||
                                       meth == "size" || meth == "len") {
                                want_args(0, "0 аргументов");
                            } else if (meth == "get_or") {
                                if (vt && vt->kind == Type::Channel) {
                                    dg_.error("K2003",
                                              "get_or() словаря каналов недоступен: значение возвращается по копии, а канал копировать нельзя",
                                              callee->span)
                                        .hint("читайте каналы по ключам через переменные")
                                        .emit();
                                } else if (want_args(2, "2 аргумента (ключ, значение по умолчанию)")) {
                                    want_key(0);
                                    if (vt && vt->kind != Type::Unknown)
                                        check_expr_assignable(
                                            vt.get(), e->kids[2].get(),
                                            e->kids[2]->span);
                                }
                            } else {
                                dg_.error("K3001", "у словаря нет метода '" + meth + "'", callee->span)
                                    .hint("у map<K, V> есть: contains(k), remove(k), keys(), values(), size(), get_or(k, def)")
                                    .emit();
                            }
                        } else if (bt->kind == Type::Struct &&
                                   (meth == "len" || meth == "contains" ||
                                    meth == "starts_with" || meth == "ends_with" ||
                                    meth == "trim" || meth == "replace" ||
                                    meth == "split" || meth == "push" ||
                                    meth == "pop" || meth == "clear" ||
                                    meth == "sort" || meth == "join" ||
                                    meth == "get_or" || meth == "size" ||
                                    meth == "keys" || meth == "values" ||
                                    meth == "remove")) {
                            dg_.error("K3001",
                                      "у структуры '" + bt->name +
                                          "' нет метода '" + meth + "'",
                                      callee->span)
                                .hint("у структур только поля; логику пишите "
                                      "обычной функцией f(значение, ...)")
                                .emit();
                        } else if (bt->kind == Type::Int || bt->kind == Type::Bool ||
                                   bt->kind == Type::Char) {
                            dg_.error("K3001",
                                      "у значения типа '" + type_to_text(bt.get()) +
                                          "' нет метода '" + meth + "'",
                                      callee->span)
                                .hint("методы есть у строки, списка и словаря; "
                                      "преобразование в строку — функцией to_string(x)")
                                .emit();
                        }
                    }
                }
                for (size_t i = 1; i < e->kids.size(); ++i) walk_expr(e->kids[i].get());
                break;
            }
            case Expr::Member: {
                const Expr* obj = e->kids[0].get();
                // L-7 (бывшая B-07/K3004): поле на результате вызова/индекса
                // поддержано, если результат — структура с таким полем;
                // иначе та же честная K3004 (молчаливого 0 не бывает).
                if (obj && (obj->kind == Expr::Call || obj->kind == Expr::Index)) {
                    // S-3/S-4: имя метода (len/trim/push/...) — не поле: его
                    // проверяет Call-обход по типу базы, здесь не мешаем.
                    static const std::set<std::string> kMethodNames = {
                        "len", "contains", "starts_with", "ends_with", "trim",
                        "replace", "split", "push", "pop", "clear", "sort",
                        "join", "get_or", "size", "keys", "values", "remove"};
                    if (kMethodNames.count(e->field)) {
                        // метод: дальнейшая проверка — в Call-обходе.
                        // Но если этот Member НЕ callee (member_as_callee
                        // не стоит) — имя метода употреблено как значение/
                        // свойство на результате вызова: у .size кодогенератор
                        // знает только переменные-словари, остальное умирало
                        // в g++ (.kn__size). Честно отклоняем здесь.
                        if (!e->member_as_callee) {
                            TypePtr ot2 = expr_type_of(obj);
                            if (ot2->kind == Type::List ||
                                ot2->kind == Type::String ||
                                ot2->kind == Type::Map) {
                                dg_.error(
                                        "K2007",
                                        "у результата вызова нет свойства '" +
                                            e->field + "'",
                                        e->span)
                                    .hint("сохраните результат в переменную "
                                          "и работайте с ней: let r = "
                                          "вызов(); r." +
                                          e->field)
                                    .emit();
                            }
                        }
                    } else {
                    TypePtr ot2 = expr_type_of(obj);
                    bool struct_has_field = false;
                    if (ot2->kind == Type::Struct) {
                        const Type* wish = ot2.get();
                        TypePtr full = find_struct_type(ot2->name);
                        if (full) wish = full.get();
                        for (const auto& f : wish->fields)
                            if (f.first == e->field) struct_has_field = true;
                        if (!struct_has_field) {
                            dg_.error("K2007",
                                      "у структуры '" + ot2->name + "' нет поля '" +
                                          e->field + "'",
                                      e->span)
                                .emit();
                        }
                    } else if (ot2->kind != Type::Unknown) {
                        dg_.error(
                                "K3004",
                                "поле/метод на результате вызова или индекса "
                                "поддержаны только для структур и методов S-3/S-4",
                                e->span)
                            .hint("сначала сохраните значение в переменную: "
                                  "let сохранённое = нужный_вызов();")
                            .emit();
                    }
                    }
                }
                if (obj->kind == Expr::Ident) {
                    const Symbol* tsym = cur()->find(obj->text);
                    if (!tsym) tsym = find_global(obj->text);
                    TypePtr ot = tsym ? sym_type_of(tsym) : type_unknown();
                    // Запись перебора словаря: честно только .key / .value.
                    if (ot->kind == Type::MapEntry) {
                        if (e->field != "key" && e->field != "value") {
                            std::string best = lev(e->field, "key") <=
                                                       lev(e->field, "value")
                                                   ? "key"
                                                   : "value";
                            auto b = dg_.error("K2007",
                                               "у записи словаря нет поля '" + e->field + "'",
                                               e->span);
                            b.hint("запись из «for pair in словарь» даёт ровно "
                                   "два поля: .key (ключ) и .value (значение)");
                            if (best != e->field) b.suggest(best);
                            b.emit();
                        }
                        walk_expr(obj);
                        break;
                    }
                    // Списки/строки свойств не имеют (размер — методом len()),
                    // у словаря свойство ровно одно — size. Раньше это молча
                    // проходило check и умирало в g++ (.kn__size): P0-5-класс.
                    // Member здесь — не callee (метод-вызов отсечён флагом
                    // member_as_callee и разбирается Call-обходом): у списка
                    // и строки свойств нет вообще, у словаря — только size.
                    if (ot->kind == Type::List && !e->member_as_callee) {
                        dg_.error("K2007",
                                  "у списка нет свойства '" + e->field + "'",
                                  e->span)
                            .hint("размер списка — " + obj->text +
                                  ".len() (или len(" + obj->text + "))")
                            .emit();
                    }
                    if (ot->kind == Type::String && !e->member_as_callee) {
                        dg_.error("K2007",
                                  "у строки нет свойства '" + e->field + "'",
                                  e->span)
                            .hint("длина строки — " + obj->text + ".len()")
                            .emit();
                    }
                    if (ot->kind == Type::Map && !e->member_as_callee &&
                        e->field != "size") {
                        dg_.error("K2007",
                                  "у словаря нет свойства '" + e->field + "'",
                                  e->span)
                            .hint("единственное свойство словаря — size "
                                  "(число пар); ещё: contains(), keys(), "
                                  "values(), remove()")
                            .emit();
                    }
                    // Перечисление: вариант обязан существовать (T-6.3).
                    if (tsym && tsym->kind == Symbol::Enum) {
                        bool ok = false;
                        for (const auto& it : tsym->enum_items)
                            if (it == e->field) ok = true;
                        if (!ok) {
                            std::string best;
                            size_t bd = SIZE_MAX;
                            std::string have;
                            for (const auto& it : tsym->enum_items) {
                                have += (have.empty() ? "" : ", ") + it;
                                size_t d = lev(e->field, it);
                                if (d < bd) { bd = d; best = it; }
                            }
                            auto b = dg_.error("K2007",
                                               "в перечислении '" + obj->text +
                                                   "' нет варианта '" + e->field + "'",
                                               e->span);
                            if (!best.empty() && bd <= 2) b.suggest(best);
                            b.hint(have.empty() ? "у перечисления нет вариантов"
                                                : "есть варианты: " + have);
                            b.emit();
                        }
                    } else {
                        // Структура: поле обязано существовать. Реестр —
                        // текущий файл и символы всего проекта (T-6.1):
                        // раньше кросс-файловое поле текло в g++.
                        TypePtr st_t;
                        if (ot->kind == Type::Struct)
                            st_t = find_struct_type(ot->name);
                        else if (tsym && tsym->kind == Symbol::Struct)
                            st_t = find_struct_type(obj->text);
                        if (st_t && !struct_field_type(*st_t, e->field)) {
                            std::string best;
                            size_t bd = SIZE_MAX;
                            std::string have;
                            for (const auto& f : st_t->fields) {
                                have += (have.empty() ? "" : ", ") + f.first;
                                size_t d = lev(e->field, f.first);
                                if (d < bd) { bd = d; best = f.first; }
                            }
                            auto b = dg_.error("K2007",
                                               "в структуре '" + st_t->name +
                                                   "' нет поля '" + e->field + "'",
                                               e->span);
                            if (!best.empty() && bd <= 2) {
                                b.suggest(best);
                                const Symbol* bs = cur()->find(st_t->name + "." + best);
                                if (bs && bs->file == fid_)
                                    b.label(bs->span, "похожее поле объявлено здесь");
                            }
                            b.hint(have.empty() ? "у структуры нет полей"
                                                : "есть поля: " + have);
                            b.emit();
                        }
                    }
                }
                walk_expr(obj);
                break;
            }
            case Expr::StructLit: {
                // Проверяем структуру по реестру: поля существуют (K2008),
                // все объявленные поля заданы (T-6.2/K2020 — раньше молча 0),
                // типы значений совпадают с типами полей.
                TypePtr st_t = find_struct_type(e->field);
                if (st_t && e->fields.size() == e->kids.size()) {
                    for (size_t k = 0; k < e->fields.size(); ++k) {
                        const std::string& fname = e->fields[k];
                        TypePtr ft = struct_field_type(*st_t, fname);
                        if (!ft) {
                            std::string best;
                            size_t bd = SIZE_MAX;
                            std::string have;
                            for (const auto& f : st_t->fields) {
                                have += (have.empty() ? "" : ", ") + f.first;
                                size_t d = lev(fname, f.first);
                                if (d < bd) { bd = d; best = f.first; }
                            }
                            auto b = dg_.error("K2008",
                                               "в структуре '" + e->field +
                                                   "' нет поля '" + fname + "'",
                                               e->kids[k]->span);
                            if (!best.empty() && bd <= 2) b.suggest(best);
                            b.hint(have.empty() ? "у структуры нет полей"
                                                : "есть поля: " + have);
                            b.emit();
                        } else {
                            check_expr_assignable(ft.get(), e->kids[k].get(),
                                                  e->kids[k]->span);
                        }
                    }
                    for (const auto& f : st_t->fields) {
                        bool set = false;
                        for (const auto& n : e->fields)
                            if (n == f.first) set = true;
                        if (!set) {
                            dg_.error("K2020",
                                      "в литерале структуры '" + e->field +
                                          "' не задано поле '" + f.first +
                                          "' — оно молча стало бы нулём",
                                      e->span)
                                .hint("структ-литерал задаёт ВСЕ поля (defaults в KINII нет)")
                                .emit();
                        }
                    }
                }
                for (const auto& k : e->kids) walk_expr(k.get());
                break;
            }
            case Expr::Comprehension: {
                // Переменная comprehension (`[i for i in xs ...]`) видна
                // только внутри самого comprehension; тип — из источника.
                push_scope();
                TypePtr elem_t = type_unknown();
                if (e->kids.size() > 1) {
                    TypePtr src_t = expr_type_of(e->kids[1].get());
                    if ((src_t->kind == Type::List || src_t->kind == Type::Array) &&
                        src_t->elem)
                        elem_t = src_t->elem;
                    else if (src_t->kind == Type::Map)
                        elem_t = type_map_entry(src_t->elem, src_t->val);
                }
                Symbol v;
                v.kind = Symbol::Var;
                v.name = e->text;
                v.type = elem_t;
                v.file = fid_;
                v.span = e->span;
                cur()->syms[v.name] = v; // без declare(): перекрытие внешнего имени — норма
                if (!e->kids.empty()) walk_expr(e->kids[0].get());      // элемент
                if (e->kids.size() > 1) walk_expr(e->kids[1].get());    // источник
                if (e->kids.size() > 2) {
                    walk_expr(e->kids[2].get());                        // условие
                    check_bool_condition(e->kids[2].get(), "условие comprehension");
                }
                const bool elem_is_channel =
                    !e->kids.empty() &&
                    expr_type_of(e->kids[0].get())->kind == Type::Channel;
                pop_scope();
                if (elem_is_channel) {
                    dg_.error("K2003",
                              "comprehension не может собирать каналы в список: элементы копируются, а каналы — нет",
                              e->kids[0]->span)
                        .hint("каналы живут в переменных и передаются параметрами функций")
                        .emit();
                }
                break;
            }
            case Expr::Binary: {
                for (const auto& k : e->kids) walk_expr(k.get());
                // T-9: деление/остаток на литеральный ноль — ошибка ещё на
                // check, а не SIGFPE в рантайме.
                if ((e->text == "/" || e->text == "%") && e->kids.size() > 1) {
                    const Expr* rhs = e->kids[1].get();
                    bool zero = false;
                    auto lit_is_zero = [](const Expr* x) -> bool {
                        if (x->kind == Expr::Unary && x->text == "-" &&
                            !x->kids.empty())
                            x = x->kids[0].get();
                        if (x->kind != Expr::Num) return false;
                        try {
                            return std::stoull(x->text, nullptr, 0) == 0;
                        } catch (const std::exception&) {
                            return false;
                        }
                    };
                    zero = lit_is_zero(rhs);
                    if (zero) {
                        dg_.error("K2021",
                                  "деление на ноль литерала: так нельзя ещё до запуска",
                                  rhs->span)
                            .hint(e->text == "/"
                                      ? "знаменатель обязан быть ненулевым в рантайме; литеральный 0 — ошибка компиляции"
                                      : "остаток от деления на 0 не определён; литеральный 0 — ошибка компиляции")
                            .emit();
                    }
                }
                // Склейка строк: string + X бэкенд умеет только для
                // скаляров (text_of/operator+) — остальное честная K3001.
                if (e->text == "+" && e->kids.size() > 1) {
                    TypePtr lt = expr_type_of(e->kids[0].get());
                    TypePtr rt2 = expr_type_of(e->kids[1].get());
                    auto scalar = [](Type::Kind k) {
                        return k == Type::Int || k == Type::Bool ||
                               k == Type::Char || k == Type::String ||
                               k == Type::Unknown;
                    };
                    if ((lt->kind == Type::String && !scalar(rt2->kind)) ||
                        (rt2->kind == Type::String && !scalar(lt->kind))) {
                        dg_.error("K3001",
                                  "строку можно склеить только с числом, строкой, bool или char",
                                  e->span)
                            .hint("значение другого типа сначала распечатайте по частям")
                            .emit();
                    }
                }
                break;
            }
            case Expr::ListLit: {
                for (const auto& k : e->kids) walk_expr(k.get());
                // T-2.2: список однороден (иначе раньше молча текло в g++).
                TypePtr ref_t = type_unknown();
                for (const auto& k : e->kids) {
                    TypePtr t = expr_type_of(k.get());
                    if (t->kind == Type::Unknown) continue;
                    if (ref_t->kind == Type::Unknown) { ref_t = t; continue; }
                    if (!types_assignable(*ref_t, *t) ||
                        !types_assignable(*t, *ref_t)) {
                        dg_.error("K2003",
                                  "элемент списка имеет тип '" +
                                      type_to_text(t.get()) +
                                      "', а предыдущие элементы — '" +
                                      type_to_text(ref_t.get()) + "'",
                                  k->span)
                            .hint("список хранит элементы одного типа; приведите элементы к одному типу")
                            .emit();
                    }
                }
                // L-12: канал в список-литерал копируется — нельзя (K2003).
                for (const auto& k : e->kids) {
                    if (expr_type_of(k.get())->kind == Type::Channel) {
                        dg_.error("K2003",
                                  "канал нельзя положить в список: элементы списка копируются, а каналы — нет",
                                  k->span)
                            .hint("каналы живут в переменных и передаются параметрами функций")
                            .emit();
                        break;
                    }
                }
                break;
            }
            case Expr::MapLit: {
                for (const auto& k : e->kids) walk_expr(k.get());
                // T-2.3: пары однородны по K и по V (тип словаря выводится
                // по первой паре; разнородность — честная ошибка).
                TypePtr kref = type_unknown(), vref = type_unknown();
                for (size_t i = 0; i + 1 < e->kids.size(); i += 2) {
                    TypePtr kt = expr_type_of(e->kids[i].get());
                    TypePtr vt = expr_type_of(e->kids[i + 1].get());
                    if (kref->kind == Type::Unknown) kref = kt;
                    else check_assignable(kref.get(), kt.get(),
                                          e->kids[i]->span, "ключ");
                    if (vref->kind == Type::Unknown) vref = vt;
                    else check_assignable(vref.get(), vt.get(),
                                          e->kids[i + 1]->span, "значение");
                }
                // L-12: канал значением словаря копируется — нельзя (K2003).
                for (size_t i = 1; i < e->kids.size(); i += 2) {
                    if (expr_type_of(e->kids[i].get())->kind == Type::Channel) {
                        dg_.error("K2003",
                                  "канал нельзя положить в словарь: значения словаря копируются, а каналы — нет",
                                  e->kids[i]->span)
                            .hint("каналы живут в переменных и передаются параметрами функций")
                            .emit();
                        break;
                    }
                }
                break;
            }
            case Expr::Ternary: {
                for (const auto& k : e->kids) walk_expr(k.get());
                if (e->kids.size() > 2) {
                    check_bool_condition(e->kids[0].get(), "условие тернарника");
                    // T-5.2: ветки одного типа.
                    TypePtr t1 = expr_type_of(e->kids[1].get());
                    TypePtr t2 = expr_type_of(e->kids[2].get());
                    if (t1->kind != Type::Unknown && t2->kind != Type::Unknown &&
                        !types_assignable(*t1, *t2) &&
                        !types_assignable(*t2, *t1)) {
                        dg_.error("K2003",
                                  "ветки тернарника разных типов: '" +
                                      type_to_text(t1.get()) + "' и '" +
                                      type_to_text(t2.get()) + "'",
                                  e->kids[2]->span)
                            .hint("приведите обе ветки к одному типу")
                            .emit();
                    }
                }
                break;
            }
            case Expr::Unary:
                for (const auto& k : e->kids) walk_expr(k.get());
                break;
            case Expr::Index:
                // S-5.2: чтение отсутствующего ключа словаря — panic в рантайме,
                // не молчаливый 0. Plain `=`-цель ниже флаг снимает (вставка).
                if (!e->kids.empty() &&
                    expr_type_of(e->kids[0].get())->kind == Type::Map)
                    const_cast<Expr*>(e)->map_read_checked = true;
                for (const auto& k : e->kids) walk_expr(k.get());
                break;
            case Expr::Num:
            case Expr::Str:
            case Expr::Bool:
                break;
        }
    }
};

} // namespace

void run_sema(FileId fid, const StmtP& ast, DiagnosticEngine& dg, SemaResult& res,
              bool collect_only) {
    if (res.files.size() <= fid) res.files.resize(fid + 1);
    FileSema& fs = res.files[fid];
    fs.file = fid;
    SemaVisitor v(dg, fid, fs, res, collect_only);
    v.walk(ast);
    // Верхнеуровневые объявления файла становятся видимыми всему проекту.
    for (const auto& kv : fs.top_decls) res.global.insert(kv);
}

} // namespace kinii
