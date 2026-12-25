// Кодогенератор: AST -> C++20.
// Две простые гарантии: 1) мы выводим только то, что уже прошло семантику
// и оптимизацию; 2) если фича ещё не описана в бэкенде — честная ошибка K3001,
// а не «молча напечатаем что-то не то».

#include "kinii/codegen.h"
#include "kinii/ast.h"
#include "kinii/diagnostic.h"

#include <cstdio>
#include <functional>
#include <iostream>
#include <sstream>
#include <unordered_set>

namespace kinii {

namespace {

// Замечание: прелюдия сгенерирована в CodeGen::begin() по флагам использований
// (scan_features) — см. там. Здесь её нет, потому что «компилятор не добавляет
// от себя ни байта»: без вызовов print/len не попадает ни функция, ни хедер.

std::string cxx_escape(const std::string& s) {
    std::string r;
    for (unsigned char c : s) {
        switch (c) {
            case '"': r += "\\\""; break;
            case '\\': r += "\\\\"; break;
            case '\n': r += "\\n"; break;
            case '\t': r += "\\t"; break;
            case '\r': r += "\\r"; break;
            default: r += (char)c;
        }
    }
    return r;
}

std::string builtin_type(const std::string& n) {
    if (n == "u8") return "uint8_t";
    if (n == "u16") return "uint16_t";
    if (n == "u32") return "uint32_t";
    if (n == "u64") return "uint64_t";
    if (n == "i8") return "int8_t";
    if (n == "i16") return "int16_t";
    if (n == "i32") return "int32_t";
    if (n == "i64") return "int64_t";
    if (n == "bool") return "bool";
    if (n == "char") return "char"; // L-2 (builtin_type ниже отличает от имён структур)
    if (n == "string") return "std::string";
    if (n == "ptr") return "void*";
    if (n == "v_word") return "uint64_t";
    if (n == "v_addr") return "void*";
    return ""; // пусто = не встроенный тип (имя структуры)
}

std::string join_comma(const std::vector<std::string>& v) {
    std::string r;
    for (size_t i = 0; i < v.size(); ++i) {
        if (i) r += ", ";
        r += v[i];
    }
    return r;
}

// Точка-путь вида "console.print" или "sys.time.now"; пусто, если выражение
// не состоит из одних идентификаторов через точку.
std::string dotted_path(const Expr* e) {
    if (!e) return "";
    if (e->kind == Expr::Ident) return e->text;
    if (e->kind == Expr::Member && e->kids[0]) {
        std::string base = dotted_path(e->kids[0].get());
        if (base.empty()) return "";
        return base + "." + e->field;
    }
    return "";
}


// F-7.1/G-7: имена KINII в C++ экранируются равномерным префиксом kn__
// (cpp_name). Список ключевых слов C++20 сохранён справочно: исходный
// замысел F-7 был префиксить только ключи, но равномерный вариант также
// закрывает коллизию «class» vs «kn__class» и не зависит от версии C++.
// Диагностики пользователю префикс не видит: в сообщениях — исходные имена.
[[maybe_unused]] bool is_cpp_keyword(const std::string& n) {
    static const std::unordered_set<std::string> kws = {
        "alignas","alignof","and","and_eq","asm","auto","bitand","bitor",
        "bool","break","case","catch","char","char8_t","char16_t","char32_t",
        "class","compl","concept","const","consteval","constexpr","constinit",
        "continue","co_await","co_return","co_yield","decltype","default",
        "delete","do","double","dynamic_cast","else","enum","explicit",
        "export","extern","false","float","for","friend","goto","if",
        "inline","int","long","mutable","namespace","new","noexcept","not",
        "not_eq","nullptr","operator","or","or_eq","private","protected",
        "public","register","reinterpret_cast","requires","return","short",
        "signed","sizeof","static","static_assert","static_cast","struct",
        "switch","template","this","thread_local","throw","true","try",
        "typedef","typeid","typename","union","unsigned","using","virtual",
        "void","volatile","wchar_t","while","xor","xor_eq"};
    return kws.count(n) != 0;
}

std::string cpp_name(const std::string& n) {
    return "kn__" + n;
}

} // namespace

CodeGen::CodeGen(DiagnosticEngine& dg, std::ostream& os) : dg_(dg), os_(os) {}

void CodeGen::error_unsupported(const char* code, const std::string& what, const Span& sp) {
    saw_error_ = true;
    dg_.error(code, what, sp)
        .hint("эта конструкция ещё не переведена в C++ бэкендом")
        .emit();
}

void CodeGen::out_indent() {
    for (int i = 0; i < ind_; ++i) os_ << "    ";
}

void CodeGen::trace_line(const Span& sp) {
    // G-10: над сгенерированным блоком — откуда он взялся в исходном KINII.
    const std::string& path = dg_.file_path(sp.file);
    line("// " + path + ":" + std::to_string(sp.begin.line) + " (KINII)");
}

void CodeGen::line(const std::string& text) {
    if (text.empty()) {
        os_ << "\n";
        return;
    }
    out_indent();
    os_ << text << "\n";
}

// ---------- «компилятор не добавляет ни байта» ----------
// Прелюдия печатается ТОЛЬКО из того, что реально используется в проекте:
// runtime-функция без вызова не проходит, хедер без виновника не обходится.
// Мёртвый код не включён, скрытого рантайма нет.

// Скан использований: вызовы, строковые литералы, типы, узлы/изоляты.
//
// ВАЖНО: это « shotgun-сканер» — он отмечает флаг чуть щедрее, чем мог бы
// (например, len("abc") включает <string>), но никогда не обманывает наоборот:
// если флага нет — значит, использование точно не встретится в коде.

void CodeGen::scan_features(const Stmt* root) {
    if (!root) return;

    // Freestanding: всё, что требует кучу или потоки, — честная K3001.
    auto forbid_fs = [&](const std::string& what, const Span& sp) {
        saw_error_ = true;
        dg_.error("K3001",
                  "в freestanding-режиме (без CRT и libstdc++) недоступно: "
                      + what,
                  sp)
            .hint("там пока нет своей кучи — используйте числа, структуры "
                  "и массивы фикс. длины; обычный билд без --freestanding "
                  "поддерживает всё")
            .emit();
    };

    // N-3: глобали fs инициализируются в BSS без CRT — kn::string/vector
    // с инициализаторами там молча пустые; честно запрещаем именно их.
    if (freestanding_) {
        for (const auto& stp : root->body) {
            const Stmt* gs = stp.get();
            if (gs && (gs->kind == Stmt::Let || gs->kind == Stmt::Const) &&
                gs->init &&
                (gs->init->kind == Expr::ListLit || gs->init->kind == Expr::Str))
                forbid_fs("глобальный инициализатор-строка/список: в freestanding "
                          "нет CRT-инициализации — создайте значение в app_entry",
                          gs->span);
        }
    }

    std::function<void(const TypeExpr*)> walk_type = [&](const TypeExpr* t) {
        if (!t) return;
        switch (t->kind) {
            case TypeExpr::Named:
                if (t->name == "f32" || t->name == "f64") {
                    if (freestanding_)
                        forbid_fs("плавающая точка (" + t->name + ") — в freestanding v1 нет FPU-математики", t->span);
                }
                if (t->name == "string") {
                    need_string_ = true;
                    need_panic_ = true; // N-3: bump-куча паникует при переполнении
                }
                break;
            case TypeExpr::List:
                need_vector_ = true;
                need_panic_ = true; // N-3: bump-куча
                walk_type(t->elem.get());
                break;
            case TypeExpr::Map:
                need_map_ = true;
                if (freestanding_)
                    forbid_fs("словари (map<K, V>) — нужна своя куча", t->span);
                walk_type(t->elem.get());
                walk_type(t->val.get());
                break;
            case TypeExpr::Array:
                need_array_ = true;
                walk_type(t->elem.get());
                break;
            case TypeExpr::Cell:
                walk_type(t->elem.get());
                break;
            case TypeExpr::Channel: // L-12
                need_channel_ = true;
                need_panic_ = true; // channel<T> внутри зовёт panic_msg
                if (freestanding_)
                    forbid_fs("каналы channel<T> — нужен std::mutex из libstdc++", t->span);
                walk_type(t->elem.get());
                break;
            case TypeExpr::Fn: // L-5
                need_functional_ = true;
                if (freestanding_)
                    forbid_fs("лямбды и типы функций (std::function) — нужна куча libstdc++", t->span);
                for (const auto& pt : t->params) walk_type(pt.get());
                walk_type(t->elem.get());
                break;
            default: break;
        }
    };

    std::function<void(const Stmt*)> walk_stmt; // объявлен раньше walk_expr (L-5)
    std::function<void(const Expr*)> walk_expr = [&](const Expr* e) {
        if (!e) return;
        if (e->kind == Expr::Str) {
            need_string_ = true; // N-3: kn::string на bump-куче
            need_panic_ = true;
        }
        if (e->kind == Expr::Num && freestanding_ &&
            e->text.find('.') != std::string::npos)
            forbid_fs("плавающая точка (литерал " + e->text + ")", e->span);
        if (e->kind == Expr::Index && e->map_read_checked) {
            need_map_at_ = true;  // S-5.2: kn::map_at + panic + text_of(ключ)
            need_panic_ = true;
            need_string_ = true;
        }
        // G-1: литералы без явного типа тоже требуют заголовки в прелюдии.
        if (e->kind == Expr::ListLit || e->kind == Expr::Comprehension) {
            need_vector_ = true;
            if (freestanding_) need_panic_ = true; // N-3: bump
        }
        if (e->kind == Expr::MapLit) need_map_ = true;
        // keys()/values() возвращают list — <vector> нужен и без литералов
        // (чейнинг gm().keys() без единой list-переменной иначе не собирается).
        if (e->kind == Expr::Call && !e->kids.empty() && e->kids[0] &&
            e->kids[0]->kind == Expr::Member &&
            (e->kids[0]->field == "keys" ||
             e->kids[0]->field == "values"))
            need_vector_ = true;
        if (e->kind == Expr::MapLit && freestanding_) {
            forbid_fs("словарь-литерал (map<K, V>) — своя куча в CtOs появится "
                      "отдельно", e->span);
        }
        if (e->kind == Expr::Lambda) { // L-5: тело — обычные инструкции
            need_functional_ = true;
            if (freestanding_)
                forbid_fs("лямбды и типы функций (std::function) — нужна куча libstdc++", e->span);
            for (const auto& pr : e->params) walk_type(pr.type.get());
            walk_type(e->ret_type.get());
            for (const auto& bs : e->body) walk_stmt(bs.get());
            return;
        }
        if (e->kind == Expr::Call && !e->kids.empty() &&
            e->kids[0]) {
            std::string callee_path =
                dotted_path(e->kids[0].get());
            if (e->kids[0]->kind == Expr::Ident)
                callee_path = e->kids[0]->text;
            else if (e->kids[0]->kind == Expr::Member) {
                std::string base = dotted_path(e->kids[0]->kids[0].get());
                if (!base.empty())
                    callee_path = base + "." + e->kids[0]->field;
            }
            if (callee_path == "print" || callee_path == "console.print") {
                need_print_ = true;
                // G-1: прелюдия print строит std::string — заголовок нужен
                // всегда, даже если в программе нет ни одного литерала.
                need_string_ = true;
            }
            else if (callee_path == "len")
                need_len_ = true;
            else if (callee_path == "write")
                need_write_ = true; // S-10.2
            else if (callee_path == "panic") {
                need_panic_ = true;
                need_string_ = true;
            } // S-9.2
            else if (callee_path == "to_int") {
                need_to_int_ = true;
                need_panic_ = true;
                need_string_ = true;
            } // S-3.3
            else if (callee_path == "to_string") {
                need_to_string_ = true;
                need_string_ = true;
            } // S-3.4
            else if (callee_path == "min" || callee_path == "max" ||
                     callee_path == "abs")
                need_math_ = true; // S-7.1
            else if (callee_path == "pow_int") {
                need_math_ = true;
                need_panic_ = true;
            } // S-7.2
            else if (e->kids[0]->kind == Expr::Member &&
                     e->kids[0]->field == "len")
                need_len_ = true; // L-7: "abc".len(), mk().len() и т.п.
            else if (callee_path == "console.read_input" ||
                     callee_path == "console.read_line") {
                need_read_ = true;
                need_string_ = true; // read_line возвращает std::string
                if (freestanding_)
                    forbid_fs("чтение ввода (console.read_*) — без libc; "
                              "сделаем после своей кучи", e->span);
            } else if (callee_path == "sys.exit")
                need_exit_ = true;
            else if (callee_path == "sys.time.now")
                need_time_ = true;
            else if (callee_path == "sys.rnd.next")
                need_rnd_ = true;
            else if (callee_path == "sys.args") {
                need_args_ = true;
                need_vector_ = true;
                need_string_ = true;
                if (freestanding_)
                    forbid_fs("sys.args() — в freestanding у программы нет "
                              "аргументов командной строки",
                              e->span);
            } // S-1
            else if (callee_path == "sys.sleep")
                need_sleep_ = true; // S-8.1 (в freestanding — Sleep из kernel32)
            else if (callee_path == "sys.call" || callee_path == "sys.stream_set" ||
                     callee_path == "sys.stream_word" || callee_path == "sys.eof") {
                need_panic_ = true; // ST-2.4: panic-заглушки в cpp; в ctos-bc — настоящие вызовы
                if (freestanding_)
                    forbid_fs("VM-сисколлы sys.call/sys.stream_* — они только в бэкенде ctos-bc (VM MiniOS)",
                              e->span);
            }
            else if (callee_path == "sys.fs.read" || callee_path == "sys.fs.write" ||
                     callee_path == "sys.fs.append" || callee_path == "sys.fs.exists") {
                need_fs_ = true;
                need_string_ = true;
                if (freestanding_)
                    forbid_fs("файлы (sys.fs.*) — нужен CRT (fstream); "
                              "в freestanding честно нет",
                              e->span);
            } // S-2
            else if (callee_path == "console.read_int") {
                need_read_int_ = true;
                need_read_ = true;
                need_to_int_ = true;
                need_panic_ = true;
                need_string_ = true;
                if (freestanding_)
                    forbid_fs("console.read_int — без libc; сделаем после "
                              "своей кучи",
                              e->span);
            } // S-6.1
            // S-3/S-4: методы строк/списков по имени (тип базы проверяет sema).
            if (e->kids[0]->kind == Expr::Member) {
                const std::string& mf = e->kids[0]->field;
                if (mf == "contains" || mf == "starts_with" || mf == "ends_with" ||
                    mf == "trim" || mf == "replace" || mf == "split") {
                    need_str_methods_ = true;
                    need_string_ = true;
                }
                if (mf == "push" || mf == "pop" || mf == "clear" || mf == "sort" ||
                    mf == "join" || mf == "contains") {
                    need_list_methods_ = true;
                    need_vector_ = true;
                    if (mf == "pop") need_panic_ = true; // pop() на пустом — panic
                    if (mf == "join") need_string_ = true;
                }
            }
        }
        for (const auto& k : e->kids) walk_expr(k.get());
    };

    walk_stmt = [&](const Stmt* s) {
        if (!s) return;
        walk_type(s->type.get());
        walk_type(s->ret.get());
        for (const auto& p : s->params) walk_type(p.type.get());
        for (const auto& f : s->fields) walk_type(f.type.get());
        walk_expr(s->init.get());
        for (const auto& k : s->kids) walk_expr(k.get());
        for (const auto& b : s->body) walk_stmt(b.get());
        for (const auto& b : s->else_body) walk_stmt(b.get());
        for (const auto& c : s->cases) walk_expr(c.value.get());
        if (s->block) walk_stmt(s->block.get());
        if (s->kind == Stmt::NodeDecl || s->kind == Stmt::IsolateDecl) {
            need_thread_ = true;
            if (freestanding_)
                forbid_fs("node/isolate (потоки) — без libc; сделаем после "
                          "своей кучи", s->span);
        }
    };
    walk_stmt(root);
}

void CodeGen::begin() {
    os_ << "// Сгенерировано kinic из KINII v3 — является выходом компилятора.\n";
    os_ << "// Правки вручную потеряются: следующий запуск перезапишет файл.\n";
    os_ << "// Прелюдия подключает только то, что реально использовано: мёртвый код\n";
    os_ << "// и неиспользованные хедеры в бинарник не попадают.\n";
    if (freestanding_) {
        if (fs_linux_) {
            // N-4: Linux без libc — сырые syscall'ы x86_64, вход _start.
            os_ << R"RT(#include <cstdint>
#include <initializer_list>

// freestanding Linux: без CRT и libc. Только syscall'ы ядра:
// write(1) — печать, exit(60) — завершение, clock_gettime(228) — время,
// nanosleep(35) — сон. Точка входа — _start ниже (нет CRT-инициализации).
static inline long kn_sys3(long nr, long a, long b, long c) {
    long ret;
    __asm__ volatile ("syscall" : "=a"(ret)
                      : "a"(nr), "D"(a), "S"(b), "d"(c)
                      : "rcx", "r11", "memory");
    return ret;
}
[[noreturn]] static inline void kn_sys_exit(int code) {
    kn_sys3(60, code, 0, 0); // exit
    __builtin_unreachable();
}
extern "C" int main(void);
// asm-_start, а не C++: ядро при входе даёт rsp, кратный 16, а компилятор
// для обычной функции ждёт rsp%16==8 — C++-обёртка ломала выравнивание
// (movaps в main падали с SIGSEGV). and $-16 выравнивает перед call.
__asm__(".global _start\n"
        ".type _start,@function\n"
        "_start:\n"
        "\tand $-16, %rsp\n"
        "\tcall main\n"
        "\tmov %eax, %edi\n"
        "\tmov $60, %eax\n"
        "\tsyscall\n");

namespace kn {
inline void kn_write(const char* s, uint32_t n) {
    kn_sys3(1, 1, (long)s, (long)n); // write(STDOUT_FILENO=1, ...)
}
)RT";
        } else {
        os_ << R"RT(#include <cstdint>
#include <initializer_list>

// freestanding: только kernel32. Без CRT, без libstdc++, без <type_traits> —
// печать честно на перегрузках, знак числа — runtime-проверкой (для
// беззнаковых типов ветка мёртвая и выкидывается компилятором).
// Зависимость: kernel32.dll (есть всегда).
extern "C" {
void ExitProcess(uint32_t code);
void* GetStdHandle(int32_t which);
int WriteFile(void* handle, const void* data, uint32_t bytes,
              uint32_t* written, void* overlapped);
void GetSystemTimeAsFileTime(uint64_t* out);
uint64_t GetTickCount64(void);
void Sleep(uint32_t ms);
}
extern "C" int main(void);
// gcc в MinGW вставляет в main вызов __main (инициализация конструкторов);
// в freestanding их нет — честная пустышка.
extern "C" void __main() {}

extern "C" void _start() {
    ExitProcess((uint32_t)main());
}

namespace kn {
inline void* std_out() { return GetStdHandle(-11 /*STD_OUTPUT_HANDLE*/); }

inline void kn_write(const char* s, uint32_t n) {
    uint32_t w = 0;
    WriteFile(std_out(), s, n, &w, nullptr);
}
)RT";
        }
        // Общий хвост обоих flavour'ов: kn_lit/kn_num/kn_one/print.
        os_ << R"RT(inline void kn_lit(const char* s) {
    uint32_t n = 0;
    while (s[n]) ++n;
    kn_write(s, n);
}
template <class T>
inline void kn_num(T v) {
    char tmp[24];
    int i = 0;
    if (v < 0) {                       // честно: беззнаковым не зайдёт
        tmp[i++] = '-';
        uint64_t u = (uint64_t)(-(v + 1)) + 1;   // безопасно для самого младшего
        do { tmp[i++] = char('0' + u % 10); u /= 10; } while (u);
    } else {
        uint64_t u = (uint64_t)v;
        do { tmp[i++] = char('0' + u % 10); u /= 10; } while (u);
    }
    while (i) kn_write(&tmp[--i], 1);
}
// одно значение — один вызов: перегрузки вместо constexpr-if
inline void kn_one(const char* v) { kn_lit(v); }
inline void kn_one(bool v) { kn_write(v ? "1" : "0", 1); }
inline void kn_one(unsigned char v) { kn_num<int>((int)v); }
inline void kn_one(signed char v) { kn_num<int>((int)v); }
inline void kn_one(short v) { kn_num(v); }
inline void kn_one(unsigned short v) { kn_num(v); }
inline void kn_one(int v) { kn_num(v); }
inline void kn_one(unsigned int v) { kn_num(v); }
inline void kn_one(long v) { kn_num(v); }
inline void kn_one(unsigned long v) { kn_num(v); }
inline void kn_one(long long v) { kn_num(v); }
inline void kn_one(unsigned long long v) { kn_num(v); }
)RT";
        // N-3: bump-куча + kn::string + kn::vector (freestanding v1).
        if (need_string_ || need_vector_) {
            os_ << R"RT(
// bump-аллокатор: статическая куча kn_heap (64 КиБ), освобождения нет —
// утечка при росте коллекций на этой модели осознанная и честная.
static unsigned char kn_heap[65536];
static unsigned long kn_heap_pos = 0;
[[noreturn]] void panic_msg(const char* m); // определение — ниже по need_panic_
inline void* kn_bump_alloc(unsigned long n, unsigned long align) {
    unsigned long p = (kn_heap_pos + align - 1) & ~(align - 1);
    if (p + n > sizeof(kn_heap))
        panic_msg("freestanding: bump-куча исчерпана (64 КиБ)");
    kn_heap_pos = p + n;
    return kn_heap + p;
}
inline unsigned long kn_len_of(const char* s) {
    unsigned long n = 0;
    while (s && s[n]) ++n;
    return n;
}
// kn::string: SSO до 15 символов; длинные — на bump-куче.
// Нулевая (BSS) инициализация безопасна: ptr_==nullptr трактуется как SSO-буфер.
struct string {
    static constexpr unsigned long SSO = 15;
    char buf_[16];
    char* ptr_ = nullptr;
    unsigned long size_ = 0;
    char* raw() { return ptr_ ? ptr_ : buf_; }
    const char* raw() const { return ptr_ ? ptr_ : buf_; }
    string() { ptr_ = buf_; buf_[0] = 0; }
    string(const char* s) { assign(s, kn_len_of(s)); }
    string(const char* s, unsigned long n) { assign(s, n); }
    string(const string& o) { assign(o.raw(), o.size_); }
    string& operator=(const string& o) {
        if (this != &o) assign(o.raw(), o.size_);
        return *this;
    }
    string& operator=(const char* s) { assign(s, kn_len_of(s)); return *this; }
    void assign(const char* s, unsigned long n) {
        if (n > SSO) ptr_ = (char*)kn_bump_alloc(n + 1, 16);
        else ptr_ = buf_;
        for (unsigned long i = 0; i < n; ++i) ptr_[i] = s[i];
        ptr_[n] = 0;
        size_ = n;
    }
    unsigned long size() const { return size_; }
    unsigned long length() const { return size_; }
    bool empty() const { return size_ == 0; }
    const char* c_str() const { return raw(); }
    const char* data() const { return raw(); }
    char& operator[](unsigned long i) { return raw()[i]; }
    char operator[](unsigned long i) const { return raw()[i]; }
    char* begin() { return raw(); }
    char* end() { return raw() + size_; }
    const char* begin() const { return raw(); }
    const char* end() const { return raw() + size_; }
    void push_back(char c) {
        if (!ptr_) ptr_ = buf_;
        if (ptr_ == buf_ && size_ < SSO) {
            ptr_[size_++] = c;
            ptr_[size_] = 0;
            return;
        }
        char* np = (char*)kn_bump_alloc(size_ + 2, 16);
        for (unsigned long i = 0; i < size_; ++i) np[i] = ptr_[i];
        np[size_] = c;
        np[size_ + 1] = 0;
        ptr_ = np;
        ++size_;
    }
    void clear() { size_ = 0; raw()[0] = 0; }
    string substr(unsigned long pos, unsigned long n) const {
        if (pos > size_) return string();
        if (pos + n > size_) n = size_ - pos;
        return string(raw() + pos, n);
    }
    string& operator+=(char c) { push_back(c); return *this; }
    string& operator+=(const char* s) {
        for (unsigned long i = 0; s && s[i]; ++i) push_back(s[i]);
        return *this;
    }
    string& operator+=(const string& o) {
        for (unsigned long i = 0; i < o.size_; ++i) push_back(o.raw()[i]);
        return *this;
    }
    bool starts_with(const char* s) const {
        unsigned long n = kn_len_of(s);
        if (n > size_) return false;
        const char* r = raw();
        for (unsigned long i = 0; i < n; ++i) if (r[i] != s[i]) return false;
        return true;
    }
    bool starts_with(const string& o) const { return starts_with(o.raw()); }
    bool ends_with(const char* s) const {
        unsigned long n = kn_len_of(s);
        if (n > size_) return false;
        const char* r = raw() + (size_ - n);
        for (unsigned long i = 0; i < n; ++i) if (r[i] != s[i]) return false;
        return true;
    }
    bool ends_with(const string& o) const { return ends_with(o.raw()); }
};
inline bool operator==(const string& a, const string& b) {
    if (a.size_ != b.size_) return false;
    const char* x = a.raw();
    const char* y = b.raw();
    for (unsigned long i = 0; i < a.size_; ++i) if (x[i] != y[i]) return false;
    return true;
}
inline bool operator!=(const string& a, const string& b) { return !(a == b); }
inline bool operator==(const string& a, const char* b) { return a == string(b); }
inline bool operator==(const char* a, const string& b) { return string(a) == b; }
inline bool operator!=(const string& a, const char* b) { return !(a == b); }
inline bool operator!=(const char* a, const string& b) { return !(a == b); }
inline bool operator<(const string& a, const string& b) {
    unsigned long n = a.size_ < b.size_ ? a.size_ : b.size_;
    const char* x = a.raw();
    const char* y = b.raw();
    for (unsigned long i = 0; i < n; ++i) {
        unsigned char cx = (unsigned char)x[i], cy = (unsigned char)y[i];
        if (cx != cy) return cx < cy;
    }
    return a.size_ < b.size_;
}
inline string operator+(const string& a, const string& b) { string r(a); r += b; return r; }
inline string operator+(const string& a, const char* b) { string r(a); r += b; return r; }
inline string operator+(const char* a, const string& b) { string r(a); r += b; return r; }
template <class T>
struct vector {
    T* data_ = nullptr;
    unsigned long size_ = 0;
    unsigned long cap_ = 0;
    vector() = default;
    vector(const vector& o) {
        reserve(o.size_);
        for (unsigned long i = 0; i < o.size_; ++i) push_back(o.data_[i]);
    }
    vector& operator=(const vector& o) {
        if (this != &o) {
            size_ = 0;
            reserve(o.size_);
            for (unsigned long i = 0; i < o.size_; ++i) push_back(o.data_[i]);
        }
        return *this;
    }
    vector(std::initializer_list<T> il) {
        reserve((unsigned long)il.size());
        for (const T& x : il) push_back(x);
    }
    void reserve(unsigned long n) {
        if (n <= cap_) return;
        T* nd = (T*)kn_bump_alloc(n * sizeof(T), alignof(T));
        for (unsigned long i = 0; i < size_; ++i) nd[i] = data_[i];
        data_ = nd;
        cap_ = n;
    }
    void push_back(const T& v) {
        if (size_ == cap_) reserve(cap_ ? cap_ * 2 : 4);
        data_[size_++] = v;
    }
    void pop_back() { if (size_) --size_; }
    T& back() { return data_[size_ - 1]; }
    const T& back() const { return data_[size_ - 1]; }
    void clear() { size_ = 0; }
    unsigned long size() const { return size_; }
    bool empty() const { return size_ == 0; }
    T& operator[](unsigned long i) { return data_[i]; }
    T operator[](unsigned long i) const { return data_[i]; }
    T* begin() { return data_; }
    T* end() { return data_ + size_; }
    const T* begin() const { return data_; }
    const T* end() const { return data_ + size_; }
};
template <class C>
inline unsigned long len(const C& c) { return (unsigned long)c.size(); }
inline string text_of(const string& v) { return v; }
inline string text_of(const char* v) { return string(v); }
inline string text_of(bool v) { return string(v ? "1" : "0"); }
template <class T>
inline string text_of(const T& v) {
    char tmp[24];
    int i = 0;
    if (v < 0) {
        tmp[i++] = '-';
        unsigned long long u = (unsigned long long)(-(v + 1)) + 1;
        do { tmp[i++] = char('0' + u % 10); u /= 10; } while (u);
    } else {
        unsigned long long u = (unsigned long long)v;
        do { tmp[i++] = char('0' + u % 10); u /= 10; } while (u);
    }
    string r;
    while (i) r.push_back(tmp[--i]);
    return r;
}
template <class T>
inline string to_string(const T& v) { return text_of(v); }
inline void kn_one(const string& v) { kn_write(v.c_str(), (uint32_t)v.size()); }
)RT";
        }
        if (need_str_methods_) {
            os_ << R"RT(
inline string str_trim(const string& s) {
    unsigned long b = 0, e = s.size_;
    auto sp = [](char c) { return c == ' ' || c == '\t' || c == '\n' || c == '\r'; };
    const char* r = s.raw();
    while (b < e && sp(r[b])) ++b;
    while (e > b && sp(r[e - 1])) --e;
    return string(r + b, e - b);
}
inline bool contains(const string& s, const string& sub) {
    if (sub.size_ == 0) return true;
    if (sub.size_ > s.size_) return false;
    const char* r = s.raw();
    const char* q = sub.raw();
    for (unsigned long i = 0; i + sub.size_ <= s.size_; ++i) {
        bool m = true;
        for (unsigned long j = 0; j < sub.size_; ++j)
            if (r[i + j] != q[j]) { m = false; break; }
        if (m) return true;
    }
    return false;
}
inline string str_replace(const string& s, const string& from, const string& to) {
    if (from.empty()) return s;
    string r;
    const char* src = s.raw();
    unsigned long i = 0;
    while (i < s.size_) {
        bool m = i + from.size_ <= s.size_;
        for (unsigned long j = 0; m && j < from.size_; ++j)
            if (src[i + j] != from.raw()[j]) m = false;
        if (m) { r += to; i += from.size_; }
        else r.push_back(src[i++]);
    }
    return r;
}
inline vector<string> str_split(const string& s, const string& sep) {
    vector<string> out;
    if (sep.empty()) { out.push_back(s); return out; }
    const char* r = s.raw();
    unsigned long start = 0, i = 0;
    while (i + sep.size_ <= s.size_) {
        bool m = true;
        for (unsigned long j = 0; j < sep.size_; ++j)
            if (r[i + j] != sep.raw()[j]) { m = false; break; }
        if (m) {
            out.push_back(string(r + start, i - start));
            i += sep.size_;
            start = i;
        } else ++i;
    }
    out.push_back(string(r + start, s.size_ - start));
    return out;
}
)RT";
        }
        if (need_list_methods_) {
            os_ << R"RT(
template <class T>
inline bool contains(const vector<T>& v, const T& x) {
    for (unsigned long i = 0; i < v.size_; ++i) if (v.data_[i] == x) return true;
    return false;
}
inline string join_strings(const vector<string>& v, const string& sep) {
    string r;
    for (unsigned long i = 0; i < v.size_; ++i) {
        if (i) r += sep;
        r += v.data_[i];
    }
    return r;
}
template <class T>
inline string join_strings(const vector<T>& v, const string& sep) {
    string r;
    for (unsigned long i = 0; i < v.size_; ++i) {
        if (i) r += sep;
        r += text_of(v.data_[i]);
    }
    return r;
}
)RT";
        }
        if (need_map_) {
            // L-7: contains() на результате вызова с map-базой идёт через
            // общий S-3-диспетчер kn::contains — overload для unordered_map.
            os_ << R"RT(
template <class K, class V>
inline bool contains(const std::unordered_map<K, V>& m, const K& k) {
    return m.count(k) > 0;
}
)RT";
        }
        os_ << R"RT(
