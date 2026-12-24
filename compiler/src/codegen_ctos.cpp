// Бэкенд ctos-bc v1 (фаза M-2): подмножество KINII -> байткод CTOS v1.1.
// Контракт формата: docs/ctos-bc-spec.md (сверено с CtOs-Emu/ctos_vm.py
// и Python_compiler/codegen.py в репозитории MiniOS).
//
// Модель: один аккумулятор acc (u32), ячейки в зоне Ring 2 (0x00F00000+),
// аргументы fn — через param-ячейки функции (вызывающий пишет перед OP_CALL),
// результат — в acc. Временные ячейки — своя зона на каждую функцию
// (иначе вложенный вызов затёр бы temps вызывающего).

#include "kinii/codegen_ctos.h"
#include "kinii/type.h"

#include <cstdint>
#include <cstdlib>
#include <map>
#include <string>
#include <vector>

namespace kinii {
namespace {

constexpr uint32_t kHeaderSize = 20;
constexpr uint32_t kVarZone = 0x00F00000u;   // Ring 2, как VAR_ZONE стадии-0
constexpr uint32_t kLogPort = 0x3F0050C0u;   // LOG_PORT из CtOs/boot/bootlog.kt

constexpr uint8_t OP_RET = 0x04, OP_TERM = 0x05, OP_JZ = 0x06, OP_JMP = 0x07;
constexpr uint8_t OP_CALL = 0x03, OP_LOAD = 0x12;
constexpr uint8_t OP_STORE_A = 0x14, OP_CONST = 0x15;
constexpr uint8_t OP_INCELL = 0x50, OP_OUTCELL = 0x51, OP_OUTCELL_V = 0x54;
// Режимы OP_LOAD (docs/ctos-bc-spec.md §4):
constexpr uint8_t LM_ADD_IMM = 0x14, LM_ADD_CELL = 0x15, LM_EQ_IMM = 0x16;
constexpr uint8_t LM_SUB_IMM = 0x17, LM_EQ_CELL = 0x18;
constexpr uint8_t LM_GT_IMM = 0x1A, LM_LT_IMM = 0x1B;

// CRC-32 (IEEE/zlib) — тот же, что zlib.crc32 в эталонных VM/кодогенераторе.
uint32_t crc32_ieee(const std::string& data) {
    uint32_t crc = 0xFFFFFFFFu;
    for (unsigned char ch : data) {
        crc ^= ch;
        for (int i = 0; i < 8; ++i)
            crc = (crc >> 1) ^ (0xEDB88320u & (uint32_t)-(int32_t)(crc & 1u));
    }
    return crc ^ 0xFFFFFFFFu;
}

struct CtosFail {}; // внутреннее исключение: первая ошибка уже диагностирована

class CtosGen {
public:
    explicit CtosGen(DiagnosticEngine& dg) : dg_(dg) {}

    bool run(const std::vector<const Stmt*>& roots, std::string& out) {
        try {
            collect2(roots);
            collect(roots);
            // Проход 1 (measure): размеры функций + счёт temps + слоты локалей.
            for (auto& fn : fns_) {
                buf_.clear();
                measure_ = true;
                emit_fn(fn);
                fn.size = (uint32_t)buf_.size();
                fn.temp_base = next_addr_;
                next_addr_ += 4u * (uint32_t)fn.temps_max;
            }
            uint32_t addr = kHeaderSize;
            for (auto& fn : fns_) {
                fn.entry_addr = addr;
                addr += fn.size;
            }
            // Проход 2 (emit): те же байты, настоящие адреса вызовов/переходов.
            measure_ = false;
            buf_.clear();
            for (auto& fn : fns_) emit_fn(fn);
            out = assemble(buf_);
            return true;
        } catch (const CtosFail&) {
            return false;
        }
    }

private:
    struct FnInfo {
        std::string name;
        const Stmt* decl = nullptr; // FnDecl; null для app_entry
        bool is_entry = false;
        std::map<std::string, uint32_t> slots; // params+locals по имени (v1: без теней)
        std::vector<uint32_t> param_addrs;
        uint32_t temp_base = 0;
        int temps_live = 0;
        int temps_max = 0;
        uint32_t size = 0;
        uint32_t entry_addr = 0;
    };
    struct LoopInfo {
        uint32_t continue_target = 0;
        std::vector<size_t> break_patches;
    };

