#pragma once
// Таблица символов и результаты семантического анализа.

#include "kinii/ast.h"
#include "kinii/common.h"
#include "kinii/type.h"

#include <map>
#include <memory>
#include <string>
#include <vector>

namespace kinii {

class DiagnosticEngine;

// Один символ: переменная, функция, структура, перечисление, поле.
// Тип символа — разрешённый Type (T-1); nullptr = ещё не вычислен.
// Для Fn type — Type::Fn с сигнатурой; для Struct — Type::Struct с полями.
struct Symbol {
    enum Kind { Var, Const, Fn, Struct, Enum, Field, Param, Builtin };
    Kind kind = Var;

    std::string name;
    TypePtr type;
    bool is_const = false;
    bool is_pub = false;
    bool is_priv = false;    // priv: виден только своему файлу (T-11)
    bool is_node = false;    // объявлен через node (подсказки LSP/кодоген)
    bool is_isolate = false; // объявлен через isolate
    bool used = false;       // пригодится оптимизатору (мёртвый код)

    // Где объявлен (для ссылок между файлами: «объявлен здесь»)
    FileId file = kNoFile;
    Span span;

    // Для Enum: имена вариантов в порядке объявления.
    std::vector<std::string> enum_items;
};

// Область видимости: стек вложенных блоков.
struct Scope {
    std::map<std::string, Symbol> syms;
    Scope* parent = nullptr; // сырой указатель — стеком владеет Sema (vector)

    Symbol* find(const std::string& name);
    const Symbol* find(const std::string& name) const;
};

// Результат семантики одного файла.
struct FileSema {
    FileId file = kNoFile;
    std::string path;                        // путь файла (для сообщений)
    std::vector<std::string> imports;        // пути импорта как в коде
    std::vector<FileId> imported_ids;        // FileId реально подключённых файлов
    std::map<std::string, Symbol> top_decls; // всё верхнеуровневое этого файла
};

// Состояние семантики всего проекта.
struct SemaResult {
    std::vector<FileSema> files;
    std::map<std::string, Symbol> global; // все верхнеуровневые объявления проекта
    bool project_wide = false; // «как в C#»: выбранные файлы видят друг друга сами,
                               // import не обязателен
    size_t unknown_symbols = 0;
};

// Семантический проход по одному файлу (диагностики уходят в dg).
// collect_only=true — фаза сбора T-7: только верхнеуровневые объявления
// (типы и fn-сигнатуры) в top_decls/global, тела не проверяются.
void run_sema(FileId fid, const StmtP& ast, DiagnosticEngine& dg, SemaResult& res,
              bool collect_only = false);

} // namespace kinii