// print печатает аргументы подряд и переводит строку (как всегда).
template <class... A>
void print(const A&... a) {
    ((kn_one(a), 0), ...);
    kn_write("\n", 1);
}
)RT";
        // freestanding: все замены — только kernel32, без libc/кучи.
        if (need_exit_) {
            if (fs_linux_) {
                os_ << R"RT([[noreturn]] inline void sys_exit(uint64_t code) {
    kn_sys_exit((int)code);
}
)RT";
            } else {
            os_ << R"RT([[noreturn]] inline void sys_exit(uint64_t code) {
    ExitProcess((uint32_t)code);
}
)RT";
            }
        }
        if (need_panic_) {
            // freestanding: std::string нет — panic принимает const char*.
            if (fs_linux_) {
                os_ << R"RT([[noreturn]] inline void panic_msg(const char* m) {
    kn_sys3(1, 2, (long)"panic: ", 7); // write(STDERR_FILENO=2, ...)
    uint32_t len = 0;
    while (m && m[len]) ++len;
    kn_sys3(1, 2, (long)m, (long)len);
    kn_sys3(1, 2, (long)"\n", 1);
    kn_sys_exit(1);
}
)RT";
            } else {
            os_ << R"RT([[noreturn]] inline void panic_msg(const char* m) {
    void* h = GetStdHandle(-12 /*STD_ERROR_HANDLE*/);
    uint32_t w = 0;
    WriteFile(h, "panic: ", 7, &w, nullptr);
    uint32_t len = 0;
    while (m && m[len]) ++len;
    WriteFile(h, m, len, &w, nullptr);
    WriteFile(h, "\n", 1, &w, nullptr);
    ExitProcess(1);
}
)RT";
            }
        }
        if (need_sleep_) {
            if (fs_linux_) {
                os_ << R"RT(inline void sys_sleep(uint64_t ms) {
    struct timespec_t { long tv_sec; long tv_nsec; };
    timespec_t ts{(long)(ms / 1000), (long)((ms % 1000) * 1000000UL)};
    kn_sys3(35, (long)&ts, 0, 0); // nanosleep
}
)RT";
            } else {
            os_ << R"RT(inline void sys_sleep(uint64_t ms) {
    Sleep((uint32_t)ms);
}
)RT";
            }
        }
        if (need_time_) {
            if (fs_linux_) {
                os_ << R"RT(inline uint64_t time_now_ms() {
    struct timespec_t { long tv_sec; long tv_nsec; };
    timespec_t ts{0, 0};
    kn_sys3(228, 0, (long)&ts, 0); // clock_gettime(CLOCK_REALTIME=0, ...)
    return (uint64_t)ts.tv_sec * 1000ULL + (uint64_t)(ts.tv_nsec / 1000000L);
}
)RT";
            } else {
            os_ << R"RT(inline uint64_t time_now_ms() {
    // FILETIME — 100-нс тики с 1601-01-01 UTC; сдвиг эпохи вычтен честно.
    uint64_t ft = 0;
    GetSystemTimeAsFileTime(&ft);
    return (ft - 116444736000000000ULL) / 10000;
}
)RT";
            }
        }
        if (need_rnd_) {
            if (fs_linux_) {
                os_ << R"RT(inline uint64_t rnd_next(uint64_t limit) {
    // xorshift64: сид — clock_gettime напрямую (time_now_ms может отсутствовать).
    static uint64_t st = 0;
    if (st == 0) {
        struct timespec_t { long tv_sec; long tv_nsec; };
        timespec_t ts{0, 0};
        kn_sys3(228, 0, (long)&ts, 0);
        st = ((uint64_t)ts.tv_sec * 1000000000ULL + (uint64_t)ts.tv_nsec
              ^ 0x9E3779B97F4A7C15ULL) | 0xB5297A4DC58B56F7ULL;
    }
    st ^= st >> 12; st ^= st << 25; st ^= st >> 27;
    return (uint64_t)(((unsigned __int128)st * limit) >> 64);
}
)RT";
            } else {
            os_ << R"RT(inline uint64_t rnd_next(uint64_t limit) {
    // xorshift64 (Г. Марсалья): без libc и без <random>. Нулевое состояние
    // честно исключено (нули зациклены): сид — GetTickCount64, подмешанный
    // константой золотого сечения, плюс |1.
    static uint64_t st = 0;
    if (st == 0)
        st = ((GetTickCount64() ^ 0x9E3779B97F4A7C15ULL) | 0xB5297A4DC58B56F7ULL);
    st ^= st >> 12; st ^= st << 25; st ^= st >> 27;
    // честный равномерный отдача: старшие биты 128-битного произведения,
    // смещения модуля нет.
    return (uint64_t)(((unsigned __int128)st * limit) >> 64);
}
)RT";
            }
        }
        if (need_math_) {
            os_ << R"RT(template <class T>
T kn_min(const T& a, const T& b) { return b < a ? b : a; }
template <class T>
T kn_max(const T& a, const T& b) { return a < b ? b : a; }
template <class T>
T kn_abs(const T& v) { return v < T(0) ? T(-v) : v; }
template <class T>
T kn_pow_int(const T& base, int64_t exp) {
    if (exp < 0) panic_msg("pow_int: отрицательный показатель степени");
    T r = T(1);
    T b = base;
    int64_t e = exp;
    while (e > 0) {
        if (e & 1) r = T(r * b);
        e >>= 1;
        if (e) b = T(b * b);
    }
    return r;
}
)RT";
        }
        os_ << "} // namespace kn\n";
        // N-3: алиасы — сгенерированный пользовательский код пишет std::string/vector.
        if (need_string_)
            os_ << "namespace std { using string = ::kn::string; }\n";
        if (need_vector_)
            os_ << "namespace std {\n"
                   "template <class T> using vector = ::kn::vector<T>;\n"
                   "template <class It> inline void sort(It b, It e) {\n"
                   "    for (It i = b + 1; i < e; ++i) { auto v = *i; It j = i;\n"
                   "        while (j > b && v < *(j - 1)) { *j = *(j - 1); --j; } *j = v; }\n"
                   "}\n"
                   "} // namespace std\n";
        return;
    }
    os_ << "#include <cstdint>\n";
    // text_of нужен не только print: panic/to_string/map_at печатают через него.
    bool need_text = need_print_ || need_write_ || need_to_string_ ||
                     need_to_int_ || need_panic_ || need_map_at_;
    if (need_string_) os_ << "#include <string>\n";
    if (need_vector_) os_ << "#include <vector>\n";
    if (need_array_) os_ << "#include <array>\n";
    if (need_functional_) os_ << "#include <functional>\n"; // L-5
    if (need_channel_) os_ << "#include <mutex>\n#include <condition_variable>\n#include <queue>\n"; // L-12
    if (need_map_) os_ << "#include <unordered_map>\n";
    if (need_thread_) os_ << "#include <thread>\n";
    if (need_exit_ || need_panic_) os_ << "#include <cstdlib>\n";
    // freestanding: <chrono>/<random> тянут libc и кучу — честные замены на kernel32.
    if (need_time_ && !freestanding_) os_ << "#include <chrono>\n";
    if (need_rnd_ && !freestanding_) os_ << "#include <random>\n";
    if (need_sleep_ && !freestanding_) os_ << "#include <thread>\n#include <chrono>\n";
    if (need_fs_) os_ << "#include <fstream>\n#include <sstream>\n#include <filesystem>\n";
    if (need_str_methods_ || need_list_methods_) os_ << "#include <algorithm>\n";

    // Честный фикс B-04: инклуды прелюдии обязаны лежать ДО namespace kn,
    // иначе они становятся kn::std и сборка держится на везении include-guard'ов
    // (проект с print/len/read_* без string/list/map честно не собирался).
    if (need_text) os_ << "#include <type_traits>\n";
    if (need_print_ || need_read_ || need_write_ || need_panic_)
        os_ << "#include <cstdio>\n";

    if (need_fs_) {
        // S-2.1: глобальная структура результата ФС-операций (поля — в sema).
        os_ << "struct kn__FsResult { bool kn__ok; std::string kn__text; std::string kn__err; };\n";
    }
    std::string rt = "namespace kn {\n";
    if (need_text) {
        rt += R"RT(template <class T>
std::string text_of(const T& v) {
    if constexpr (std::is_same_v<std::decay_t<T>, const char*>)
        return std::string(v);
    else if constexpr (std::is_same_v<std::decay_t<T>, bool>)
        return v ? "1" : "0";
    else if constexpr (std::is_same_v<std::decay_t<T>, char>)
        return std::string(1, v); // L-2: char печатается символом, не кодом
    else if constexpr (std::is_integral_v<T> && sizeof(T) == 1)
        return std::to_string((int)v);
    else if constexpr (std::is_integral_v<T>)
        return std::to_string(v);
    else
        return v;
}
)RT";
    }
    if (need_print_) {
        rt += R"RT(// print печатает аргументы подряд и переводит строку (как всегда).
template <class... A>
void print(const A&... a) {
    std::string out;
    ((out += text_of(a)), ...);
    out += '\n';
    fputs(out.c_str(), stdout);
}
)RT";
    }
    if (need_write_) {
        // S-10.2: write — печать без перевода строки (решение фазы S).
        rt += R"RT(template <class... A>
void write(const A&... a) {
    std::string out;
    ((out += text_of(a)), ...);
    fputs(out.c_str(), stdout);
}
)RT";
    }
    if (need_len_) {
        rt += R"RT(template <class C>
auto len(const C& c) -> decltype(c.size()) {
    return c.size();
}
)RT";
    }
    if (need_read_) {
        rt += R"RT(inline std::string read_line(const std::string& prompt = "") {
    if (!prompt.empty()) fputs(prompt.c_str(), stdout);
    std::string s;
    int c;
    while ((c = fgetc(stdin)) != EOF && c != '\n')
        s.push_back((char)c);
    return s;
}
)RT";
    }
    if (need_exit_) {
        if (freestanding_) {
            rt += R"RT([[noreturn]] inline void sys_exit(uint64_t code) {
    // freestanding: без libc честный выход — ExitProcess (kernel32).
    ExitProcess((uint32_t)code);
}
)RT";
        } else {
            rt += R"RT([[noreturn]] inline void sys_exit(uint64_t code) {
    std::exit((int)code);
}
)RT";
        }
    }
    if (need_time_) {
        if (freestanding_) {
            rt += R"RT(inline uint64_t time_now_ms() {
    // freestanding: FILETIME — 100-нансекундные тики с 1601-01-01 UTC.
    // Сдвиг эпохи честно вычтен: получаем миллисекунды с 1970-01-01.
    uint64_t ft = 0;
    GetSystemTimeAsFileTime(&ft);
    return (ft - 116444736000000000ULL) / 10000;
}
)RT";
        } else {
            rt += R"RT(inline uint64_t time_now_ms() {
    using namespace std::chrono;
    return (uint64_t)duration_cast<milliseconds>(
        system_clock::now().time_since_epoch()).count();
}
)RT";
        }
    }
    if (need_rnd_) {
        if (freestanding_) {
            rt += R"RT(inline uint64_t rnd_next(uint64_t limit) {
    // freestanding: xorshift64 (Г. Марсалья) — без libc и без <random>.
    // Нулевое состояние честно исключено (xorshift на нуле зациклен):
    // сид — GetTickCount64, смешанный константами золотого сечения.
    static uint64_t st = 0;
    if (st == 0)
        st = ((GetTickCount64() ^ 0x9E3779B97F4A7C15ULL)
              | 0xB5297A4DC58B56F7ULL);
    st ^= st >> 12; st ^= st << 25; st ^= st >> 27;
    // честный равномерный отдача: старшие биты 128-битного произведения
    // (умножение со взятием верхней половины — смещения нет).
    return (uint64_t)(((unsigned __int128)st * limit) >> 64);
}
)RT";
        } else {
            rt += R"RT(inline uint64_t rnd_next(uint64_t limit) {
    if (limit == 0) return 0;
    static std::mt19937_64 rng{ std::random_device{}() };
    std::uniform_int_distribution<uint64_t> d(0, limit - 1);
    return d(rng);
}
)RT";
        }
    }
    if (need_panic_) {
        rt += R"RT([[noreturn]] inline void panic_msg(const std::string& m) {
    std::fprintf(stderr, "panic: %s\n", m.c_str());
    std::exit(1);
}
)RT";
    }
    if (need_channel_) { // L-12: потокобезопасная очередь с блокировкой recv()
        rt += R"RT(template <typename T>
struct channel {
    std::mutex m_;
    std::condition_variable cv_;
    std::queue<T> q_;
    bool closed_ = false;
    channel() = default;
    channel(const channel&) = delete;
    channel& operator=(const channel&) = delete;
    void send(const T& v) {
        { std::lock_guard<std::mutex> lk(m_); q_.push(v); }
        cv_.notify_one();
    }
    T recv() {
        std::unique_lock<std::mutex> lk(m_);
        cv_.wait(lk, [&] { return !q_.empty() || closed_; });
        if (q_.empty()) panic_msg("recv() на закрытом пустом канале");
        T v = q_.front(); q_.pop(); return v;
    }
    T try_recv() {
        std::lock_guard<std::mutex> lk(m_);
        if (q_.empty()) panic_msg("try_recv() на пустом канале");
        T v = q_.front(); q_.pop(); return v;
    }
    void close() {
        { std::lock_guard<std::mutex> lk(m_); closed_ = true; }
        cv_.notify_all();
    }
    uint64_t size() {
        std::lock_guard<std::mutex> lk(m_);
        return static_cast<uint64_t>(q_.size());
    }
};
)RT";
    }
    // ST-2.4: VM-сисколлы в cpp — честнее паниковать, чем молчать.
    if (need_panic_) {
    rt += R"RT([[noreturn]] inline uint32_t sys_call(uint32_t) {
    panic_msg("sys.call доступен только в бэкенде ctos-bc (VM MiniOS)");
}
[[noreturn]] inline uint32_t stream_set(uint32_t) {
    panic_msg("sys.stream_set доступен только в бэкенде ctos-bc (VM MiniOS)");
}
[[noreturn]] inline uint32_t stream_word() {
    panic_msg("sys.stream_word доступен только в бэкенде ctos-bc (VM MiniOS)");
}
[[noreturn]] inline uint32_t stream_eof() {
    panic_msg("sys.eof доступен только в бэкенде ctos-bc (VM MiniOS)");
}
)RT";
    }
    if (need_to_int_) {
        rt += R"RT(inline int64_t to_int(const std::string& s) {
    // S-3.3: разбор до последнего символа; мусор — panic, не молчаливый 0.
    try {
        size_t pos = 0;
        long long v = std::stoll(s, &pos);
        if (pos != s.size())
            panic_msg("to_int: в строке не всё число: '" + s + "'");
        return (int64_t)v;
    } catch (const std::exception&) {
        panic_msg("to_int: не целое число: '" + s + "'");
    }
    return 0; // недостижимо: panic_msg — [[noreturn]]
}
)RT";
    }
    if (need_read_int_) {
        rt += R"RT(inline int64_t read_int(const std::string& prompt = "") {
    return to_int(read_line(prompt));
}
)RT";
    }
    if (need_to_string_) {
        rt += R"RT(inline std::string to_string(const std::string& s) { return s; }
inline std::string to_string(const char* s) { return std::string(s ? s : ""); }
template <class T>
std::string to_string(const T& v) { return text_of(v); }
)RT";
    }
    if (need_math_) {
        rt += R"RT(template <class T>
T kn_min(const T& a, const T& b) { return b < a ? b : a; }
template <class T>
T kn_max(const T& a, const T& b) { return a < b ? b : a; }
template <class T>
T kn_abs(const T& v) { return v < T(0) ? T(-v) : v; }
template <class T>
T kn_pow_int(const T& base, int64_t exp) {
    if (exp < 0) panic_msg("pow_int: отрицательный показатель степени");
    T r = T(1);
    T b = base;
    int64_t e = exp;
    while (e > 0) {
        if (e & 1) r = T(r * b);
        e >>= 1;
        if (e) b = T(b * b);
    }
    return r;
}
)RT";
    }
    if (need_sleep_ && !freestanding_) {
        rt += R"RT(inline void sys_sleep(uint64_t ms) {
    std::this_thread::sleep_for(std::chrono::milliseconds(ms));
}
)RT";
    }
    if (need_args_) {
        rt += R"RT(// S-1: аргументы программы (без имени программы), main заполняет их.
inline std::vector<std::string>& program_args_storage() {
    static std::vector<std::string> a;
    return a;
}
inline void set_program_args(int argc, char** argv) {
    auto& a = program_args_storage();
    a.clear();
    for (int i = 1; i < argc; ++i) a.push_back(argv[i] ? argv[i] : "");
}
inline std::vector<std::string> sys_args() { return program_args_storage(); }
)RT";
    }
    if (need_fs_) {
        rt += R"RT(inline kn__FsResult fs_read(const std::string& path) {
    std::ifstream in(path, std::ios::binary);
    if (!in) return kn__FsResult{false, "", "не открыть для чтения: " + path};
    std::ostringstream ss;
    ss << in.rdbuf();
    if (in.bad()) return kn__FsResult{false, "", "ошибка чтения: " + path};
    return kn__FsResult{true, ss.str(), ""};
}
inline kn__FsResult fs_write(const std::string& path, const std::string& text) {
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    if (!out) return kn__FsResult{false, "", "не открыть для записи: " + path};
    out << text;
    out.flush();
    if (!out) return kn__FsResult{false, "", "ошибка записи: " + path};
    return kn__FsResult{true, "", ""};
}
inline kn__FsResult fs_append(const std::string& path, const std::string& text) {
    std::ofstream out(path, std::ios::binary | std::ios::app);
    if (!out) return kn__FsResult{false, "", "не открыть для добавления: " + path};
    out << text;
    out.flush();
    if (!out) return kn__FsResult{false, "", "ошибка записи: " + path};
    return kn__FsResult{true, "", ""};
}
inline bool fs_exists(const std::string& path) {
    std::error_code ec;
    return std::filesystem::exists(std::filesystem::path(path), ec);
}
)RT";
    }
    if (need_map_) {
        // L-7: contains() на map-базе (результат вызова) — общий kn::contains.
        rt += R"RT(template <class K, class V>
inline bool contains(const std::unordered_map<K, V>& m, const K& k) {
    return m.count(k) > 0;
}
)RT";
    }
    if (need_str_methods_ || need_list_methods_) {
        rt += R"RT(inline bool contains(const std::string& s, const std::string& sub) {
    return s.find(sub) != std::string::npos;
}
template <class T, class U>
bool contains(const std::vector<T>& v, const U& x) {
    return std::find(v.begin(), v.end(), static_cast<T>(x)) != v.end();
}
inline std::string str_trim(const std::string& s) {
    const char* ws = " \t\r\n";
    size_t b = s.find_first_not_of(ws);
    if (b == std::string::npos) return "";
    size_t e = s.find_last_not_of(ws);
    return s.substr(b, e - b + 1);
}
inline std::string str_replace(const std::string& s, const std::string& from,
                               const std::string& to) {
    if (from.empty()) return s;
    std::string r;
    size_t p = 0;
    for (;;) {
        size_t pos = s.find(from, p);
        if (pos == std::string::npos) { r += s.substr(p); break; }
        r += s.substr(p, pos - p);
        r += to;
        p = pos + from.size();
    }
    return r;
}
inline std::vector<std::string> str_split(const std::string& s,
                                          const std::string& sep) {
    std::vector<std::string> parts;
    if (sep.empty()) {
        for (char c : s) parts.push_back(std::string(1, c));
        return parts;
    }
    size_t p = 0;
    for (;;) {
        size_t pos = s.find(sep, p);
        if (pos == std::string::npos) { parts.push_back(s.substr(p)); break; }
        parts.push_back(s.substr(p, pos - p));
        p = pos + sep.size();
    }
    return parts;
}
inline std::string join_strings(const std::vector<std::string>& v,
                                const std::string& sep) {
    std::string r;
    for (size_t i = 0; i < v.size(); ++i) {
        if (i) r += sep;
        r += v[i];
    }
    return r;
}
)RT";
    }
    if (need_map_at_) {
        rt += R"RT(template <class M>
auto map_at(M& m, const typename M::key_type& k) -> decltype(m[k]) {
    // S-5.2: отсутствующий ключ — panic с ключом в сообщении, а не молчаливый 0.
    auto it = m.find(k);
    if (it == m.end())
        panic_msg("нет ключа в словаре: " + text_of(k));
    return it->second;
}
)RT";
    }
    rt += "} // namespace kn\n";
    if (rt != "namespace kn {\n} // namespace kn\n") os_ << rt << "\n";

    if (need_string_) {
        // «строка + число» — это склейка, а не арифметика указателей.
        os_ << R"RT(template <class T>
inline std::enable_if_t<std::is_integral<T>::value, std::string>
operator+(const std::string& s, T v) {
    return s + std::to_string(v);
}

template <class T>
inline std::enable_if_t<std::is_integral<T>::value, std::string>
operator+(T v, const std::string& s) {
    return std::to_string(v) + s;
}
)RT";
    }
}