    DiagnosticEngine& dg_;
    std::map<std::string, uint32_t> globals_;
    std::vector<FnInfo> fns_;
    std::map<std::string, size_t> fn_by_name_;
    uint32_t next_addr_ = kVarZone;
    std::string buf_;
    bool measure_ = true;
    std::vector<LoopInfo> loops_;
    std::vector<size_t> entry_return_patches_; // JMP на TERM в app_entry

    [[noreturn]] void fail(const std::string& what, const Span& sp) {
        dg_.error("K3001", "бэкенд ctos-bc пока не поддерживает: " + what, sp)
            .hint("подмножество v1 — см. docs/ctos-bc-spec.md §7; "
                  "обычная сборка (без --backend) поддерживает всё")
            .emit();
        throw CtosFail{};
    }

    uint32_t alloc() {
        uint32_t a = next_addr_;
        next_addr_ += 4u;
        return a;
    }

    void check_numeric_type(const TypeExpr* t, const std::string& what,
                            const Span& sp) {
        if (!t) return;
        TypePtr rt = resolve_type(t);
        if (!rt) return;
        if (rt->kind == Type::Bool) return;
        if (rt->kind == Type::Int) {
            if (rt->is_signed)
                fail(what + ": знаковые целые (i*) — acc беззнаковый 32-бит", sp);
            if (rt->int_bits > 32)
                fail(what + ": 64-битный тип не влезает в 32-битный acc", sp);
            return;
        }
        fail(what + ": тип '" + type_to_text(rt.get()) +
                 "' — в ctos-bc живут только числа и bool",
             sp);
    }

    void collect(const std::vector<const Stmt*>& roots) {
        const Stmt* entry_decl = nullptr;
        int entry_count = 0;
        for (const Stmt* root : roots) {
            if (!root) continue;
            for (const auto& stp : root->body) {
                const Stmt* s = stp.get();
                if (!s) continue;
                switch (s->kind) {
                    case Stmt::Let:
                    case Stmt::Const: {
                        check_numeric_type(s->type.get(),
                                           "глобальная переменная '" + s->name + "'",
                                           s->span);
                        if (!globals_.count(s->name))
                            globals_[s->name] = alloc();
                        break;
                    }
                    case Stmt::FnDecl: {
                        if (s->ret)
                            check_numeric_type(s->ret.get(),
                                               "возврат функции '" + s->name + "'",
                                               s->span);
                        FnInfo fn;
                        fn.name = s->name;
                        fn.decl = s;
                        for (const auto& p : s->params) {
                            check_numeric_type(p.type.get(),
                                               "параметр '" + p.name + "'",
                                               p.span);
                            uint32_t a = alloc();
                            fn.slots[p.name] = a;
                            fn.param_addrs.push_back(a);
                        }
                        fn_by_name_[s->name] = fns_.size();
                        fns_.push_back(std::move(fn));
                        break;
                    }
                    case Stmt::AppEntry: {
                        ++entry_count;
                        if (!entry_decl) {
                            FnInfo fn;
                            fn.name = "app_entry";
                            fn.is_entry = true;
                            fn.decl = s;
                            entry_decl = s;
                            fns_.push_back(std::move(fn));
                        }
                        break;
                    }
                    case Stmt::NodeDecl:
                    case Stmt::IsolateDecl:
                        fail(std::string(s->kind == Stmt::NodeDecl ? "node"
                                                                   : "isolate") +
                                 " (в v1 потоки не моделируются)",
                             s->span);
                    default:
                        break; // импорты/типы — семантика уже проверила
                }
            }
        }
        if (entry_count == 0) {
            dg_.error("K4005",
                      "в проекте нет app_entry — ctos-bc нечего запускать",
                      Span{})
                .hint("добавьте честную точку входа: app_entry { ... }")
                .emit();
            throw CtosFail{};
        }
        if (entry_count > 1) {
            dg_.error("K3002",
                      "в проекте несколько app_entry — точка входа одна",
                      Span{});
            throw CtosFail{};
        }
        // entry-функция первой (Python-порядок: pub раньше прочих).
        if (fns_[0].decl != entry_decl) {
            for (size_t i = 1; i < fns_.size(); ++i) {
                if (fns_[i].decl == entry_decl) {
                    FnInfo tmp = std::move(fns_[i]);
                    for (size_t j = i; j > 0; --j) fns_[j] = std::move(fns_[j - 1]);
                    fns_[0] = std::move(tmp);
                    break;
                }
            }
        }
        fn_by_name_.clear();
        for (size_t i = 0; i < fns_.size(); ++i)
            if (!fns_[i].is_entry) fn_by_name_[fns_[i].name] = i;
    }

