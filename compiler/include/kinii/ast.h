#pragma once
// AST (абстрактное синтаксическое дерево) KINII.
// Парсер строит дерево, семантика и оптимизатор ходят по нему.

#include "kinii/common.h"
#include <memory>
#include <string>
#include <vector>

namespace kinii {

struct Param;
struct Stmt;

// ---------- Тип ----------
struct TypeExpr {
    enum Kind { Named, Cell, List, Array, Map, Fn, Channel }; // Channel: channel<T> (L-12)
    Kind kind = Named;
    std::string name;                // Named: "u32", "Point"; Cell: модификатор ("" = vocal)
    std::unique_ptr<TypeExpr> elem;  // List<T>: T; Map<K,V>: K; Fn: возврат (null = void)
    std::unique_ptr<TypeExpr> val;   // Map<K,V>: V
    std::vector<std::unique_ptr<TypeExpr>> params; // Fn: типы параметров (L-5)
    uint32_t array_len = 0;          // Array: длина
    Span span;
};

using TypeP = std::unique_ptr<TypeExpr>;

// ---------- Выражение ----------
// Смысл kids зависит от kind (см. parser.cpp):
//   Binary/Unary/Assign: оператор в text; Assign/Unary: [x]; Binary: [lhs, rhs]
//   Ternary: [cond, then, else]
//   Call: [callee, arg1, arg2...]
//   Member: [obj], поле в field
//   Index: [obj, index]
//   ListLit: элементы
//   MapLit: пары [ключ, значение, ключ, значение, ...]
//   StructLit: имя типа в field, имена полей в fields, значения в kids
//   Comprehension: [элемент, источник, условие?], переменная в text
//   Lambda (L-5): параметры в params, возврат в ret_type, тело в body
struct Expr {
    enum Kind {
        Num, Str, Bool, Ident, Char,
        Binary, Unary, Ternary, Assign,
        Call, Member, Index,
        ListLit, MapLit, StructLit, Comprehension,
        Lambda,
    };
    Kind kind;
    Span span;
    std::string text;
    std::string field;
    std::vector<std::unique_ptr<Expr>> kids;
    std::vector<std::string> fields;
    // L-5: лямбда и вызов через переменную.
    std::vector<Param> params;                    // Lambda: параметры
    TypeP ret_type;                               // Lambda: тип возврата (null = void)
    std::vector<std::unique_ptr<Stmt>> body;      // Lambda: тело
    bool callee_is_var = false;                   // Call: вызываемая переменная, не fn (ставит sema)
    bool callee_is_fn = false;                    // Call: вызываемое значение с Fn-типом (fs[i], h.f) — L-5
    bool member_as_callee = false;                // Member: это callee вызова (метод), не свойство — ставит Call-обход sema                    // Call: вызываемое значение с Fn-типом (fs[i], h.f) — L-5
    // S-5.2: Index по словарю в позиции чтения — отсутствующий ключ это
    // panic (kn::map_at), а не молчаливый 0. Ставит sema; plain `=`-цель
    // остаётся вставкой (unchecked operator[]).
    bool map_read_checked = false;

    explicit Expr(Kind k) : kind(k) {}
    // body хранит Stmt (полный тип объявлен ниже) — деструктор определён
    // в parser.cpp, где Stmt уже полон.
    ~Expr();
};

using ExprP = std::unique_ptr<Expr>;

// ---------- Параметр функции ----------
struct Param {
    std::string name;
    TypeP type;
    Span span;
};

// ---------- Поле структуры ----------
struct FieldDecl {
    std::string name;
    TypeP type;
    Span span;
};

// ---------- Инструкция / объявление ----------
struct Stmt {
    enum Kind {
        Let, Const,
        If, While, Loop, ForIn, Decide,
        Return, Break, Continue,
        ExprStmt, Block, AppEntry,
        FnDecl, StructDecl, EnumDecl, NodeDecl, IsolateDecl, Import,
    };
    Kind kind;
    Span span;

    std::string name;              // Let/Const/объявления — имя; Import — путь
    Span name_span;                // спан только имени (для меток «объявлен здесь»)
    TypeP type;                    // Let: тип (null = вывести сам)
    ExprP init;                    // Let/Const — начальное значение

    std::vector<Param> params;     // FnDecl
    TypeP ret;                     // FnDecl
    bool is_pub = false, is_priv = false, is_async = false, is_entry = false, is_handler = false;
    bool is_range = false; // L-6: ForIn вида `for i in lo..hi` (kids = [lo, hi])
    bool range_incl = false; // L-6.1: `lo..=hi` — верхняя граница включается

    std::vector<ExprP> kids;       // If: [cond]; While: [cond]; ForIn: [источник];
                                   // Return: [значение?]; ExprStmt: [выражение]
    std::vector<std::unique_ptr<Stmt>> body;      // Block, ветки if/for/loop, члены node/isolate
    std::vector<std::unique_ptr<Stmt>> else_body; // If: ветка else
    std::unique_ptr<Stmt> block;                  // FnDecl/NodeDecl/IsolateDecl/AppEntry: тело

    struct Case {
        ExprP value;               // null для else
        std::vector<std::unique_ptr<Stmt>> body;
        Span span;
    };
    std::vector<Case> cases;       // Decide

    std::vector<FieldDecl> fields;      // StructDecl
    std::vector<std::string> enum_items; // EnumDecl

    explicit Stmt(Kind k) : kind(k) {}
};

using StmtP = std::unique_ptr<Stmt>;

} // namespace kinii