std::string CodeGen::type_str(const TypeExpr* t) {
    if (!t) return "auto";
    switch (t->kind) {
        case TypeExpr::Named:
            if (nodes_.count(t->name)) {
                saw_error_ = true;
                dg_.error("K3001",
                          "узел '" + t->name + "' не является типом — это единица "
                          "исполнения: у него свой поток",
                          t->span)
                    .hint("состояние узла храните внутри struct, узел читает/пишет её")
                    .emit();
                return "void";
            }
            return builtin_type(t->name).empty() ? cpp_name(t->name)
                                                   : builtin_type(t->name);
        case TypeExpr::Cell:
            return type_str(t->elem.get()); // модификатор cell на выход не влияет
        case TypeExpr::List:
            return "std::vector<" + type_str(t->elem.get()) + ">";
        case TypeExpr::Map:
            return "std::unordered_map<" + type_str(t->elem.get()) + ", " +
                   type_str(t->val.get()) + ">";
        case TypeExpr::Array:
            return "std::array<" + type_str(t->elem.get()) + ", " +
                   std::to_string(t->array_len) + ">";
        case TypeExpr::Channel: // L-12: kn::channel<T>, параметры — по ссылке
            return "kn::channel<" + type_str(t->elem.get()) + ">";
        case TypeExpr::Fn: { // L-5
            if (freestanding_) {
                saw_error_ = true;
                dg_.error("K3001",
                          "тип функции (fn(...)) недоступен в freestanding: "
                          "нужен std::function из libstdc++",
                          t->span)
                    .hint("в обычном билде лямбды работают; freestanding пока без кучи")
                    .emit();
                return "void";
            }
            std::vector<std::string> pp;
            for (const auto& pt : t->params)
                pp.push_back(type_str(pt.get()) +
                             (pt && pt->kind == TypeExpr::Channel ? "&" : "")); // L-12
            std::string ret = t->elem ? type_str(t->elem.get()) : "void";
            return "std::function<" + ret + "(" + join_comma(pp) + ")>";
        }
    }
    return "auto";
}