    // ---------- эмиссия байтов ----------
    uint32_t abs_here() const { return kHeaderSize + (uint32_t)buf_.size(); }
    void e8(uint8_t b) { buf_.push_back((char)b); }
    void e32(uint32_t v) { // BE u32
        e8((uint8_t)(v >> 24));
        e8((uint8_t)(v >> 16));
        e8((uint8_t)(v >> 8));
        e8((uint8_t)v);
    }
    void patch32(size_t at, uint32_t v) {
        buf_[at] = (char)(v >> 24);
        buf_[at + 1] = (char)(v >> 16);
        buf_[at + 2] = (char)(v >> 8);
        buf_[at + 3] = (char)v;
    }
    void emit_op32(uint8_t op, uint32_t v) { e8(op); e32(v); }

    uint32_t slot_for(FnInfo& fn, const std::string& name) {
        auto it = fn.slots.find(name);
        if (it != fn.slots.end()) return it->second;
        uint32_t a = alloc();
        fn.slots[name] = a;
        return a;
    }
    uint32_t addr_of(FnInfo& fn, const std::string& name, const Span& sp) {
        auto it = fn.slots.find(name);
        if (it != fn.slots.end()) return it->second;
        auto g = globals_.find(name);
        if (g != globals_.end()) return g->second;
        fail("обращение к '" + name +
                 "' (не локальная и не глобальная числовая переменная)",
             sp);
    }
    // Временная ячейка на время жизни выражения; в measure база ещё 0 —
    // адреса не важны, важны размеры и temps_max.
    uint32_t alloc_temp(FnInfo& fn) {
        int idx = fn.temps_live++;
        if (fn.temps_live > fn.temps_max) fn.temps_max = fn.temps_live;
        return fn.temp_base + 4u * (uint32_t)idx;
    }
    void free_temp(FnInfo& fn) { --fn.temps_live; }

    // ---------- константное сворачивание (только литералы) ----------
    bool eval_const(const Expr* e, uint32_t& v) const {
        if (!e) return false;
        switch (e->kind) {
            case Expr::Num: {
                char* end = nullptr;
                unsigned long long x = std::strtoull(e->text.c_str(), &end, 0);
                if (!end || *end != '\0' || x > 0xFFFFFFFFull) return false;
                v = (uint32_t)x;
                return true;
            }
            case Expr::Bool:
                v = e->text == "true" ? 1u : 0u;
                return true;
            case Expr::Unary: {
                uint32_t a = 0;
                if (e->kids.empty() || !eval_const(e->kids[0].get(), a))
                    return false;
                if (e->text == "-") { v = 0u - a; return true; }
                if (e->text == "+") { v = a; return true; }
                if (e->text == "!") { v = a == 0 ? 1u : 0u; return true; }
                return false;
            }
            case Expr::Binary: {
                uint32_t a = 0, b = 0;
                if (e->kids.size() < 2 || !eval_const(e->kids[0].get(), a) ||
                    !eval_const(e->kids[1].get(), b))
                    return false;
                const std::string& op = e->text;
                if (op == "+") v = a + b;
                else if (op == "-") v = a - b;
                else if (op == "*") v = a * b;
                else if (op == "/") { if (!b) return false; v = a / b; }
                else if (op == "%") { if (!b) return false; v = a % b; }
                else if (op == "==") v = a == b ? 1u : 0u;
                else if (op == "!=") v = a != b ? 1u : 0u;
                else if (op == ">") v = a > b ? 1u : 0u;
                else if (op == "<") v = a < b ? 1u : 0u;
                else if (op == ">=") v = a >= b ? 1u : 0u;
                else if (op == "<=") v = a <= b ? 1u : 0u;
                else if (op == "&&") v = (a && b) ? 1u : 0u;
                else if (op == "||") v = (a || b) ? 1u : 0u;
                else return false;
                return true;
            }
            default:
                return false;
        }
    }