// L-5: std::function<...> по сигнатуре конкретной лямбды (для let без аннотации).
std::string CodeGen::fn_type_str_from_lambda(const Expr* e) {
    std::vector<std::string> pp;
    for (const auto& p : e->params)
        pp.push_back(type_str(p.type.get()) +
                     (p.type && p.type->kind == TypeExpr::Channel ? "&" : "")); // L-12
    std::string ret = e->ret_type ? type_str(e->ret_type.get()) : "void";
    return "std::function<" + ret + "(" + join_comma(pp) + ")>";
}

// ---------- выражения ----------

std::string CodeGen::gen_expr(const Expr* e) {
    if (!e) return "";
    switch (e->kind) {
        case Expr::Num:
        case Expr::Bool:
            return e->text; // литералы true/false — валидный C++, не имена
        case Expr::Ident:
            return cpp_name(e->text);
        case Expr::Str:
            return "std::string(\"" + cxx_escape(e->text) + "\")";
        case Expr::Char: {
            // L-2: один байт-символ в C++-литерале.
            unsigned char c = e->text.empty() ? (unsigned char)'?' : (unsigned char)e->text[0];
            if (c == '\'') return "'\\''";
            if (c == '\\') return "'\\\\'";
            if (c == '\n') return "'\\n'";
            if (c == '\t') return "'\\t'";
            if (c == '\r') return "'\\r'";
            if (c == 0) return "'\\0'";
            if (c >= 32 && c < 127) return std::string("'") + (char)c + "'";
            char buf[8];
            std::snprintf(buf, sizeof buf, "'\\x%02x'", c);
            return buf;
        }
        case Expr::Binary: {
            const Expr* l = e->kids[0].get();
            const Expr* r = e->kids[1].get();
            if (!l || !r) return "";
            return "(" + gen_expr(l) + " " + e->text + " " + gen_expr(r) + ")";
        }
        case Expr::Unary: {
            if (e->kids.empty() || !e->kids[0]) return "";
            std::string op = e->text == "!" ? "!" : e->text;
            return "(" + op + gen_expr(e->kids[0].get()) + ")";
        }
        case Expr::Ternary: {
            if (e->kids.size() < 3) return "";
            return "(" + gen_expr(e->kids[0].get()) + " ? " +
                   gen_expr(e->kids[1].get()) + " : " + gen_expr(e->kids[2].get()) +
                   ")";
        }
        case Expr::Assign: {
            if (e->kids.size() < 2) return "";
            // L-4: e->text — оператор ("=" или "+=" и т.п.); C++ составное
            // присваивание вычисляет цель ровно один раз.
            const std::string op = e->text.empty() ? std::string("=") : e->text;
            return "(" + gen_expr(e->kids[0].get()) + " " + op + " " +
                   gen_expr(e->kids[1].get()) + ")";
        }
        case Expr::Lambda: {
            // L-5: C++-лямбда с захватом по значению [=] — снимок локальных
            // на момент создания (семантика зеркалит запрет K2025).
            std::vector<std::string> params;
            for (const auto& p : e->params)
                params.push_back(type_str(p.type.get()) +
                                 (p.type && p.type->kind == TypeExpr::Channel
                                      ? "& "
                                      : " ") +
                                 cpp_name(p.name));
            std::string ret = e->ret_type ? type_str(e->ret_type.get())
                                          : "void";
            // Снимок map_vars_/entry_vars_: свои map-параметры поверх,
            // после тела — восстановление (как emit_fn, только локально).
            auto saved_maps = map_vars_;
            auto saved_entry = entry_vars_;
            auto saved_chans = chan_vars_; // L-12
            for (const auto& p : e->params)
                if (p.type && p.type->kind == TypeExpr::Channel)
                    chan_vars_[p.name] = type_str(p.type->elem.get());
            for (const auto& p : e->params)
                if (p.type && p.type->kind == TypeExpr::Map)
                    map_vars_[p.name] = type_str(p.type->elem.get()) + '\x1F' +
                                        type_str(p.type->val.get());
            // C++20: capture-default запрещён на уровне namespace —
            // глобальной лямбде '[]' (глобали она и так видит), внутри тел — '[=]'.
            std::string cap = fn_depth_ > 0 ? "[=]" : "[]";
            std::ostringstream ss;
            std::streambuf* old_buf = os_.rdbuf(ss.rdbuf());
            int saved_ind = ind_;
            ind_ = 0;
            fn_depth_++;
            gen_body(e->body);
            fn_depth_--;
            ind_ = saved_ind;
            os_.rdbuf(old_buf);
            map_vars_ = saved_maps;
            entry_vars_ = saved_entry;
            chan_vars_ = saved_chans; // L-12
            return cap + "(" + join_comma(params) + ") -> " + ret +
                   " {\n" + ss.str() + "}";
        }
        case Expr::Call: {
            const Expr* callee = e->kids[0].get();
            if (!callee) return "";
            // L-5: вызываемое значение с Fn-типом (fs[i], h.f) — прямой вызов,
            // не метод и не системный вызов.
            if (e->callee_is_fn) {
                std::vector<std::string> fargs;
                for (size_t i = 1; i < e->kids.size(); ++i)
                    fargs.push_back(gen_expr(e->kids[i].get()));
                return gen_expr(callee) + "(" + join_comma(fargs) + ")";
            }

            // Встроенные функции языка -> рантайм kn::.
            if (callee->kind == Expr::Ident) {
                // L-5: вызов переменной-лямбды — прямой, без builtin-имён:
                // затенённая переменная 'print' обязана вызываться как своя.
                if (e->callee_is_var) {
                    std::vector<std::string> vargs;
                    for (size_t i = 1; i < e->kids.size(); ++i)
                        vargs.push_back(gen_expr(e->kids[i].get()));
                    return cpp_name(callee->text) + "(" +
                           join_comma(vargs) + ")";
                }
                if (callee->text == "print") {
                    std::vector<std::string> args;
                    for (size_t i = 1; i < e->kids.size(); ++i)
                        args.push_back(gen_expr(e->kids[i].get()));
                    return "kn::print(" + join_comma(args) + ")";
                }
                if (callee->text == "channel" || callee->text == "chan") { // L-12
                    // Достижимо только вне Let-init (sema это запрещает):
                    // печатаем временный канал — честнее, чем молчать.
                    return "kn::channel<int64_t>()";
                }
                if (callee->text == "len") {
                    if (e->kids.size() < 2) {
                        saw_error_ = true;
                        dg_.error("K3001", "len() без аргумента не поддержан бэкендом",
                                  callee->span)
                            .hint("len(x) — длина строки, списка или словаря")
                            .emit();
                        return "0";
                    }
                    return "kn::len(" + gen_expr(e->kids[1].get()) + ")";
                }
                // S-фаза: остальные встроенные функции языка -> рантайм kn::.
                auto kwant = [&](size_t want, const std::string& fname) {
                    if (e->kids.size() - 1 != want) {
                        saw_error_ = true;
                        dg_.error("K2006",
                                  fname + "() принимает " + std::to_string(want) +
                                      " аргумент(ов)",
                                  callee->span)
                            .emit();
                        return false;
                    }
                    return true;
                };
                if (callee->text == "write") {
                    std::vector<std::string> wargs;
                    for (size_t i = 1; i < e->kids.size(); ++i)
                        wargs.push_back(gen_expr(e->kids[i].get()));
                    return "kn::write(" + join_comma(wargs) + ")";
                }
                if (callee->text == "panic") {
                    if (!kwant(1, "panic")) return "0";
                    return "kn::panic_msg(" + gen_expr(e->kids[1].get()) + ")";
                }
                if (callee->text == "to_int") {
                    if (!kwant(1, "to_int")) return "0";
                    return "kn::to_int(" + gen_expr(e->kids[1].get()) + ")";
                }
                if (callee->text == "to_string") {
                    if (!kwant(1, "to_string")) return "0";
                    return "kn::to_string(" + gen_expr(e->kids[1].get()) + ")";
                }
                if (callee->text == "min" || callee->text == "max") {
                    if (!kwant(2, callee->text)) return "0";
                    return std::string(callee->text == "min" ? "kn::kn_min("
                                                             : "kn::kn_max(") +
                           gen_expr(e->kids[1].get()) + ", " +
                           gen_expr(e->kids[2].get()) + ")";
                }
                if (callee->text == "abs") {
                    if (!kwant(1, "abs")) return "0";
                    return "kn::kn_abs(" + gen_expr(e->kids[1].get()) + ")";
                }
                if (callee->text == "pow_int") {
                    if (!kwant(2, "pow_int")) return "0";
                    return "kn::kn_pow_int(" + gen_expr(e->kids[1].get()) + ", " +
                           gen_expr(e->kids[2].get()) + ")";
                }
            }
            if (callee->kind == Expr::Member) {
                // Методы словаря: m.contains(k), m.remove(k), m.keys(),
                // m.values(), m.size() — типы K/V известны из объявления.
                const Expr* mbase = callee->kids[0].get();
                if (mbase && mbase->kind == Expr::Ident) {
                    auto mv = map_vars_.find(mbase->text);
                    if (mv != map_vars_.end()) {
                        const std::string& mname = mv->first;
                        const std::string var = cpp_name(mname);
                        size_t sep = mv->second.find('\x1F');
                        std::string kt = mv->second.substr(0, sep);
                        std::string vt = mv->second.substr(sep + 1);
                        const std::string& meth = callee->field;
                        auto wrong_args = [&](const std::string& want) {
                            saw_error_ = true;
                            dg_.error("K2006",
                                      "метод '" + mname + "." + meth + "' принимает " +
                                          want,
                                      callee->span)
                                .hint("у map<K, V> есть: contains(k), remove(k), "
                                      "keys(), values(), size(), get_or(k, def)")
                                .emit();
                        };
                        std::string arg =
                            e->kids.size() > 1 ? gen_expr(e->kids[1].get()) : "";
                        if (meth == "contains" || meth == "remove") {
                            if (e->kids.size() != 2) {
                                wrong_args(meth == "contains"
                                               ? "1 аргумент (ключ)"
                                               : "1 аргумент (ключ)");
                                return "0";
                            }
                            if (meth == "contains")
                                return "(" + var + ".count(" + arg + ") > 0)";
                            return var + ".erase(" + arg + ")";
                        }
                        if (meth == "size" || meth == "len") { // SPEC: x.len() — и для словаря
                            if (e->kids.size() != 1) {
                                wrong_args("0 аргументов");
                                return "0";
                            }
                            return var + ".size()";
                        }
                        if (meth == "keys") {
                            if (e->kids.size() != 1) {
                                wrong_args("0 аргументов");
                                return "0";
                            }
                            // list<K>: все ключи словаря в порядке хранения
                            return "[&]{ std::vector<" + kt + "> r; "
                                   "for (const auto& kv : " + var +
                                   ") r.push_back(kv.first); return r; }()";
                        }
                        if (meth == "values") {
                            if (e->kids.size() != 1) {
                                wrong_args("0 аргументов");
                                return "0";
                            }
                            // list<V>: все значения словаря
                            return "[&]{ std::vector<" + vt + "> r; "
                                   "for (const auto& kv : " + var +
                                   ") r.push_back(kv.second); return r; }()";
                        }
                        if (meth == "get_or") {
                            if (e->kids.size() != 3) {
                                wrong_args("2 аргумента (ключ, значение по умолчанию)");
                                return "0";
                            }
                            // S-5.1: отсутствующий ключ — default, без panic.
                            std::string darg = gen_expr(e->kids[2].get());
                            return "[&]() -> " + vt + " { auto it = " + var +
                                   ".find(" + arg + "); return it == " + var +
                                   ".end() ? static_cast<" + vt + ">(" + darg +
                                   ") : it->second; }()";
                        }
                        // неизвестный метод словаря — честная ошибка
                        saw_error_ = true;
                        dg_.error("K3001",
                                  "у словаря нет метода '" + meth + "'",
                                  callee->span)
                            .hint("у map<K, V> есть: contains(k), remove(k), "
                                  "keys(), values(), size(), get_or(k, def); "
                                  "размер ещё даёт len(m)")
                            .emit();
                        return "0";
                    }
                }

                // L-12: методы канала — var.send/recv/try_recv/close/size.
                if (mbase && mbase->kind == Expr::Ident) {
                    auto cv = chan_vars_.find(mbase->text);
                    if (cv != chan_vars_.end()) {
                        const std::string& meth = callee->field;
                        const std::string var = cpp_name(mbase->text);
                        std::string a1 =
                            e->kids.size() > 1 ? gen_expr(e->kids[1].get()) : "";
                        auto cwant = [&](size_t want) {
                            if (e->kids.size() - 1 != want) {
                                saw_error_ = true;
                                dg_.error("K2006",
                                          "метод '" + meth + "' канала принимает " +
                                              std::to_string(want) + " аргумент(ов)",
                                          callee->span)
                                    .emit();
                                return false;
                            }
                            return true;
                        };
                        if (meth == "send") {
                            if (!cwant(1)) return "0";
                            return var + ".send(" + a1 + ")";
                        }
                        if (meth == "recv") {
                            if (!cwant(0)) return "0";
                            return var + ".recv()";
                        }
                        if (meth == "try_recv") {
                            if (!cwant(0)) return "0";
                            return var + ".try_recv()";
                        }
                        if (meth == "close") {
                            if (!cwant(0)) return "0";
                            return var + ".close()";
                        }
                        if (meth == "size" || meth == "len") {
                            if (!cwant(0)) return "0";
                            return var + ".size()";
                        }
                        saw_error_ = true;
                        dg_.error("K3001",
                                  "у канала нет метода '" + meth + "'",
                                  callee->span)
                            .hint("у channel<T> есть: send(x), recv(), "
                                  "try_recv(), close(), size()")
                            .emit();
                        return "0";
                    }
                }

                // L-7: len() на любом выражении (строка-вызов, индекс, литерал).
                if (callee->field == "len" && e->kids.size() == 1) {
                    return "kn::len(" + gen_expr(callee->kids[0].get()) + ")";
                }
                // S-3/S-4: методы строк/списков — по имени метода; тип базы
                // проверяет sema, здесь — число аргументов и честный K2006.
                {
                    const std::string& meth = callee->field;
                    std::vector<std::string> margs;
                    for (size_t i = 1; i < e->kids.size(); ++i)
                        margs.push_back(gen_expr(e->kids[i].get()));
                    auto mwant = [&](size_t want) {
                        if (margs.size() != want) {
                            saw_error_ = true;
                            dg_.error("K2006",
                                      "метод '" + meth + "' принимает " +
                                          std::to_string(want) + " аргумент(ов)",
                                      callee->span)
                                .emit();
                            return false;
                        }
                        return true;
                    };
                    std::string mbase = gen_expr(callee->kids[0].get());
                    if (meth == "contains") {
                        if (!mwant(1)) return "0";
                        return "kn::contains(" + mbase + ", " + margs[0] + ")";
                    }
                    if (meth == "starts_with") {
                        if (!mwant(1)) return "0";
                        return "(" + mbase + ").starts_with(" + margs[0] + ")";
                    }
                    if (meth == "ends_with") {
                        if (!mwant(1)) return "0";
                        return "(" + mbase + ").ends_with(" + margs[0] + ")";
                    }
                    if (meth == "trim") {
                        if (!mwant(0)) return "0";
                        return "kn::str_trim(" + mbase + ")";
                    }
                    if (meth == "replace") {
                        if (!mwant(2)) return "0";
                        return "kn::str_replace(" + mbase + ", " + margs[0] +
                               ", " + margs[1] + ")";
                    }
                    if (meth == "split") {
                        if (!mwant(1)) return "0";
                        return "kn::str_split(" + mbase + ", " + margs[0] + ")";
                    }
                    if (meth == "push") {
                        if (!mwant(1)) return "0";
                        return mbase + ".push_back(" + margs[0] + ")";
                    }
                    if (meth == "pop") {
                        if (!mwant(0)) return "0";
                        return "[&]() { auto& b = (" + mbase +
                               "); if (b.empty()) kn::panic_msg(\"pop() на пустом списке\"); "
                               "auto v = b.back(); b.pop_back(); return v; }()";
                    }
                    if (meth == "clear") {
                        if (!mwant(0)) return "0";
                        return mbase + ".clear()";
                    }
                    if (meth == "sort") {
                        if (!mwant(0)) return "0";
                        return "[&]() { auto& b = (" + mbase +
                               "); std::sort(b.begin(), b.end()); }()";
                    }
                    if (meth == "join") {
                        if (!mwant(1)) return "0";
                        return "kn::join_strings(" + mbase + ", " + margs[0] + ")";
                    }
                    // Методы словаря на выражении (на переменной их разбирает
                    // блок map_vars_ выше — там есть типы K/V из объявления):
                    // size/remove типам не нужны; keys/values/get_or берут
                    // K/V decltype-ом базы (sema тип базы уже проверила).
                    if (meth == "size") {
                        if (!mwant(0)) return "0";
                        return "(" + mbase + ").size()";
                    }
                    if (meth == "remove") {
                        if (!mwant(1)) return "0";
                        return "(" + mbase + ").erase(" + margs[0] + ")";
                    }
                    if (meth == "keys" || meth == "values") {
                        if (!mwant(0)) return "0";
                        const char* member =
                            meth == "keys" ? "key_type" : "mapped_type";
                        const char* field =
                            meth == "keys" ? "first" : "second";
                        // Параметр лямбды — по значению: decltype(mm) тогда
                        // чистый T (у auto&& это T&&, ::key_type не сработает).
                        return std::string(
                                   "[&](auto mm) { std::vector<typename "
                                   "decltype(mm)::") +
                               member +
                               "> r; for (const auto& kv : mm) "
                               "r.push_back(kv." +
                               field + "); return r; }(" +
                               mbase + ")";
                    }
                    if (meth == "get_or") {
                        if (!mwant(2)) return "0";
                        return std::string(
                                   "[&](auto mm) { auto it = mm.find(") +
                               margs[0] +
                               "); using VT = typename decltype(mm)::"
                               "mapped_type; return it == mm.end() ? "
                               "static_cast<VT>(" +
                               margs[1] + ") : it->second; }(" +
                               mbase + ")";
                    }
                }
                // Системные вызовы с точкой: console.print(...), sys.exit(...) и т.п.
                std::string path = dotted_path(callee);
                std::vector<std::string> args;
                for (size_t i = 1; i < e->kids.size(); ++i)
                    args.push_back(gen_expr(e->kids[i].get()));

                if (path == "console.print")
                    return "kn::print(" + join_comma(args) + ")";
                if (path == "console.read_input" || path == "console.read_line")
                    return "kn::read_line(" + join_comma(args) + ")";
                if (path == "sys.exit")
                    return "kn::sys_exit(" + join_comma(args) + ")";
                if (path == "sys.time.now")
                    return "kn::time_now_ms(" + join_comma(args) + ")";
                if (path == "sys.rnd.next")
                    return "kn::rnd_next(" + join_comma(args) + ")";
                if (path == "sys.args")
                    return "kn::sys_args()";
                if (path == "sys.sleep")
                    return "kn::sys_sleep(" + join_comma(args) + ")";
                if (path == "sys.fs.read")
                    return "kn::fs_read(" + join_comma(args) + ")";
                if (path == "sys.fs.write")
                    return "kn::fs_write(" + join_comma(args) + ")";
                if (path == "sys.fs.append")
                    return "kn::fs_append(" + join_comma(args) + ")";
                if (path == "sys.fs.exists")
                    return "kn::fs_exists(" + join_comma(args) + ")";
                if (path == "console.read_int")
                    return "kn::read_int(" + join_comma(args) + ")";
                // ST-2.4: в cpp-бэкенде — честная panic-заглушка (prelude ниже).
                if (path == "sys.call")
                    return "kn::sys_call(" + join_comma(args) + ")";
                if (path == "sys.stream_set")
                    return "kn::stream_set(" + join_comma(args) + ")";
                if (path == "sys.stream_word")
                    return "kn::stream_word()";
                if (path == "sys.eof")
                    return "kn::stream_eof()";

                if (!path.empty()) {
                    saw_error_ = true;
                    dg_.error("K3001",
                              "системный вызов '" + path + "' не входит в бэкенд",
                              callee->span)
                        .hint("поддерживаются: console.print, console.read_input, "
                              "console.read_line, console.read_int, sys.exit, "
                              "sys.time.now, sys.rnd.next, sys.sleep, sys.args, "
                              "sys.fs.read/write/append/exists")
                        .hint("что-то другое из sys.* — опишите обычной функцией")
                        .emit();
                } else {
                    // Честный страховочный фильтр B-07: сюда доходит метод на
                    // результате вызова/индекса — раньше это молча давало 0.
                    saw_error_ = true;
                    dg_.error("K3004",
                              "метод на результате вызова/индекса не поддержан "
                              "бэкендом",
                              callee->span)
                        .hint("сначала сохраните значение в переменную")
                        .emit();
                }
                return "0";
            }

            std::vector<std::string> args;
            for (size_t i = 1; i < e->kids.size(); ++i)
                args.push_back(gen_expr(e->kids[i].get()));
            return gen_expr(callee) + "(" + join_comma(args) + ")";
        }
        case Expr::Member: {
            // DataType.U32 -> DataType::U32 (перечисления)
            if (e->kids[0] && e->kids[0]->kind == Expr::Ident &&
                enums_.count(e->kids[0]->text))
                return cpp_name(e->kids[0]->text) + "::" + cpp_name(e->field);
            // Запись перебора словаря: pair.key -> .first, pair.value -> .second
            if (e->kids[0] && e->kids[0]->kind == Expr::Ident) {
                auto ev = entry_vars_.find(e->kids[0]->text);
                if (ev != entry_vars_.end()) {
                    if (e->field == "key")
                        return gen_expr(e->kids[0].get()) + ".first";
                    if (e->field == "value")
                        return gen_expr(e->kids[0].get()) + ".second";
                    saw_error_ = true;
                    dg_.error("K3001",
                              "у записи словаря нет поля '" + e->field + "'",
                              e->span)
                        .hint("запись даёт ровно два поля: .key (ключ) и "
                              ".value (значение)")
                        .emit();
                    return "0";
                }
            }
            // свойство словаря: m.size — число пар (без скобок, как у человека)
            if (e->kids[0] && e->kids[0]->kind == Expr::Ident) {
                auto mv = map_vars_.find(e->kids[0]->text);
                if (mv != map_vars_.end()) {
                    if (e->field == "size") return cpp_name(mv->first) + ".size()";
                    saw_error_ = true;
                    dg_.error("K3001",
                              "у словаря нет свойства '" + e->field + "'",
                              e->span)
                        .hint("единственный доступный размер: " + mv->first +
                              ".size (или len(" + mv->first + "))")
                        .emit();
                    return "0";
                }
            }
            return gen_expr(e->kids[0].get()) + "." + cpp_name(e->field);
        }
        case Expr::Index:
            if (e->map_read_checked)
                return "kn::map_at(" + gen_expr(e->kids[0].get()) + ", " +
                       gen_expr(e->kids[1].get()) + ")";
            return gen_expr(e->kids[0].get()) + "[" + gen_expr(e->kids[1].get()) + "]";

        case Expr::ListLit: {
            // работает как инициализация {a, b} в контексте list<T>
            std::vector<std::string> items;
            for (const auto& k : e->kids)
                if (k) items.push_back(gen_expr(k.get()));
            return "{" + join_comma(items) + "}";
        }

        case Expr::MapLit: {
            // пары ключ/значение: замыкающий инициализатор unordered_map
            std::vector<std::string> pairs;
            for (size_t i = 0; i + 1 < e->kids.size(); i += 2) {
                const Expr* k = e->kids[i].get();
                const Expr* v = e->kids[i + 1].get();
                if (!k || !v) continue;
                pairs.push_back("{" + gen_expr(k) + ", " + gen_expr(v) + "}");
            }
            return "{" + join_comma(pairs) + "}";
        }

        case Expr::StructLit: {
            // Имена полей -> позиционные значения в порядке объявления структуры.
            auto it = struct_fields_.find(e->field);
            std::vector<std::string> vals(e->kids.size());
            if (it != struct_fields_.end()) {
                for (size_t i = 0; i < e->fields.size() && i < e->kids.size(); ++i) {
                    const std::string& fname = e->fields[i];
                    long long pos = -1;
                    for (size_t j = 0; j < it->second.size(); ++j)
                        if (it->second[j] == fname) { pos = (long long)j; break; }
                    if (pos >= 0 && pos < (long long)vals.size())
                        vals[(size_t)pos] = gen_expr(e->kids[i].get());
                    else
                        vals[i] = gen_expr(e->kids[i].get());
                }
            }
            for (size_t i = 0; i < vals.size(); ++i)
                if (vals[i].empty()) vals[i] = gen_expr(i < e->kids.size() ? e->kids[i].get() : nullptr);
            return cpp_name(e->field) + "{" + join_comma(vals) + "}";
        }

        case Expr::Comprehension: {
            // [elem for v in src if cond] -> лямбда с вектором
            const Expr* elem = e->kids[0].get();
            const Expr* src = e->kids[1].get();
            const Expr* cond = e->kids.size() > 2 ? e->kids[2].get() : nullptr;
            std::ostringstream ss;
            ss << "[&]{\n"
               << "                std::vector<typename std::decay_t<decltype("
               << gen_expr(src) << ")>::value_type> r;\n"
               << "                for (auto& " << cpp_name(e->text) << " : " << gen_expr(src)
               << ") {\n"
               << "                    if (" << (cond ? gen_expr(cond) : "true")
               << ") r.push_back(" << gen_expr(elem) << ");\n"
               << "                }\n"
               << "                return r;\n"
               << "            }()";
            return ss.str();
        }
    }
    return "";
}

// ---------- инструкции ----------

void CodeGen::gen_body(const std::vector<StmtP>& body) {
    for (const auto& s : body)
        if (s) gen_stmt(s.get());
}

void CodeGen::gen_stmt(Stmt* s) {
    if (!s) return;

    switch (s->kind) {
        case Stmt::Block: {
            line("{");
            ind_++;
            gen_body(s->body);
            ind_--;
            line("}");
            break;
        }

        case Stmt::If: {
            std::string cond =
                s->kids.size() ? gen_expr(s->kids[0].get()) : "false";
            line("if (" + cond + ") {");
            ind_++;
            gen_body(s->body);
            ind_--;
            if (s->else_body.empty()) {
                line("}");
                break;
            }
            // ветка else — это ещё один if: пишем «} else» и отдаём ему строку целиком
            const Stmt* e0 = s->else_body.size() == 1 && s->else_body[0]
                                 ? s->else_body[0].get()
                                 : nullptr;
            if (e0 && e0->kind == Stmt::If) {
                line("} else");
                gen_stmt(s->else_body[0].get());
                break;
            }
            line("} else {");
            ind_++;
            gen_body(s->else_body);
            ind_--;
            line("}");
            break;
        }

        case Stmt::While: {
            std::string cond = s->kids.size() ? gen_expr(s->kids[0].get()) : "false";
            line("while (" + cond + ") {");
            ind_++;
            if (!s->body.empty() && s->body[0] && s->body[0]->kind == Stmt::Block)
                gen_body(s->body[0]->body);
            else
                gen_body(s->body);
            ind_--;
            line("}");
            break;
        }

        case Stmt::Loop: {
            line("for (;;) {");
            ind_++;
            if (!s->body.empty() && s->body[0] && s->body[0]->kind == Stmt::Block)
                gen_body(s->body[0]->body);
            else
                gen_body(s->body);
            ind_--;
            line("}");
            break;
        }

        case Stmt::ForIn: {
            if (s->is_range) {
                // L-6: классический цикл по i64, верхняя граница не включается.
                std::string lo = s->kids.size() > 0 ? gen_expr(s->kids[0].get()) : "0";
                std::string hi = s->kids.size() > 1 ? gen_expr(s->kids[1].get()) : "0";
                const std::string var = cpp_name(s->name);
                line("for (int64_t " + var + " = " + lo + "; " + var +
                     (s->range_incl ? " <= " : " < ") + hi + "; ++" + var + ") {");
                ind_++;
                if (!s->body.empty() && s->body[0] && s->body[0]->kind == Stmt::Block)
                    gen_body(s->body[0]->body);
                else
                    gen_body(s->body);
                ind_--;
                line("}");
                break;
            }
            std::string src = s->kids.size() ? gen_expr(s->kids[0].get()) : "";
            // Перебор словаря: элементы — пары, читаемые как .key / .value
            const bool over_map = !s->kids.empty() &&
                                  s->kids[0]->kind == Expr::Ident &&
                                  map_vars_.count(s->kids[0]->text) > 0;
            if (over_map) entry_vars_.insert(s->name);
            line("for (auto& " + cpp_name(s->name) + " : " + src + ") {");
            ind_++;
            if (!s->body.empty() && s->body[0] && s->body[0]->kind == Stmt::Block)
                gen_body(s->body[0]->body);
            else
                gen_body(s->body);
            ind_--;
            if (over_map) entry_vars_.erase(s->name);
            line("}");
            break;
        }

        case Stmt::Decide: {
            // Ветвление выводим как цепочку if/else, а не switch:
            //   1) работает и по строкам («weight "SQL" => { ... }»);
            //   2) break внутри ветки честно выходит из ближайшего цикла,
            //      как его читает человек — decide это ветвление, а не цикл.
            // Тема вычисляется один раз: side effects не дублируются.
            if (s->cases.empty()) break;
            std::string subj = s->kids.size() ? gen_expr(s->kids[0].get()) : "0";
            line("{");
            ind_++;
            line("auto&& kn_s = (" + subj + ");");
            // сначала все weight-ветки в порядке написания, else — всегда последней
            const Stmt::Case* else_case = nullptr;
            bool chain_open = false;
            for (const auto& c : s->cases) {
                if (!c.value) { else_case = &c; continue; }
                line((chain_open ? "else if (kn_s == " : "if (kn_s == ") +
                     gen_expr(c.value.get()) + ") {");
                chain_open = true;
                ind_++;
                gen_body(c.body);
                ind_--;
                line("}");
            }
            if (else_case) {
                line(chain_open ? "else {" : "if (true) {");
                ind_++;
                gen_body(else_case->body);
                ind_--;
                line("}");
            }
            ind_--;
            line("}");
            break;
        }

        case Stmt::Let:
        case Stmt::Const: {
            const std::string kw = s->kind == Stmt::Const ? "const " : "";
            std::string t = type_str(s->type.get());
            if (s->type) {
                if (s->type->kind == TypeExpr::Channel) { // L-12
                    chan_vars_[s->name] = type_str(s->type->elem.get());
                    bool chan_init =
                        s->init && s->init->kind == Expr::Call &&
                        !s->init->kids.empty() &&
                        s->init->kids[0]->kind == Expr::Ident &&
                        (s->init->kids[0]->text == "channel" ||
                         s->init->kids[0]->text == "chan");
                    line(kw + t + " " + cpp_name(s->name) +
                         (chan_init ? ";" : " = " +
                             std::string(s->init ? gen_expr(s->init.get()) : "{}") +
                             ";"));
                    break;
                }
                if (s->type->kind == TypeExpr::Map)
                    map_vars_[s->name] = type_str(s->type->elem.get()) + '\x1F' +
                                         type_str(s->type->val.get());
                std::string init_s;
                if (s->init && s->type->kind == TypeExpr::Array &&
                    s->init->kind == Expr::ListLit) {
                    // F-2: std::array — агрегат с единственным членом-массивом,
                    // поэтому литерал требует двойных скобок на КАЖДЫЙ слой:
                    // array<array<T,3>,2> = { { {1,2,3} }, { {4,5,6} } }.
                    // Одинарные скобки g++ отвергает «too many initializers»
                    // (проверено standalone-пробами на глубинах 1/2/3).
                    std::function<std::string(const TypeExpr*, const Expr*)> gen_arr =
                        [&](const TypeExpr* tt, const Expr* ee) -> std::string {
                        std::string out = "{ {";
                        if (ee && ee->kind == Expr::ListLit) {
                            bool first = true;
                            for (const auto& kid : ee->kids) {
                                if (!first) out += ", ";
                                first = false;
                                if (tt && tt->elem &&
                                    tt->elem->kind == TypeExpr::Array &&
                                    kid->kind == Expr::ListLit)
                                    out += gen_arr(tt->elem.get(), kid.get());
                                else
                                    out += gen_expr(kid.get());
                            }
                        }
                        out += "} }";
                        return out;
                    };
                    init_s = gen_arr(s->type.get(), s->init.get());
                } else {
                    init_s = s->init ? gen_expr(s->init.get()) : "{}";
                }
                line(kw + t + " " + cpp_name(s->name) + " = " + init_s + ";");
            } else if (s->init && s->init->kind == Expr::ListLit) {
                // список без типа: выведем тип из первого элемента
                std::string elem = "int64_t";
                if (!s->init->kids.empty() && s->init->kids[0]) {
                    const Expr* f = s->init->kids[0].get();
                    if (f->kind == Expr::Str) elem = "std::string";
                    else if (f->kind == Expr::Bool) elem = "bool";
                    else if (f->kind == Expr::Num) elem = "int64_t";
                    else if (f->kind == Expr::Lambda)
                        elem = fn_type_str_from_lambda(f); // L-5
                    else
                        elem = "decltype(" + gen_expr(f) + ")";
                }
                line(kw + "std::vector<" + elem + "> " + cpp_name(s->name) + " = " +
                     gen_expr(s->init.get()) + ";");
            } else if (s->init && s->init->kind == Expr::MapLit &&
                       s->init->kids.size() >= 2) {
                // словарь без типа: выводим K и V из первой пары
                auto kind_cxx = [this](const Expr* x) -> std::string {
                    if (!x) return "int64_t";
                    if (x->kind == Expr::Str) return "std::string";
                    if (x->kind == Expr::Bool) return "bool";
                    if (x->kind == Expr::Num) return "int64_t";
                    return "decltype(" + gen_expr(x) + ")";
                };
                line(kw + "std::unordered_map<" +
                     kind_cxx(s->init->kids[0].get()) + ", " +
                     kind_cxx(s->init->kids[1].get()) + "> " + cpp_name(s->name) + " = " +
                     gen_expr(s->init.get()) + ";");
            } else if (s->init && s->init->kind == Expr::Lambda) {
                line(kw + fn_type_str_from_lambda(s->init.get()) + " " +
                     cpp_name(s->name) + " = " + gen_expr(s->init.get()) + ";");
            } else if (s->init && s->init->kind == Expr::Comprehension) {
                line(kw + "auto " + cpp_name(s->name) + " = " + gen_expr(s->init.get()) + ";");
            } else {
                line(kw + "auto " + cpp_name(s->name) + " = " +
                     (s->init ? gen_expr(s->init.get()) : "0") + ";");
            }
            break;
        }

        case Stmt::Return:
            if (s->kids.size() && s->kids[0])
                line("return " + gen_expr(s->kids[0].get()) + ";");
            else
                line("return;");
            break;

        case Stmt::Break:
            line("break;");
            break;
        case Stmt::Continue:
            line("continue;");
            break;

        case Stmt::ExprStmt:
            if (s->kids.size() && s->kids[0]) {
                const Expr* e0 = s->kids[0].get();
                // Голый литерал списка/словаря инструкцией: «{...};» в C++
                // невалиден — оборачиваем в выводимый контейнер (CTAD),
                // эффекты детей при этом сохраняются.
                if (e0->kind == Expr::ListLit && !e0->kids.empty())
                    line("std::vector" + gen_expr(e0) + ";");
                else if (e0->kind == Expr::MapLit && !e0->kids.empty()) {
                    // CTAD для unordered_map из пар типы не выводит —
                    // честно вычисляем ключ/значение по очереди в блоке.
                    line("{");
                    ind_++;
                    for (const auto& kid : e0->kids)
                        if (kid) line("(void)(" + gen_expr(kid.get()) + ");");
                    ind_--;
                    line("}");
                }
                else
                    line(gen_expr(e0) + ";");
            }
            break;

        case Stmt::FnDecl:
            // Вложенная функция мимо семы (G-9): молча теряться нельзя нигде.
            saw_error_ = true;
            dg_.error("K3001",
                      "вложенная функция '" + s->name + "' не поддержана бэкендом",
                      s->span)
                .hint("объявляйте функции на верхнем уровне или внутри node")
                .emit();
            break;

        default:
            // объявления структур не инструкции — не сюда
            break;
    }
}