    // ---------- выражения: результат в acc ----------
    void gen_expr(FnInfo& fn, const Expr* e) {
        if (!e) fail("пустое выражение", Span{});
        uint32_t cv = 0;
        if (eval_const(e, cv)) {
            emit_op32(OP_CONST, cv);
            return;
        }
        switch (e->kind) {
            case Expr::Num:
                fail("число '" + e->text + "' не влезает в 32 бита acc", e->span);
            case Expr::Ident: {
                emit_op32(OP_INCELL, addr_of(fn, e->text, e->span));
                return;
            }
            case Expr::Unary: {
                if (e->kids.empty()) fail("унарная операция без операнда", e->span);
                if (e->text == "!") {
                    gen_expr(fn, e->kids[0].get());
                    e8(OP_LOAD);
                    e8(LM_EQ_IMM);
                    e32(0);
                    return;
                }
                if (e->text == "+") {
                    gen_expr(fn, e->kids[0].get());
                    return;
                }
                fail("операция '" + e->text +
                         "' на переменной (нет режима OP_LOAD; литерал сворачивается)",
                     e->span);
            }
            case Expr::Binary:
                gen_binary(fn, e);
                return;
            case Expr::Assign:
                gen_assign(fn, e);
                return;
            case Expr::Call:
                gen_call(fn, e);
                return;
            case Expr::Ternary: {
                if (e->kids.size() < 3) fail("тернарный оператор без веток", e->span);
                gen_expr(fn, e->kids[0].get());
                e8(OP_JZ);
                size_t jz = buf_.size();
                e32(0);
                gen_expr(fn, e->kids[1].get());
                e8(OP_JMP);
                size_t jmp = buf_.size();
                e32(0);
                patch32(jz, abs_here());
                gen_expr(fn, e->kids[2].get());
                patch32(jmp, abs_here());
                return;
            }
            case Expr::Str:
                fail("строки (нет памяти под строки в v1)", e->span);
            case Expr::Char:
                fail("char-литералы в v1", e->span);
            case Expr::ListLit:
                fail("списки list<T> в v1", e->span);
            case Expr::MapLit:
                fail("словари map<K, V> в v1", e->span);
            case Expr::Member:
                fail("доступ к полю/методу '" + e->field + "' в v1", e->span);
            case Expr::Index:
                fail("индексация в v1", e->span);
            case Expr::Lambda:
                fail("лямбды в v1", e->span);
            case Expr::StructLit:
                fail("структуры в v1", e->span);
            default:
                fail("конструкция выражения в v1", e->span);
        }
    }