// ---------- верхний уровень ----------

bool top_name_of(const Stmt& s, std::string& name_out) {
    switch (s.kind) {
        case Stmt::FnDecl:
        case Stmt::Let:
        case Stmt::Const:
        case Stmt::StructDecl:
        case Stmt::EnumDecl:
        case Stmt::NodeDecl:
        case Stmt::IsolateDecl:
            name_out = s.name;
            return true;
        default:
            return false;
    }
}

void CodeGen::declare_types(Stmt* root) {
    if (!root) return;
    for (const auto& s : root->body) {
        if (!s) continue;
        std::string dup;
        if (top_name_of(*s, dup) && !taken_.insert(dup).second) {
            saw_error_ = true;
            dg_.error("K3001", "имя '" + dup + "' объявлено в двух файлах проекта — "
                                           "для бэкенда это один и тот же C++ идентификатор",
                      s->span)
                .hint("переименуйте в одном из файлов или объедините их")
                .emit();
            continue;
        }
        if (s->kind == Stmt::NodeDecl || s->kind == Stmt::IsolateDecl) {
            // узел/изолят — не структура и не перечисление: его имя не тип
            nodes_.insert(dup);
            continue;
        }
        if (s->kind == Stmt::StructDecl) {
            std::vector<std::string> fields;
            for (const auto& f : s->fields) fields.push_back(f.name);
            struct_fields_[s->name] = fields;
            if (s->name == "FsResult" && need_fs_) continue; // S-2.1: прелюдная
            trace_line(s->span);
            line("struct " + cpp_name(s->name) + " {");
            ind_++;
            for (const auto& f : s->fields) {
                line(type_str(f.type.get()) + " " + cpp_name(f.name) + ";");
            }
            ind_--;
            line("};");
        } else if (s->kind == Stmt::EnumDecl) {
            enums_.insert(s->name);
            trace_line(s->span);
            std::vector<std::string> items;
            for (const auto& it : s->enum_items) items.push_back(cpp_name(it));
            line("enum class " + cpp_name(s->name) + " { " + join_comma(items) + " };");
        }
    }
}