    void gen_binary(FnInfo& fn, const Expr* e) {
        const std::string& op = e->text;
        if (e->kids.size() < 2) fail("бинарная операция без операндов", e->span);
        const Expr* lhs = e->kids[0].get();
        const Expr* rhs = e->kids[1].get();
        uint32_t lc = 0, rc = 0;
        bool lconst = eval_const(lhs, lc);
        bool rconst = eval_const(rhs, rc);

        if (op == "&&") {
            gen_expr(fn, lhs);
            e8(OP_JZ);
            size_t jz1 = buf_.size();
            e32(0);
            gen_expr(fn, rhs);
            e8(OP_LOAD); e8(LM_EQ_IMM); e32(0);
            e8(OP_JZ);
            size_t jz2 = buf_.size();
            e32(0);
            emit_op32(OP_CONST, 1);
            e8(OP_JMP);
            size_t jmp = buf_.size();
            e32(0);
            uint32_t lfalse = abs_here();
            patch32(jz1, lfalse);
            patch32(jz2, lfalse);
            emit_op32(OP_CONST, 0);
            patch32(jmp, abs_here());
            return;
        }
        if (op == "||") {
            gen_expr(fn, lhs);
            e8(OP_LOAD); e8(LM_EQ_IMM); e32(0); // acc=(lhs==0)
            e8(OP_JZ);
            size_t jz = buf_.size();
            e32(0);
            emit_op32(OP_CONST, 1);
            e8(OP_JMP);
            size_t jmp = buf_.size();
            e32(0);
            patch32(jz, abs_here());
            gen_expr(fn, rhs);
            e8(OP_LOAD); e8(LM_EQ_IMM); e32(0); // (rhs==0)
            e8(OP_LOAD); e8(LM_EQ_IMM); e32(0); // (rhs!=0)
            patch32(jmp, abs_here());
            return;
        }
        if (op == "+") {
            if (rconst) {
                gen_expr(fn, lhs);
                e8(OP_LOAD); e8(LM_ADD_IMM); e32(rc);
            } else if (lconst) {
                gen_expr(fn, rhs);
                e8(OP_LOAD); e8(LM_ADD_IMM); e32(lc);
            } else {
                gen_expr(fn, lhs);
                uint32_t t = alloc_temp(fn);
                emit_op32(OP_STORE_A, t);
                gen_expr(fn, rhs);
                e8(OP_LOAD); e8(LM_ADD_CELL); e32(t);
                free_temp(fn);
            }
            return;
        }
        if (op == "-") {
            if (rconst) {
                gen_expr(fn, lhs);
                e8(OP_LOAD); e8(LM_SUB_IMM); e32(rc);
                return;
            }
            fail("вычитание «" +
                     std::string(lconst ? "константа" : "переменная") +
                     " − переменная»: OP_LOAD не умеет acc -= cell",
                 e->span);
        }
        if (op == "==") {
            if (rconst) {
                gen_expr(fn, lhs);
                e8(OP_LOAD); e8(LM_EQ_IMM); e32(rc);
            } else if (lconst) {
                gen_expr(fn, rhs);
                e8(OP_LOAD); e8(LM_EQ_IMM); e32(lc);
            } else {
                gen_expr(fn, lhs);
                uint32_t t = alloc_temp(fn);
                emit_op32(OP_STORE_A, t);
                gen_expr(fn, rhs);
                e8(OP_LOAD); e8(LM_EQ_CELL); e32(t);
                free_temp(fn);
            }
            return;
        }
        if (op == ">" || op == "<") {
            if (rconst) {
                gen_expr(fn, lhs);
                e8(OP_LOAD);
                e8(op == ">" ? LM_GT_IMM : LM_LT_IMM);
                e32(rc);
                return;
            }
            if (lconst) { // 5 > x  ==  x < 5
                gen_expr(fn, rhs);
                e8(OP_LOAD);
                e8(op == ">" ? LM_LT_IMM : LM_GT_IMM);
                e32(lc);
                return;
            }
            fail("сравнение '" + op +
                     "' с ячейкой справа: режимов >/< по ячейке у OP_LOAD нет",
                 e->span);
        }
        fail("операция '" + op +
                 "' (нет опкода в VM; константы сворачиваются в compile-time)",
             e->span);
    }

    void gen_assign(FnInfo& fn, const Expr* e) {
        if (e->kids.size() < 2) fail("присваивание без значения", e->span);
        const Expr* dst = e->kids[0].get();
        if (dst->kind != Expr::Ident)
            fail("запись в поле/элемент в v1 (только переменная)", dst->span);
        uint32_t addr = addr_of(fn, dst->text, dst->span);
        const Expr* rhs = e->kids[1].get();
        const std::string op = e->text.empty() ? "=" : e->text;
        uint32_t rc = 0;
        if (op == "=") {
            gen_expr(fn, rhs);
            emit_op32(OP_STORE_A, addr);
            return;
        }
        if (op == "+=") {
            if (eval_const(rhs, rc)) {
                emit_op32(OP_INCELL, addr);
                e8(OP_LOAD); e8(LM_ADD_IMM); e32(rc);
            } else if (rhs->kind == Expr::Ident) {
                emit_op32(OP_INCELL, addr);
                e8(OP_LOAD); e8(LM_ADD_CELL);
                e32(addr_of(fn, rhs->text, rhs->span));
            } else {
                gen_expr(fn, rhs);
                uint32_t t = alloc_temp(fn);
                emit_op32(OP_STORE_A, t);
                emit_op32(OP_INCELL, addr);
                e8(OP_LOAD); e8(LM_ADD_CELL); e32(t);
                free_temp(fn);
            }
            emit_op32(OP_STORE_A, addr);
            return;
        }
        if (op == "-=") {
            if (!eval_const(rhs, rc))
                fail("'-=' с переменной справа: OP_LOAD не умеет acc -= cell",
                     e->span);
            emit_op32(OP_INCELL, addr);
            e8(OP_LOAD); e8(LM_SUB_IMM); e32(rc);
            emit_op32(OP_STORE_A, addr);
            return;
        }
        fail("оператор присваивания '" + op + "' в v1", e->span);
    }

    void gen_call(FnInfo& fn, const Expr* e) {
        if (e->kids.empty() || e->kids[0]->kind != Expr::Ident)
            fail("вызов не по имени функции в v1 (методы/значения не поддержаны)",
                 e->span);
        const std::string& name = e->kids[0]->text;
        if (name == "print") {
            for (size_t i = 1; i < e->kids.size(); ++i) {
                const Expr* a = e->kids[i].get();
                uint32_t cv = 0;
                if (eval_const(a, cv)) {
                    e8(OP_OUTCELL);
                    e32(kLogPort);
                    e32(cv);
                } else {
                    gen_expr(fn, a);
                    uint32_t t = alloc_temp(fn);
                    emit_op32(OP_STORE_A, t);
                    e8(OP_OUTCELL_V);
                    e32(kLogPort);
                    e32(t);
                    free_temp(fn);
                }
            }
            return;
        }
        auto it = fn_by_name_.find(name);
        if (it == fn_by_name_.end())
            fail("вызов '" + name +
                     "': в ctos-bc v1 доступны только прямые вызовы своих fn и print",
                 e->span);
        FnInfo& callee = fns_[it->second];
        if (&callee == &fn)
            fail("прямая рекурсия '" + name +
                     "': param-ячейки общие, результат был бы неверен",
                 e->span);
        if (e->kids.size() - 1 != callee.param_addrs.size())
            fail("вызов '" + name + "': число аргументов не совпадает с объявлением",
                 e->span);
        for (size_t i = 0; i < callee.param_addrs.size(); ++i) {
            gen_expr(fn, e->kids[i + 1].get());
            emit_op32(OP_STORE_A, callee.param_addrs[i]);
        }
        e8(OP_CALL);
        e32(measure_ ? 0 : callee.entry_addr);
    }

    // ---------- операторы ----------
    void gen_stmt(FnInfo& fn, const Stmt* s) {
        if (!s) return;
        switch (s->kind) {
            case Stmt::Let:
            case Stmt::Const: {
                check_numeric_type(s->type.get(),
                                   "переменная '" + s->name + "'", s->span);
                uint32_t a = slot_for(fn, s->name);
                if (s->init) {
                    gen_expr(fn, s->init.get());
                } else {
                    emit_op32(OP_CONST, 0);
                }
                emit_op32(OP_STORE_A, a);
                return;
            }
            case Stmt::Return: {
                if (fn.is_entry) {
                    e8(OP_JMP);
                    entry_return_patches_.push_back(buf_.size());
                    e32(0);
                    return;
                }
                if (!s->kids.empty() && s->kids[0]) {
                    gen_expr(fn, s->kids[0].get());
                } else {
                    emit_op32(OP_CONST, 0);
                }
                e8(OP_RET);
                return;
            }
            case Stmt::If: {
                if (s->kids.empty()) fail("if без условия", s->span);
                gen_expr(fn, s->kids[0].get());
                e8(OP_JZ);
                size_t jz = buf_.size();
                e32(0);
                for (const auto& b : s->body) gen_stmt(fn, b.get());
                if (!s->else_body.empty()) {
                    e8(OP_JMP);
                    size_t jmp = buf_.size();
                    e32(0);
                    patch32(jz, abs_here());
                    for (const auto& b : s->else_body) gen_stmt(fn, b.get());
                    patch32(jmp, abs_here());
                } else {
                    patch32(jz, abs_here());
                }
                return;
            }
            case Stmt::While: {
                if (s->kids.empty()) fail("while без условия", s->span);
                uint32_t top = abs_here();
                gen_expr(fn, s->kids[0].get());
                e8(OP_JZ);
                size_t jz = buf_.size();
                e32(0);
                loops_.push_back(LoopInfo{top, {}});
                for (const auto& b : s->body) gen_stmt(fn, b.get());
                LoopInfo li = loops_.back();
                loops_.pop_back();
                e8(OP_JMP);
                e32(top);
                uint32_t end = abs_here();
                patch32(jz, end);
                for (size_t p : li.break_patches) patch32(p, end);
                return;
            }
            case Stmt::Loop: {
                uint32_t top = abs_here();
                loops_.push_back(LoopInfo{top, {}});
                for (const auto& b : s->body) gen_stmt(fn, b.get());
                LoopInfo li = loops_.back();
                loops_.pop_back();
                e8(OP_JMP);
                e32(top);
                uint32_t end = abs_here();
                for (size_t p : li.break_patches) patch32(p, end);
                return;
            }
            case Stmt::Break: {
                if (loops_.empty()) fail("break вне цикла", s->span);
                e8(OP_JMP);
                loops_.back().break_patches.push_back(buf_.size());
                e32(0);
                return;
            }
            case Stmt::Continue: {
                if (loops_.empty()) fail("continue вне цикла", s->span);
                e8(OP_JMP);
                e32(loops_.back().continue_target);
                return;
            }
            case Stmt::Block:
                for (const auto& b : s->body) gen_stmt(fn, b.get());
                return;
            case Stmt::ExprStmt:
                if (!s->kids.empty() && s->kids[0]) gen_expr(fn, s->kids[0].get());
                return;
            case Stmt::ForIn:
                fail("for-in в v1 (списки не поддержаны; диапазон — while)", s->span);
            case Stmt::Decide:
                fail("decide в v1", s->span);
            case Stmt::FnDecl:
                fail("вложенная функция '" + s->name + "'", s->span);
            case Stmt::StructDecl:
            case Stmt::EnumDecl:
            case Stmt::Import:
                return; // объявления типов тела не исполняют
            default:
                fail("оператор в v1", s->span);
        }
    }