void CodeGen::define_globals(Stmt* root) {
    if (!root) return;
    for (const auto& s : root->body) {
        if (s && (s->kind == Stmt::Let || s->kind == Stmt::Const)) {
            trace_line(s->span);
            gen_stmt(s.get());
        }
    }
}

// G-5: снимок глобальных map/entry — база области видимости для тел.
void CodeGen::snapshot_globals() {
    map_vars_base_ = map_vars_;
    entry_vars_base_ = entry_vars_;
    chan_vars_base_ = chan_vars_; // L-12
}

// Печать одной функции верхнего уровня.
// G-3: сигнатура функции одной строкой — используется и для прототипа
// (перед телами), и для определения. Регистрация map-параметров — здесь,
// чтобы прототипный проход ничего не терял.
std::string CodeGen::fn_signature(Stmt* s) {
    std::vector<std::string> params;
    for (const auto& p : s->params) {
        std::string pt = p.type ? type_str(p.type.get()) : "auto";
        bool is_chan = p.type && p.type->kind == TypeExpr::Channel; // L-12
        params.push_back(pt + (is_chan ? "& " : " ") + cpp_name(p.name));
        if (is_chan) chan_vars_[p.name] = type_str(p.type->elem.get());
        if (p.type && p.type->kind == TypeExpr::Map)
            map_vars_[p.name] = type_str(p.type->elem.get()) + '\x1F' +
                                type_str(p.type->val.get());
    }
    std::string ret = s->ret ? type_str(s->ret.get()) : "void";
    return ret + " " + cpp_name(s->name) + "(" + join_comma(params) + ")";
}

// Печать одной функции верхнего уровня.
void CodeGen::emit_fn(Stmt* s) {
    // G-5: тело функции начинается из снимка глобалов; fn_signature ниже
    // регистрирует её собственные map-параметры поверх него.
    map_vars_ = map_vars_base_;
    entry_vars_ = entry_vars_base_;
    chan_vars_ = chan_vars_base_; // L-12
    line("");
    trace_line(s->span);
    line(fn_signature(s) + " {");
    ind_++;
    fn_depth_++;
    if (s->block) gen_body(s->block->body);
    fn_depth_--;
    ind_--;
    line("}");
}


// G-4: прототипы печатаются ДО глобальных инициализаторов и ДО тел —
// вызов объявленной ниже функции, взаимная рекурсия и `let g = init();`
// не упираются в g++ «was not declared in this scope» (был G-3, расширен).
void CodeGen::declare_fns(Stmt* root) {
    if (!root) return;
    std::set<std::string> protos;
    for (const auto& s : root->body) {
        if (!s) continue;
        if (s->kind == Stmt::FnDecl) {
            if (protos.insert(s->name).second) {
                trace_line(s->span);
                line(fn_signature(s.get()) + ";");
            }
        } else if ((s->kind == Stmt::NodeDecl ||
                    s->kind == Stmt::IsolateDecl) && s->block) {
            for (const auto& inner : s->block->body)
                if (inner && inner->kind == Stmt::FnDecl &&
                    protos.insert(inner->name).second) {
                    trace_line(inner->span);
                    line(fn_signature(inner.get()) + ";");
                }
        }
    }
}

void CodeGen::define_fns(Stmt* root) {
    if (!root) return;
    for (const auto& s : root->body) {
        if (!s) continue;

        if (s->kind == Stmt::FnDecl) {
            emit_fn(s.get());
            continue;
        }

        // node/isolate: Linux-модель — модуль как задача.
        //   * его функции поднимаются в проект (видны всем файлам);
        //   * его инструкции образуют тело задачи, которая стартует
        //     в начале main и всегда join-ится перед его выходом —
        //     программа не завершается раньше своих задач («systemd-юнит»).
        if (s->kind == Stmt::NodeDecl || s->kind == Stmt::IsolateDecl) {
            if (!s->block) continue;

            // функции узла — обычные функции проекта (межфайловые дубли ловим)
            bool has_fn = false;
            for (const auto& inner : s->block->body) {
                if (!inner || inner->kind != Stmt::FnDecl) continue;
                has_fn = true;
                if (!taken_.insert(inner->name).second) {
                    saw_error_ = true;
                    dg_.error("K3001",
                              "имя '" + inner->name + "' объявлено в двух местах "
                              "проекта — для бэкенда это один и тот же C++ "
                              "идентификатор",
                              inner->span)
                        .hint("переименуйте функцию в узле '" + s->name + "'")
                        .emit();
                    continue;
                }
                emit_fn(inner.get());
            }

            // инструкции тела узла -> отдельная задача-функция
            std::vector<Stmt*> plain;
            for (const auto& inner : s->block->body)
                if (inner && inner->kind != Stmt::FnDecl) plain.push_back(inner.get());
            if (plain.empty() && !has_fn) continue; // пустой узел — не задача

            std::string fname =
                "kn_iso_body_" + std::to_string(iso_jobs_.size());
            map_vars_ = map_vars_base_;
            entry_vars_ = entry_vars_base_;
            chan_vars_ = chan_vars_base_; // L-12
            line("");
            trace_line(s->span);
            line("void " + fname + "() {");
            ind_++;
            for (Stmt* st : plain) gen_stmt(st);
            ind_--;
            line("}");
            iso_jobs_.push_back(fname);
            (void)has_fn;
        }
    }
}

void CodeGen::define_entry(Stmt* root) {
    if (!root) return;
    // G-8: entry ровно один на проект — второй в ТОМ ЖЕ файле раньше
    // молча игнорировался (K3002 ловил только межфайловую пару).
    Stmt* entry = nullptr;
    Stmt* extra_entry = nullptr;
    for (const auto& s : root->body) {
        if (s && s->kind == Stmt::AppEntry) {
            if (!entry) entry = s.get();
            else if (!extra_entry) extra_entry = s.get();
        }
    }
    if (!entry) return;
    if (entry_done_) {
        saw_error_ = true;
        dg_.error("K3002", "в проекте несколько app_entry — в собранной программе "
                           "может быть только одна точка входа",
                  entry->span)
            .hint("оставьте app_entry в одном файле")
            .emit();
        return;
    }
    entry_done_ = true;
    if (extra_entry) {
        saw_error_ = true;
        dg_.error("K3002", "в проекте несколько app_entry — в собранной программе "
                           "может быть только одна точка входа",
                  extra_entry->span)
            .hint("оставьте app_entry в одном файле")
            .emit();
    }
    // Задачи узлов стартуют вместе с приложением — как systemd-юниты.
    for (const auto& job : iso_jobs_) {
        line("");
        line("std::thread " + job + "_t(" + job + ");");
    }
    line("");
    trace_line(entry->span);
    // G-5: у app_entry тоже своя область поверх глобального снимка.
    map_vars_ = map_vars_base_;
    entry_vars_ = entry_vars_base_;
    chan_vars_ = chan_vars_base_; // L-12
    if (need_args_) {
        // S-1: sys.args() нужен argc/argv; без него сигнатура main прежняя.
        line("int main(int argc, char** argv) {");
    } else {
        line("int main() {");
    }
    ind_++;
    fn_depth_++;
    if (need_args_) line("kn::set_program_args(argc, argv);");
    if (entry->block) gen_body(entry->block->body);
    fn_depth_--;
    // приложение не завершается раньше своих задач
    for (const auto& job : iso_jobs_) {
        line(job + "_t.join();");
    }
    line("return 0;");
    ind_--;
    line("}");
}

std::string stem_of(const std::string& path) {
    size_t a = path.find_last_of('/');
    std::string file = a == std::string::npos ? path : path.substr(a + 1);
    size_t d = file.find_last_of('.');
    return d == std::string::npos ? file : file.substr(0, d);
}

} // namespace kinii