    void emit_global_inits() {
        // Глобали инициализируются в префиксе entry: VM стартует с нулей,
        // порядок — как в исходниках.
        for (const auto& g : global_inits_) {
            if (!g.second) {
                emit_op32(OP_CONST, 0);
            } else {
                // выражение глобала может ссылаться только на глобалы —
                // подставляем фиктивную fn-обёртку через globals_
                gen_expr(fns_[0], g.second);
            }
            emit_op32(OP_STORE_A, globals_[g.first]);
        }
    }

    void emit_fn(FnInfo& fn) {
        fn.temps_live = 0;
        if (fn.is_entry) {
            entry_return_patches_.clear();
            emit_global_inits();
            if (fn.decl && fn.decl->block)
                for (const auto& b : fn.decl->block->body) gen_stmt(fn, b.get());
            uint32_t term_at = abs_here();
            for (size_t p : entry_return_patches_) patch32(p, term_at);
            entry_return_patches_.clear();
            e8(OP_TERM);
            return;
        }
        if (fn.decl && fn.decl->block)
            for (const auto& b : fn.decl->block->body) gen_stmt(fn, b.get());
        emit_op32(OP_CONST, 0); // fallthrough-возврат void
        e8(OP_RET);
    }

    std::string assemble(const std::string& body) {
        std::string out;
        out += "CTOS";
        auto le16 = [&](uint32_t v) {
            out.push_back((char)(v & 0xFF));
            out.push_back((char)((v >> 8) & 0xFF));
        };
        auto le32 = [&](uint32_t v) {
            for (int i = 0; i < 4; ++i) out.push_back((char)((v >> (8 * i)) & 0xFF));
        };
        le16(0x0101); // версия v1.1
        le16(0x01);   // цель ARM32 (как Python-стадия-0 по умолчанию)
        le32(kHeaderSize);
        le32(0xAAAAFFFFu);
        le32(crc32_ieee(body));
        out += body;
        return out;
    }

    // (имя, инициализатор) глобалов в порядке объявления — для префикса entry.
    std::vector<std::pair<std::string, const Expr*>> global_inits_;

    void collect2(const std::vector<const Stmt*>& roots) {
        for (const Stmt* root : roots) {
            if (!root) continue;
            for (const auto& stp : root->body) {
                const Stmt* s = stp.get();
                if (s && (s->kind == Stmt::Let || s->kind == Stmt::Const))
                    global_inits_.push_back({s->name, s->init.get()});
            }
        }
    }
};

} // namespace

bool generate_ctos(const std::vector<const Stmt*>& roots, DiagnosticEngine& dg,
                   std::string& out_bytes) {
    return CtosGen(dg).run(roots, out_bytes);
}

} // namespace kinii
