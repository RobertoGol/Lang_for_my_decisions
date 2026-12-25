// LSP-сервер kinic: Language Server Protocol поверх stdio (JSON-RPC 2.0,
// фреймы Content-Length). Без внешних зависимостей: свой мини-JSON и
// свой цикл чтения. Поддерживает:
//   initialize / initialized / shutdown / exit
//   textDocument/didOpen, didChange (полный текст), didClose
//   textDocument/publishDiagnostics — после каждого изменения файла
//
// Синхронизация преднамеренно полная (не инкрементальная) — язык маленький,
// файлы маленькие: это дешевле и честнее, чем диффать текст в C++.

#include "kinii/diagnostic.h"
#include "kinii/version.h" // D-4.3: версия из одного места
#include "kinii/driver.h"
#include "kinii/fmt.h"
#include "kinii/lexer.h"
#include "kinii/parser.h"
#include "kinii/sema.h"

#include <algorithm>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iostream>
#include <map>
#include <set>
#include <sstream>
#include <string>
#include <vector>

#ifdef _WIN32
#include <fcntl.h>
#include <io.h>
#endif

namespace kinii {
namespace {

// ---------- мини-JSON ----------

struct Json {
    enum Kind { Null, Bool, Num, Str, Arr, Obj } kind = Null;
    bool b = false;
    double n = 0;
    std::string s;
    std::vector<Json> arr;
    std::vector<std::pair<std::string, Json>> obj;
};

struct Parser {
    const std::string& src;
    size_t p = 0;

    void ws() {
        while (p < src.size() &&
               (src[p] == ' ' || src[p] == '\t' || src[p] == '\n' || src[p] == '\r'))
            p++;
    }
    bool peek(char c) { return p < src.size() && src[p] == c; }

    Json value() {
        Json v;
        ws();
        if (p >= src.size()) return v;
        char c = src[p];
        if (c == '{') return object();
        if (c == '[') return array();
        if (c == '"') {
            v.kind = Json::Str;
            v.s = string();
            return v;
        }
        if (c == 't') { p += 4; v.kind = Json::Bool; v.b = true; return v; }
        if (c == 'f') { p += 5; v.kind = Json::Bool; v.b = false; return v; }
        if (c == 'n') { p += 4; return v; }
        return number();
    }
    Json object() {
        Json v;
        v.kind = Json::Obj;
        p++;
        ws();
        if (peek('}')) { p++; return v; }
        while (p < src.size()) {
            ws();
            Json k = value();
            ws();
            if (peek(':')) p++;
            Json val = value();
            v.obj.push_back({k.s, std::move(val)});
            ws();
            if (peek(',')) { p++; continue; }
            if (peek('}')) { p++; break; }
            break;
        }
        return v;
    }
    Json array() {
        Json v;
        v.kind = Json::Arr;
        p++;
        ws();
        if (peek(']')) { p++; return v; }
        while (p < src.size()) {
            v.arr.push_back(value());
            ws();
            if (peek(',')) { p++; continue; }
            if (peek(']')) { p++; break; }
            break;
        }
        return v;
    }
    std::string string() {
        std::string r;
        p++;
        while (p < src.size() && src[p] != '"') {
            char c = src[p];
            if (c == '\\' && p + 1 < src.size()) {
                char n = src[p + 1];
                if (n == 'n') { r += '\n'; p += 2; }
                else if (n == 't') { r += '\t'; p += 2; }
                else if (n == 'r') { p += 2; }
                else if (n == 'u' && p + 6 <= src.size()) {
                    unsigned code = 0;
                    try { code = std::stoul(src.substr(p + 2, 4), nullptr, 16); } catch (...) {}
                    if (code < 0x80) r += (char)code;
                    else if (code < 0x800) {
                        r += (char)(0xC0 | (code >> 6));
                        r += (char)(0x80 | (code & 0x3F));
                    } else {
                        r += (char)(0xE0 | (code >> 12));
                        r += (char)(0x80 | ((code >> 6) & 0x3F));
                        r += (char)(0x80 | (code & 0x3F));
                    }
                    p += 6;
                } else { r += n; p += 2; }
            } else { r += c; p++; }
        }
        if (p < src.size()) p++; // закрывающая "
        return r;
    }
    Json number() {
        size_t start = p;
        while (p < src.size() && ((src[p] >= '0' && src[p] <= '9') || src[p] == '-' ||
                                  src[p] == '+' || src[p] == '.' || src[p] == 'e' ||
                                  src[p] == 'E'))
            p++;
        Json v;
        if (p > start) {
            v.kind = Json::Num;
            try { v.n = std::stod(src.substr(start, p - start)); } catch (...) {}
        }
        return v;
    }
};

const Json* jf(const Json& obj, const std::string& key) {
    if (obj.kind != Json::Obj) return nullptr;
    for (const auto& kv : obj.obj)
        if (kv.first == key) return &kv.second;
    return nullptr;
}

std::string json_escape(const std::string& s) {
    std::string r;
    for (unsigned char c : s) {
        switch (c) {
            case '"': r += "\\\""; break;
            case '\\': r += "\\\\"; break;
            case '\n': r += "\\n"; break;
            case '\t': r += "\\t"; break;
            case '\r': break;
            default:
                if (c < 0x20) {
                    char buf[8];
                    snprintf(buf, sizeof buf, "\\u%04x", c);
                    r += buf;
                } else {
                    r += (char)c;
                }
        }
    }
    return r;
}

// ---------- встроенная библиотека (описания для подсказок) ----------

// Описания из SPEC.md: то, что не объявляется в коде пользователя.
struct BuiltinDoc {
    std::string match;
    std::string text;
    bool dot_only = false; // находить только как «после точки» (copy.keys), не по одному имени
};

const std::vector<BuiltinDoc>& builtin_docs() {
    static const std::vector<BuiltinDoc> docs = {
        {"print",  "print(a, b, ...) — печатает аргументы подряд и переводит строку"},
        {"len",    "len(x) — длина списка/строки"},
        {"range",  "range(n) — диапазон для for/comp"},
        {"console.print", "console.print(a, b, ...) — то же, что print (имя для [SYS]-слоя)"},
        {"console.read_input", "console.read_input(\"подсказка\") — строка со стандартного ввода"},
        {"console.read_line",  "console.read_line() — строка со стандартного ввода"},
        {"sys.exit", "sys.exit(code) — завершить программу с кодом выхода"},
        {"sys.time.now", "sys.time.now() — время в миллисекундах (u64)"},
        {"sys.rnd.next", "sys.rnd.next(n) — случайное число 0..n-1"},
        {"u8",  "u8 — беззнаковое, 1 байт"},
        {"u16", "u16 — беззнаковое, 2 байта"},
        {"u32", "u32 — беззнаковое, 4 байта"},
        {"u64", "u64 — беззнаковое, 8 байт"},
        {"string", "string — строка (в бэкенде std::string)"},
        {"bool",   "bool — да/нет"},
        {"list",   "list<T> — динамический список"},
        {"map",    "map<K, V> — словарь; тип обязателен: let map<string, u32> цены = [\"хлеб\": 50];"},
        {"node",   "node — узел: функции видны всему проекту; инструкции тела работают своим потоком"},
        {"isolate","isolate — изолят: отдельный поток; app_entry всегда дожидается его (join)"},
        // члены словаря: только как «m.keys» — свои fn keys() не перекрываем
        {"keys",     "m.keys() — list<K>: все ключи словаря", true},
        {"values",   "m.values() — list<V>: все значения словаря", true},
        {"contains", "m.contains(ключ) — есть ли ключ в словаре (bool)", true},
        {"remove",   "m.remove(ключ) — убрать пару по ключу", true},
        {"size",     "m.size — число пар (тоже даёт len(m))", true},
    };
    return docs;
}

std::string builtin_hover(const std::string& name) {
    // полный путь: "sys.time.now" — или последний сегмент: "sys", "u32"
    for (const auto& d : builtin_docs())
        if (name == d.match) return d.text;
    size_t dot = name.rfind('.');
    if (dot != std::string::npos) {
        std::string seg = name.substr(dot + 1);
        for (const auto& d : builtin_docs())
            if (seg == d.match && (d.dot_only || name.find('.') != std::string::npos))
                return d.text;
    }
    return "";
}

std::string jstr(const std::string& s) { return "\"" + json_escape(s) + "\""; }

std::string jint(long long n) {
    std::ostringstream ss;
    ss << n;
    return ss.str();
}

// ---------- фрейминг ----------

void send(const std::string& body) {
    std::cout << "Content-Length: " << body.size() << "\r\n\r\n" << body;
    std::cout.flush();
}

// ---------- позиции и пути ----------

std::string uri_to_path(const std::string& uri) {
    const std::string pref = "file:///";
    std::string p = uri;
#if defined(_WIN32)
    if (p.rfind(pref, 0) == 0) p = p.substr(pref.size());
    // drive-буква: /G:/proj → G:/proj
    if (p.size() > 2 && p[0] == '/' && p[2] == ':') p = p.substr(1);
#else
    if (p.rfind("file://", 0) == 0) p = p.substr(7);
#endif
    std::string out;
    for (size_t i = 0; i < p.size(); ++i) {
        if (p[i] == '%' && i + 2 < p.size()) {
            try {
                out += (char)std::stoul(p.substr(i + 1, 2), nullptr, 16);
                i += 2;
                continue;
            } catch (...) {}
        }
        out += p[i];
    }
    return out;
}

std::string path_to_uri(const std::string& path) {
    // POSIX-путь уже начинается с '/': file:// + /abs = file:///abs (не четыре!).
    std::string r = (!path.empty() && path[0] == '/') ? "file://" : "file:///";
    for (unsigned char c : path) {
        switch (c) {
            case ' ': r += "%20"; break;
            case '\"': r += "%22"; break;
            case '\\': r += "/"; break;
            default: r += (char)c;
        }
    }
    return r;
}

// LSP: строки 0-базные; символы — в UTF-16 единицах (у нас — кодпоинты, BMP совпадает).
std::string pos_of(const SourceLocation& l, bool end_marker) {
    long long line = (long long)l.line - 1;
    if (line < 0) line = 0;
    long long col = (long long)l.col - 1;
    if (col < 0) col = 0;
    if (end_marker) col += 1; // конец диапазона — сразу после символа
    return "{\"line\":" + jint(line) + ",\"character\":" + jint(col) + "}";
}

std::string range_of(const Span& sp) {
    return "{\"start\":" + pos_of(sp.begin, false) + ",\"end\":" + pos_of(sp.end, true) +
           "}";
}

std::string severity_of(Sev s) {
    switch (s) {
        case Sev::Error: return "1";
        case Sev::Warning: return "2";
        default: return "3";
    }
}

// ---------- публикация диагностик ----------

void publish(const DiagnosticEngine& diags, const std::string& uri) {
    // E-5.1: диагностики группируются по файлу своей позиции и публикуются
    // в URI именно этого файла — ошибка импортированного файла не прячется
    // в диагностику открытого, а уходит соседнему URI сама.
    std::string path = uri_to_path(uri);
    std::map<std::string, std::vector<size_t>> by_path;
    const auto& all = diags.all();
    for (size_t i = 0; i < all.size(); ++i) {
        if (all[i].primary.file == kNoFile) continue;
        std::string dp = diags.file_path(all[i].primary.file);
        if (!dp.empty()) by_path[dp].push_back(i);
    }
    auto emit = [&](const std::string& u, const std::string& p) {
        std::string items;
        bool first = true;
        auto it = by_path.find(p);
        if (it != by_path.end()) {
            for (size_t idx : it->second) {
                const auto& d = all[idx];
                if (!first) items += ",";
                first = false;
                std::string item = "{\"range\":" + range_of(d.primary) +
                                   ",\"severity\":" + severity_of(d.sev) +
                                   ",\"code\":\"" + json_escape(d.code) +
                                   "\",\"source\":\"kinic\",\"message\":" + jstr(d.message);
                std::string rels;
                for (const auto& l : d.labels) {
                    if (l.span.file == kNoFile || l.span.file == d.primary.file) continue;
                    std::string other = diags.file_path(l.span.file);
                    if (other.empty()) continue;
                    if (!rels.empty()) rels += ",";
                    rels += "{\"location\":{\"uri\":" + jstr(path_to_uri(other)) +
                            ",\"range\":" + range_of(l.span) +
                            "},\"message\":" + jstr(l.text) + "}";
                }
                if (!rels.empty()) item += ",\"relatedInformation\":[" + rels + "]";
                item += "}";
                items += item;
            }
        }
        send("{\"jsonrpc\":\"2.0\",\"method\":\"textDocument/publishDiagnostics\"," 
             "\"params\":{\"uri\":" + jstr(u) +
             ",\"diagnostics\":[" + items + "]}}");
    };
    emit(uri, path); // свой URI — всегда (пустой список чистит старые)
    for (const auto& kv : by_path)
        if (kv.first != path) emit(path_to_uri(kv.first), kv.first);
}

// согласованный забег компиляции по одному файлу
void check_file(const std::string& path, const std::string& uri,
                const std::string& text) {
    DiagnosticEngine diags;
    SemaResult sema;
    sema.project_wide = true;
    Driver driver(diags, sema);
    driver.set_source_override(path, text);
    Span empty;
    driver.compile(path, empty);
    driver.finalize();
    publish(diags, uri);
}

// ---------- подсказка под строкой (textDocument/hover) ----------

// Ответ на запрос с id.
void respond(const Json& id, const std::string& result_json) {
    std::string body = "{\"jsonrpc\":\"2.0\",\"id\":";
    if (id.kind == Json::Num) body += jint((long long)id.n);
    else if (id.kind == Json::Str) body += jstr(id.s);
    else body += "0";
    body += ",\"result\":" + result_json + "}";
    send(body);
}

// Документы, о которых сервер знает (didOpen/didChange), — hover без диска.
std::map<std::string, std::string> g_open_docs;
std::string g_root_path; // из initialize (rootUri/workspaceFolders)

std::string join_comma(const std::vector<std::string>& v) {
    std::string r;
    for (size_t i = 0; i < v.size(); ++i) {
        if (i) r += ", ";
        r += v[i];
    }
    return r;
}

std::string type_to_text(const TypeExpr* t) {
    if (!t) return "";
    switch (t->kind) {
        case TypeExpr::Named: return t->name;
        case TypeExpr::Cell:
            return (t->name.empty() ? "cell" : "cell:" + t->name);
        case TypeExpr::List:
            return "list<" + type_to_text(t->elem.get()) + ">";
        case TypeExpr::Map:
            return "map<" + type_to_text(t->elem.get()) + ", " +
                   type_to_text(t->val.get()) + ">";
        case TypeExpr::Array:
            return type_to_text(t->elem.get()) + "[" + std::to_string(t->array_len) + "]";
    }
    return "?";
}

// Объявление по имени поверх AST (в т.ч. функции, поднятые из node/isolate).
const Stmt* find_decl(const Stmt* root, const std::string& name) {
    if (!root) return nullptr;
    for (const auto& s : root->body) {
        if (s && s->name == name) return s.get();
        if (s && (s->kind == Stmt::NodeDecl || s->kind == Stmt::IsolateDecl) &&
            s->block) {
            for (const auto& inner : s->block->body)
                if (inner && inner->kind == Stmt::FnDecl && inner->name == name)
                    return inner.get();
        }
    }
    return nullptr;
}

// ---------- hover для перебора (for pair in …) ----------

// Всё, что в файле объявлено с явным типом map<K, V> (в т.ч. в телах):
// имя -> «K\x1FV». Нужны для подписи .key/.value у записей перебора.
void collect_map_lets(const Stmt* s, std::map<std::string, std::string>& out) {
    if (!s) return;
    if ((s->kind == Stmt::Let || s->kind == Stmt::Const) && s->type &&
        s->type->kind == TypeExpr::Map && !s->name.empty())
        out[s->name] = type_to_text(s->type->elem.get()) + "\x1F" +
                       type_to_text(s->type->val.get());
    for (const auto& b : s->body) collect_map_lets(b.get(), out);
    if (s->block) collect_map_lets(s->block.get(), out);
    for (const auto& c : s->cases)
        for (const auto& b : c.body) collect_map_lets(b.get(), out);
}

// Источник перебора ближайшего (внутреннего) цикла «for base in …»,
// тело которого содержит (ln, cl). "" — если такой цикл не найден
// или источник — не простое имя (m.keys() и т.п.).
std::string for_source_at(const Stmt* root, const std::string& base,
                          uint32_t ln, uint32_t cl) {
    if (!root) return "";
    std::string best;
    Span best_span;
    std::function<void(const Stmt*)> walk = [&](const Stmt* s) {
        if (!s) return;
        if (s->kind == Stmt::ForIn && s->name == base &&
            s->span.begin.line <= ln && ln <= s->span.end.line &&
            !s->kids.empty() && s->kids[0] &&
            s->kids[0]->kind == Expr::Ident) {
            bool better =
                best.empty() || s->span.begin.line > best_span.begin.line ||
                (s->span.begin.line == best_span.begin.line &&
                 s->span.begin.col >= best_span.begin.col);
            if (better) {
                best = s->kids[0]->text;
                best_span = s->span;
            }
        }
        for (const auto& b : s->body) walk(b.get());
        if (s->block) walk(s->block.get());
        for (const auto& c : s->cases)
            for (const auto& b : c.body) walk(b.get());
    };
    walk(root);
    return best;
}

std::string render_fn_sig(const Stmt& s) {
    std::string r = s.is_pub ? "pub fn " : "fn ";
    r += s.name + "(";
    for (size_t i = 0; i < s.params.size(); ++i) {
        if (i) r += ", ";
        r += s.params[i].name;
        if (s.params[i].type) r += ": " + type_to_text(s.params[i].type.get());
    }
    r += ")";
    if (s.ret) r += " -> " + type_to_text(s.ret.get());
    return r;
}

std::string render_struct_sig(const Stmt& s) {
    std::string r = "struct " + s.name + " { ";
    for (size_t i = 0; i < s.fields.size(); ++i) {
        if (i) r += "; ";
        r += s.fields[i].name;
        if (s.fields[i].type) r += ": " + type_to_text(s.fields[i].type.get());
    }
    r += (s.fields.empty() ? "}" : " }");
    return r;
}

std::string render_enum_sig(const Stmt& s) {
    return "enum " + s.name + " { " + join_comma(s.enum_items) + " }";
}

// Имя файла без каталога — для «объявлен в файле X».
std::string file_name_of(const std::string& path) {
    size_t s = path.find_last_of('/');
    return s == std::string::npos ? path : path.substr(s + 1);
}

// Основной расчёт подсказки: имя под курсором → что оно такое → markdown.
// Если сказать нечего — честный null.
void hover_at(const std::string& path, const std::string& uri,
              const std::string& text, long long line, long long col,
              const Json& id) {
    DiagnosticEngine diags;
    SemaResult sema;
    sema.project_wide = true;
    Driver driver(diags, sema);
    driver.set_source_override(path, text);
    Span empty;
    FileId hfid = driver.compile(path, empty);
    driver.finalize();
    if (hfid == kNoFile) { respond(id, "null"); return; }
    publish(diags, uri); // диагностики не отстают и при подсказке

    // Токен под курсором (позиции LSP 0-базные → KINII 1-базные).
    uint32_t ln = (uint32_t)(line + 1);
    uint32_t cl = (uint32_t)(col + 1);

    DiagnosticEngine lex_diags; // ошибки лексера тихо: их уже показал check
    FileId lex_fid = lex_diags.add_file(path, text);
    std::vector<Token> toks = lex_file(lex_fid, text, lex_diags);

    long long hit = -1;
    for (size_t i = 0; i < toks.size(); ++i) {
        const Token& t = toks[i];
        if (t.type == Tok::Eof) break;
        bool after_begin =
            (t.begin.line < ln) || (t.begin.line == ln && t.begin.col <= cl);
        bool before_end =
            (t.end.line > ln) || (t.end.line == ln && t.end.col >= cl);
        if (after_begin && before_end) { hit = (long long)i; break; }
    }
    if (hit < 0 || toks[(size_t)hit].type != Tok::Ident) {
        respond(id, "null");
        return;
    }
    const std::string name = toks[(size_t)hit].text;

    // Полный путь через точки: hover на "now" у sys.time.now → "sys.time.now".
    std::string dotted = name;
    {
        size_t a = (size_t)hit;
        while (a >= 2 && toks[a - 1].type == Tok::Dot &&
               toks[a - 2].type == Tok::Ident)
            a -= 2;
        std::string chain = toks[a].text;
        size_t k = a;
        while (k < (size_t)hit) {
            k += 2; // Dot, Ident
            chain += "." + toks[k].text;
        }
        size_t r = (size_t)hit + 1;
        while (r + 1 < toks.size() && toks[r].type == Tok::Dot &&
               toks[r + 1].type == Tok::Ident) {
            chain += "." + toks[r + 1].text;
            r += 2;
        }
        if (chain.size() > dotted.size()) dotted = chain;
    }

    // 1) Встроенная библиотека (полный путь, затем просто имя).
    std::string info = builtin_hover(dotted);
    std::string decl_note;
    if (info.empty()) {
        // 2) Таблица символов проекта.
        const Symbol* sym = nullptr;
        const FileSema* decl_file = nullptr;
        if (hfid < sema.files.size()) {
            auto it = sema.files[hfid].top_decls.find(name);
            if (it != sema.files[hfid].top_decls.end()) {
                sym = &it->second;
                decl_file = &sema.files[hfid];
            }
        }
        if (!sym) {
            auto it = sema.global.find(name);
            if (it != sema.global.end()) {
                sym = &it->second;
                if (sym->file < sema.files.size())
                    decl_file = &sema.files[sym->file];
            }
        }
        auto sym_type_text = [](const Symbol* s) -> std::string {
            if (!s || !s->type || s->type->kind == Type::Unknown) return "";
            return type_to_text(s->type.get());
        };
        if (sym) {
            if (sym->kind == Symbol::Field) {
                // в таблице поля лежат как "Point.x"
                size_t d = sym->name.find('.');
                std::string owner =
                    d == std::string::npos ? "" : sym->name.substr(0, d);
                info = "поле '" + name + "' структуры " + owner +
                       (sym_type_text(sym).empty() ? "" : " — " + sym_type_text(sym));
            } else {
                const Stmt* def = find_decl(driver.ast_of(sym->file), name);
                switch (sym->kind) {
                    case Symbol::Fn:
                        if (def && def->kind == Stmt::FnDecl) {
                            info = render_fn_sig(*def);
                        } else {
                            info = "fn " + name + "()";
                            if (sym->type && sym->type->kind == Type::Fn &&
                                sym->type->fn_ret &&
                                sym->type->fn_ret->kind != Type::Void)
                                info += " -> " + type_to_text(sym->type->fn_ret.get());
                        }
                        break;
                    case Symbol::Struct:
                        if (sym->is_node || sym->is_isolate) {
                            const std::string word = sym->is_node ? "node" : "isolate";
                            for (const auto& d : builtin_docs())
                                if (d.match == word) info = d.text;
                            info = word + " " + name +
                                   (info.empty() ? "" : " — " + info);
                        } else {
                            info = def ? render_struct_sig(*def) : "struct " + name;
                        }
                        break;
                    case Symbol::Enum:
                        info = def ? render_enum_sig(*def) : "enum " + name;
                        break;
                    case Symbol::Var:
                    case Symbol::Const:
                        info = (sym->is_const ? "const " : "let ") + name +
                               (sym_type_text(sym).empty()
                                    ? " (тип выводится сам)"
                                    : (": " + sym_type_text(sym)));
                        break;
                    default:
                        info = name + (sym_type_text(sym).empty() ? "" : " — " + sym_type_text(sym));
                }
            }
            if (sym->span.file != kNoFile && sym->span.begin.line) {
                decl_note = sym->file == hfid
                                ? "объявлен в этом файле, строка " +
                                      std::to_string((unsigned)sym->span.begin.line)
                                : "объявлен в файле '" +
                                      (decl_file ? file_name_of(decl_file->path)
                                                 : "") +
                                      "', строка " +
                                      std::to_string((unsigned)sym->span.begin.line);
            }
        }
    }

    // Переменная перебора и её поля .key/.value: локальные имена живут в
    // scope'ах семантики, в общей таблице их нет — ищем честно по AST.
    if (info.empty()) {
        std::map<std::string, std::string> maps;
        collect_map_lets(driver.ast_of(hfid), maps);
        std::string src = for_source_at(driver.ast_of(hfid), name, ln, cl);
        if (!src.empty()) {
            auto it = maps.find(src);
            if (it != maps.end()) {
                size_t sep = it->second.find('\x1F');
                std::string kt = it->second.substr(0, sep);
                std::string vt = it->second.substr(sep + 1);
                info = "for " + name + " — запись словаря map<" + kt + ", " + vt +
                       ">\n" + name + ".key — ключ (" + kt + ")\n" + name +
                       ".value — значение (" + vt + ")";
            } else {
                info = "for " + name + " — элемент перебора '" + src + "'";
            }
        }
    }

    // hover на pair.key / pair.value у записи перебора.
    if (info.empty() && dotted != name) {
        size_t d = dotted.rfind('.');
        std::string base = d == std::string::npos ? "" : dotted.substr(0, d);
        std::string field = d == std::string::npos ? "" : dotted.substr(d + 1);
        if (!base.empty() && (field == "key" || field == "value")) {
            std::map<std::string, std::string> maps;
            collect_map_lets(driver.ast_of(hfid), maps);
            std::string src = for_source_at(driver.ast_of(hfid), base, ln, cl);
            auto it = maps.find(src);
            if (!src.empty() && it != maps.end()) {
                size_t sep = it->second.find('\x1F');
                info = field == "key"
                           ? "ключ записи '" + base + "' (" +
                                 it->second.substr(0, sep) + ")"
                           : "значение записи '" + base + "' (" +
                                 it->second.substr(sep + 1) + ")";
            }
        }
    }

    if (info.empty()) { respond(id, "null"); return; }

    std::string md = "```kinii\n" + info + "\n```";
    if (!decl_note.empty()) md += "\n\n" + decl_note;
    respond(id,
            "{\"contents\":{\"kind\":\"markdown\",\"value\":\"" +
                json_escape(md) + "\"}}");
}

// ---------- переход к определению (textDocument/definition) ----------

// Относительные пути у импортированных файлов подключаются к каталогу
// запрошенного файла — иначе VS Code ищет util.ctos в корне диска.
std::string abs_from_request(const std::string& request_path, const std::string& decl_path) {
    if (decl_path.empty()) return decl_path;
    if (decl_path[0] == '/' || decl_path.find(':') != std::string::npos) return decl_path;
    size_t s = request_path.find_last_of('/');
    std::string dir = s == std::string::npos ? std::string() : request_path.substr(0, s);
    return dir.empty() ? decl_path : dir + "/" + decl_path;
}

// Имя под курсором → где оно объявлено (обычный Location для F12).
void definition_at(const std::string& path, const std::string& uri,
                   const std::string& text, long long line, long long col,
                   const Json& id) {
    DiagnosticEngine diags;
    SemaResult sema;
    sema.project_wide = true;
    Driver driver(diags, sema);
    driver.set_source_override(path, text);
    Span empty;
    FileId hfid = driver.compile(path, empty);
    driver.finalize();
    if (hfid == kNoFile) { respond(id, "null"); return; }
    publish(diags, uri);

    uint32_t ln = (uint32_t)(line + 1);
    uint32_t cl = (uint32_t)(col + 1);

    DiagnosticEngine lex_diags;
    FileId lex_fid = lex_diags.add_file(path, text);
    std::vector<Token> toks = lex_file(lex_fid, text, lex_diags);

    long long hit = -1;
    for (size_t i = 0; i < toks.size(); ++i) {
        const Token& t = toks[i];
        if (t.type == Tok::Eof) break;
        bool after_begin =
            (t.begin.line < ln) || (t.begin.line == ln && t.begin.col <= cl);
        bool before_end =
            (t.end.line > ln) || (t.end.line == ln && t.end.col >= cl);
        if (after_begin && before_end) { hit = (long long)i; break; }
    }
    if (hit < 0 || toks[(size_t)hit].type != Tok::Ident) { respond(id, "null"); return; }
    const std::string name = toks[(size_t)hit].text;

    // Только имена проекта: встроенная библиотека (print, sys.*) не прыгает —
    // её «определение» живёт в рантайме, честно отдаём null.
    const Symbol* sym = nullptr;
    if (hfid < sema.files.size()) {
        auto it = sema.files[hfid].top_decls.find(name);
        if (it != sema.files[hfid].top_decls.end()) sym = &it->second;
    }
    if (!sym) {
        auto it = sema.global.find(name);
        if (it != sema.global.end()) sym = &it->second;
    }
    if (!sym || sym->span.file == kNoFile || sym->span.begin.line == 0 ||
        sym->file >= sema.files.size()) {
        respond(id, "null");
        return;
    }
    // Прыжок — на ИМЯ объявления (sym->span всегда держит имя, см. sema::declare).
    std::string target = sym->file == hfid
                             ? uri
                             : path_to_uri(abs_from_request(
                                   path, sema.files[sym->file].path));
    respond(id, "{\"uri\":" + jstr(target) + ",\"range\":" + range_of(sym->span) + "}");
}

// ---------- цикл ----------

bool read_headers(size_t& content_len) {
    content_len = 0;
    std::string key;
    while (std::cin) {
        std::string line;
        int c;
        while ((c = std::cin.get()) != EOF) {
            if (c == '\n') break;
            if (c != '\r') line += (char)c;
        }
        if (!std::cin) return false;
        if (line.empty()) return true; // конец заголовков
        size_t colon = line.find(':');
        if (colon != std::string::npos) {
            std::string name = line.substr(0, colon);
            std::string val = line.substr(colon + 1);
            // убираем пробелы в начале
            size_t k = val.find_first_not_of(' ');
            if (k != std::string::npos) val = val.substr(k);
            if (name == "Content-Length")
                try { content_len = std::stoul(val); } catch (...) { return false; }
        }
    }
    return false;
}

// ---------- E-фаза: completion / formatting / references / rename ----------

void respond_error(const Json& id, long long code, const std::string& msg) {
    std::string body = "{\"jsonrpc\":\"2.0\",\"id\":";
    if (id.kind == Json::Num) body += jint((long long)id.n);
    else if (id.kind == Json::Str) body += jstr(id.s);
    else body += "0";
    body += ",\"error\":{\"code\":" + jint(code) + ",\"message\":" + jstr(msg) + "}}";
    send(body);
}

FileId compile_doc(const std::string& path, const std::string& text,
                   DiagnosticEngine& diags, SemaResult& sema, Driver& driver) {
    driver.set_source_override(path, text);
    Span empty;
    FileId fid = driver.compile(path, empty);
    driver.finalize();
    return fid;
}

// Индекс токена под курсором (1-базные линия/колонка), -1 — нет.
long long token_at(const std::vector<Token>& toks, uint32_t ln, uint32_t cl) {
    for (size_t i = 0; i < toks.size(); ++i) {
        const Token& t = toks[i];
        if (t.type == Tok::Eof) break;
        bool after_begin = (t.begin.line < ln) || (t.begin.line == ln && t.begin.col <= cl);
        bool before_end = (t.end.line > ln) || (t.end.line == ln && t.end.col >= cl);
        if (after_begin && before_end) return (long long)i;
    }
    return -1;
}

// Диапазон токена в LSP: begin.col/end.col лексера — 1-базные, end эксклюзивен.
std::string tok_range(const Token& t) {
    return "{\"start\":{\"line\":" + jint((long long)t.begin.line - 1) +
           ",\"character\":" + jint((long long)t.begin.col - 1) +
           "},\"end\":{\"line\":" + jint((long long)t.end.line - 1) +
           ",\"character\":" + jint((long long)t.end.col - 1) + "}}";
}

bool valid_new_name(const std::string& n) {
    if (n.empty()) return false;
    auto lead_ok = [](unsigned char c) {
        return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || c == '_' || c >= 0x80;
    };
    auto cont_ok = [&](unsigned char c) { return lead_ok(c) || (c >= '0' && c <= '9'); };
    if (!lead_ok((unsigned char)n[0])) return false;
    for (size_t i = 1; i < n.size(); ++i)
        if (!cont_ok((unsigned char)n[i])) return false;
    static const std::set<std::string> kw = {
        "fn", "let", "const", "if", "else", "while", "for", "in", "return",
        "break", "continue", "struct", "enum", "app_entry", "node", "isolate",
        "import", "pub", "priv", "true", "false", "decide", "match", "case"};
    return !kw.count(n);
}

// Корпус проекта для references/rename: открытые буферы важнее диска.
std::map<std::string, std::string> corpus_texts(
    const std::vector<std::string>& extra_paths) {
    std::map<std::string, std::string> out;
    for (const auto& kv : g_open_docs) out[uri_to_path(kv.first)] = kv.second;
    auto add_disk = [&](const std::string& p) {
        if (out.count(p)) return;
        std::ifstream in(p, std::ios::binary);
        if (!in) return;
        std::ostringstream ss;
        ss << in.rdbuf();
        out[p] = ss.str();
    };
    for (const auto& p : extra_paths) add_disk(p);
    std::error_code ec;
    if (!g_root_path.empty() && std::filesystem::is_directory(g_root_path, ec)) {
        for (auto it = std::filesystem::recursive_directory_iterator(
                 g_root_path, std::filesystem::directory_options::skip_permission_denied, ec);
             !ec && it != std::filesystem::recursive_directory_iterator();
             it.increment(ec)) {
            if (ec) break;
            if (it.depth() > 6) { it.disable_recursion_pending(); continue; }
            if (!it->is_regular_file(ec)) continue;
            std::string ext = it->path().extension().string();
            if (ext == ".vc" || ext == ".ctos") add_disk(it->path().string());
            if (out.size() > 600) break;
        }
    }
    return out;
}

struct OccInfo {
    std::string uri;
    std::string range;
    std::string path;
    long long line = 0, col = 0;
};

// Все вхождения имени по корпусу. Токенный поиск: комментарии и строки не
// считаются. field_mode=true — только позиции после точки (поля).
std::vector<OccInfo> find_occurrences(const std::map<std::string, std::string>& corpus,
                                      const std::string& name, bool field_mode) {
    std::vector<OccInfo> out;
    for (const auto& kv : corpus) {
        DiagnosticEngine ld;
        FileId fid = ld.add_file(kv.first, kv.second);
        std::vector<Token> toks = lex_file(fid, kv.second, ld);
        for (size_t i = 0; i < toks.size(); ++i) {
            const Token& t = toks[i];
            if (t.type != Tok::Ident || t.text != name) continue;
            bool after_dot = i >= 1 && toks[i - 1].type == Tok::Dot;
            if (field_mode != after_dot) continue;
            OccInfo o;
            o.uri = path_to_uri(kv.first);
            o.path = kv.first;
            o.line = (long long)t.begin.line - 1;
            o.col = (long long)t.begin.col - 1;
            o.range = tok_range(t);
            out.push_back(o);
        }
    }
    return out;
}

// Имя+режим поля под курсором; пустое имя — токена нет.
bool word_at(const std::string& path, const std::string& text, long long line,
             long long col, std::string& name, bool& field_mode) {
    DiagnosticEngine ld;
    FileId fid = ld.add_file(path, text);
    std::vector<Token> toks = lex_file(fid, text, ld);
    long long hit = token_at(toks, (uint32_t)(line + 1), (uint32_t)(col + 1));
    if (hit < 0 || toks[(size_t)hit].type != Tok::Ident) return false;
    name = toks[(size_t)hit].text;
    field_mode = hit >= 1 && toks[(size_t)hit - 1].type == Tok::Dot;
    return true;
}

std::vector<std::string> corpus_paths_of(const Driver& driver, const SemaResult& sema) {
    std::vector<std::string> out;
    for (const auto& f : sema.files)
        if (!f.path.empty()) out.push_back(f.path);
    for (FileId fid = 0; fid < 100000; ++fid) {
        // driver отдаёт пути только через sema.files; больше источников нет.
        break;
    }
    (void)driver;
    return out;
}

// ---------- completion ----------

std::string comp_item(const std::string& label, int kind, const std::string& detail,
                      const std::string& doc) {
    std::string s = "{\"label\":" + jstr(label) + ",\"kind\":" + jint(kind);
    if (!detail.empty()) s += ",\"detail\":" + jstr(detail);
    if (!doc.empty())
        s += ",\"documentation\":{\"kind\":\"markdown\",\"value\":" + jstr(doc) + "}";
    return s + "}";
}

// Локалы файла из AST: имена всех let/const/параметров; отдельно — явные
// именованные типы и категории list/map. Точность скоупов не обещаем —
// это подсказка, а не проверка (её дело — sema).
void collect_ast_locals(const Stmt* s, std::map<std::string, std::string>& named,
                        std::map<std::string, std::string>& cats,
                        std::vector<std::string>& names) {
    if (!s) return;
    auto note = [&](const std::string& nm, const TypeExpr* t) {
        if (nm.empty() || !t) return;
        if (t->kind == TypeExpr::Named) named[nm] = t->name;
        else if (t->kind == TypeExpr::List) cats[nm] = "list";
        else if (t->kind == TypeExpr::Map) cats[nm] = "map";
    };
    if ((s->kind == Stmt::Let || s->kind == Stmt::Const) && !s->name.empty()) {
        names.push_back(s->name);
        note(s->name, s->type.get());
        // Без аннотации категорию подсказывает литерал-инициализатор.
        if (!s->type && s->init) {
            if (s->init->kind == Expr::Str) cats[s->name] = "string";
            else if (s->init->kind == Expr::ListLit) cats[s->name] = "list";
            else if (s->init->kind == Expr::MapLit) cats[s->name] = "map";
        }
    }
    if (s->kind == Stmt::FnDecl)
        for (const auto& p : s->params) {
            names.push_back(p.name);
            note(p.name, p.type.get());
        }
    for (const auto& b : s->body) collect_ast_locals(b.get(), named, cats, names);
    for (const auto& b : s->else_body) collect_ast_locals(b.get(), named, cats, names);
    if (s->block) collect_ast_locals(s->block.get(), named, cats, names);
    for (const auto& c : s->cases)
        for (const auto& b : c.body) collect_ast_locals(b.get(), named, cats, names);
}

bool is_ident_char(char ch) {
    unsigned char u = (unsigned char)ch;
    return (u >= 'A' && u <= 'Z') || (u >= 'a' && u <= 'z') || (u >= '0' && u <= '9') ||
           u == '_' || u >= 0x80;
}

// Цепочка идентификаторов перед точкой s[dotpos]=='.
std::vector<std::string> ident_chain_before(const std::string& s, size_t dotpos) {
    std::vector<std::string> rev;
    size_t p = dotpos;
    while (true) {
        size_t b = p;
        while (b > 0 && is_ident_char(s[b - 1])) --b;
        if (b == p) break;
        rev.push_back(s.substr(b, p - b));
        if (b == 0 || s[b - 1] != '.') break;
        p = b - 1;
        if (p == 0) break;
    }
    std::reverse(rev.begin(), rev.end());
    return rev;
}

void completion_at(const std::string& path, const std::string& uri,
                   const std::string& text, long long line, long long col,
                   const Json& id) {
    DiagnosticEngine diags;
    SemaResult sema;
    sema.project_wide = true;
    Driver driver(diags, sema);
    FileId fid = compile_doc(path, text, diags, sema, driver);
    publish(diags, uri);

    std::vector<std::string> lines;
    {
        std::string cur;
        for (char c : text) {
            if (c == '\n') { lines.push_back(cur); cur.clear(); }
            else cur += c;
        }
        lines.push_back(cur);
    }
    std::string cur =
        (line >= 0 && (size_t)line < lines.size()) ? lines[(size_t)line] : "";
    long long cc = col < 0 ? 0 : col;
    if (cc > (long long)cur.size()) cc = (long long)cur.size();
    std::string prefix = cur.substr(0, (size_t)cc);

    struct Item { std::string label; int kind; std::string detail; std::string doc; };
    std::vector<Item> items;
    auto add = [&](const std::string& l, int kind, const std::string& detail = "",
                   const std::string& doc = "") {
        for (const auto& it : items)
            if (it.label == l) return;
        items.push_back({l, kind, detail, doc});
    };
    auto add_methods = [&](const std::vector<std::pair<std::string, std::string>>& ms) {
        for (const auto& m : ms) add(m.first, 2, m.second);
    };
    static const std::vector<std::pair<std::string, std::string>> kStringMethods = {
        {"len", "len() — длина строки"}, {"contains", "contains(s) — есть подстрока"},
        {"starts_with", "starts_with(s) — начинается с"}, {"ends_with", "ends_with(s) — заканчивается на"},
        {"trim", "trim() — без пробелов по краям"}, {"replace", "replace(a, b) — заменить все"},
        {"split", "split(sep) — разрезать в list<string>"}};
    static const std::vector<std::pair<std::string, std::string>> kListMethods = {
        {"len", "len() — число элементов"}, {"push", "push(x) — добавить в конец"},
        {"pop", "pop() — снять последний (пустой — panic)"}, {"clear", "clear() — убрать всё"},
        {"sort", "sort() — по возрастанию на месте"}, {"join", "join(sep) — в строку (list<string>)"},
        {"contains", "contains(x) — есть элемент"}};
    static const std::vector<std::pair<std::string, std::string>> kMapMethods = {
        {"size", "size — число пар"}, {"contains", "contains(k) — есть ключ"},
        {"remove", "remove(k) — убрать пару"}, {"keys", "keys() — list<K>"},
        {"values", "values() — list<V>"}, {"get_or", "get_or(k, def) — значение или default"}};

    auto sym_of = [&](const std::string& nm) -> const Symbol* {
        if (fid != kNoFile && fid < sema.files.size()) {
            auto it = sema.files[fid].top_decls.find(nm);
            if (it != sema.files[fid].top_decls.end()) return &it->second;
        }
        auto it = sema.global.find(nm);
        return it == sema.global.end() ? nullptr : &it->second;
    };
    auto add_struct_fields = [&](const std::string& sname) {
        const Symbol* ss = sym_of(sname);
        if (ss && ss->type && ss->type->kind == Type::Struct)
            for (const auto& f : ss->type->fields)
                add(f.first, 5, "поле " + sname + " — " + type_to_text(f.second.get()));
    };

    // Контекст: точка?
    bool after_dot = false;
    size_t dotpos = std::string::npos;
    if (!prefix.empty() && prefix.back() == '.') {
        dotpos = prefix.size() - 1;
        after_dot = true;
    } else {
        size_t b = prefix.size();
        while (b > 0 && is_ident_char(prefix[b - 1])) --b;
        if (b < prefix.size() && b > 0 && prefix[b - 1] == '.') {
            dotpos = b - 1;
            after_dot = true;
        }
    }

    if (after_dot) {
        std::vector<std::string> chain = ident_chain_before(prefix, dotpos);
        if (chain.size() == 1 && (chain[0] == "sys")) {
            add("exit", 3, "sys.exit(code)");
            add("time", 9, "sys.time — время");
            add("rnd", 9, "sys.rnd — случайность");
            add("sleep", 3, "sys.sleep(ms)");
            add("args", 3, "sys.args() — аргументы программы");
            add("fs", 9, "sys.fs — файлы (FsResult)");
        } else if (chain.size() == 2 && chain[0] == "sys" && chain[1] == "time") {
            add("now", 3, "sys.time.now() -> u64", builtin_hover("sys.time.now"));
        } else if (chain.size() == 2 && chain[0] == "sys" && chain[1] == "rnd") {
            add("next", 3, "sys.rnd.next(n) -> u32 (не крипто)", builtin_hover("sys.rnd.next"));
        } else if (chain.size() == 2 && chain[0] == "sys" && chain[1] == "fs") {
            add("read", 3, "sys.fs.read(path) -> FsResult");
            add("write", 3, "sys.fs.write(path, text) -> FsResult");
            add("append", 3, "sys.fs.append(path, text) -> FsResult");
            add("exists", 3, "sys.fs.exists(path) -> bool");
        } else if (chain.size() == 1 && chain[0] == "console") {
            add("print", 3, "console.print(...)");
            add("read_input", 3, "console.read_input(подсказка?) -> string");
            add("read_line", 3, "console.read_line() -> string");
            add("read_int", 3, "console.read_int(подсказка?) -> i64");
        } else if (chain.size() == 1) {
            const std::string& base = chain[0];
            bool done = false;
            const Symbol* bs = sym_of(base);
            if (bs && bs->type) {
                const Type& bt = *bs->type;
                if (bt.kind == Type::Struct) { add_struct_fields(base); done = true; }
                else if (bt.kind == Type::String) { add_methods(kStringMethods); done = true; }
                else if (bt.kind == Type::List) { add_methods(kListMethods); done = true; }
                else if (bt.kind == Type::Map) { add_methods(kMapMethods); done = true; }
            }
            if (!done) {
                std::map<std::string, std::string> named, cats;
                std::vector<std::string> names;
                const Stmt* ast = fid != kNoFile ? driver.ast_of(fid) : nullptr;
                collect_ast_locals(ast, named, cats, names);
                auto nit = named.find(base);
                if (nit != named.end()) {
                    if (nit->second == "string") { add_methods(kStringMethods); done = true; }
                    else { add_struct_fields(nit->second); done = true; }
                }
                if (!done) {
                    auto cit = cats.find(base);
                    if (cit != cats.end()) {
                        if (cit->second == "string") { add_methods(kStringMethods); done = true; }
                        else if (cit->second == "list") { add_methods(kListMethods); done = true; }
                        else if (cit->second == "map") { add_methods(kMapMethods); done = true; }
                    }
                }
                if (!done && ast) {
                    std::map<std::string, std::string> maps;
                    collect_map_lets(ast, maps);
                    std::string src = for_source_at(ast, base, (uint32_t)(line + 1),
                                                    (uint32_t)(col + 1));
                    auto mit = maps.find(src);
                    if (!src.empty() && mit != maps.end()) {
                        size_t sep = mit->second.find('\x1F');
                        add("key", 5, "ключ записи map<" + mit->second.substr(0, sep) + ", " +
                                          mit->second.substr(sep + 1) + ">");
                        add("value", 5, "значение записи map<" + mit->second.substr(0, sep) + ", " +
                                            mit->second.substr(sep + 1) + ">");
                    }
                }
            }
        }
        // цепочки длиннее/неизвестные: честно пусто, а не мусор
    } else {
        // Идентификаторный контекст: scope + проект + builtin + типы + ключевые слова.
        {
            std::map<std::string, std::string> named, cats;
            std::vector<std::string> names;
            const Stmt* ast = fid != kNoFile ? driver.ast_of(fid) : nullptr;
            collect_ast_locals(ast, named, cats, names);
            for (const auto& n : names) {
                std::string det = "локальная";
                auto it = named.find(n);
                if (it != named.end()) det = it->second;
                add(n, 6, det);
            }
        }
        auto add_global = [&](const Symbol* s) {
            if (!s) return;
            switch (s->kind) {
                case Symbol::Fn: {
                    std::string det = "fn " + s->name;
                    const Stmt* def = find_decl(driver.ast_of(s->file), s->name);
                    if (def && def->kind == Stmt::FnDecl) det = render_fn_sig(*def);
                    add(s->name, 3, det);
                    break;
                }
                case Symbol::Struct: add(s->name, 22, "struct " + s->name); break;
                case Symbol::Enum: add(s->name, 13, "enum " + s->name); break;
                case Symbol::Var: add(s->name, 6, "let " + s->name); break;
                case Symbol::Const: add(s->name, 21, "const " + s->name); break;
                default: break; // поля — только после точки
            }
        };
        if (fid != kNoFile && fid < sema.files.size())
            for (const auto& kv : sema.files[fid].top_decls) add_global(&kv.second);
        for (const auto& kv : sema.global) add_global(&kv.second);
        add("sys", 9, "sys.* — система (exit/time/rnd/sleep/args/fs)");
        add("console", 9, "console.* — консоль");
        for (const char* b : {"print", "len", "write", "panic", "to_int", "to_string",
                              "min", "max", "abs", "pow_int"})
            add(b, 3, builtin_hover(b));
        for (const char* t : {"u8", "u16", "u32", "u64", "i8", "i16", "i32", "i64",
                              "string", "bool", "char", "list", "map", "ptr"})
            add(t, 25, builtin_hover(t));
        for (const char* k : {"fn", "let", "const", "if", "else", "while", "for", "in",
                              "return", "break", "continue", "struct", "enum", "import",
                              "pub", "priv", "app_entry", "node", "isolate", "true",
                              "false", "decide", "match", "case"})
            add(k, 14, "");
    }

    std::string arr = "[";
    bool first = true;
    for (const auto& it : items) {
        if (!first) arr += ",";
        first = false;
        arr += comp_item(it.label, it.kind, it.detail, it.doc);
    }
    arr += "]";
    respond(id, "{\"isIncomplete\":false,\"items\":" + arr + "}");
}

// ---------- formatting ----------

void formatting_at(const std::string& path, const std::string& uri,
                   const std::string& text, const Json& id) {
    (void)uri;
    DiagnosticEngine diags;
    FileId fid = diags.add_file(path, text);
    std::vector<Token> toks = lex_file(fid, text, diags);
    StmtP prog = parse_file(fid, toks, diags);
    (void)prog;
    if (diags.had_errors()) {
        // Битый код не форматируем молча (E-7.2): null = «правка не предлагается».
        respond(id, "null");
        return;
    }
    std::string pretty = format_source(fid, text);
    if (pretty == text) {
        respond(id, "[]");
        return;
    }
    long long lines = 0, lastcol = 0;
    for (char c : text) {
        if (c == '\n') { ++lines; lastcol = 0; }
        else ++lastcol;
    }
    std::string edit = "{\"range\":{\"start\":{\"line\":0,\"character\":0},\"end\":{\"line\":" +
                       jint(lines) + ",\"character\":" + jint(lastcol) +
                       "}},\"newText\":" + jstr(pretty) + "}";
    respond(id, "[" + edit + "]");
}

// ---------- references / rename ----------

void references_at(const std::string& path, const std::string& uri,
                   const std::string& text, long long line, long long col,
                   const Json& id, bool include_declaration) {
    (void)uri;
    std::string name;
    bool field_mode = false;
    if (!word_at(path, text, line, col, name, field_mode)) {
        respond(id, "null");
        return;
    }
    DiagnosticEngine diags;
    SemaResult sema;
    sema.project_wide = true;
    Driver driver(diags, sema);
    compile_doc(path, text, diags, sema, driver);
    auto corpus = corpus_texts(corpus_paths_of(driver, sema));
    auto occs = find_occurrences(corpus, name, field_mode);
    // includeDeclaration=false: выбрасываем само объявление из таблицы символов.
    long long decl_line = -1, decl_col = -1;
    std::string decl_path;
    if (!include_declaration) {
        auto it = sema.global.find(name);
        if (it != sema.global.end() && it->second.span.begin.line) {
            decl_line = (long long)it->second.span.begin.line - 1;
            decl_col = (long long)it->second.span.begin.col - 1;
            decl_path = diags.file_path(it->second.span.file);
        }
    }
    std::string arr = "[";
    bool first = true;
    for (const auto& o : occs) {
        if (!include_declaration && o.path == decl_path && o.line == decl_line &&
            o.col == decl_col)
            continue;
        if (!first) arr += ",";
        first = false;
        arr += "{\"uri\":" + jstr(o.uri) + ",\"range\":" + o.range + "}";
    }
    arr += "]";
    respond(id, arr);
}

void rename_at(const std::string& path, const std::string& uri, const std::string& text,
               long long line, long long col, const std::string& new_name,
               const Json& id) {
    (void)uri;
    if (!valid_new_name(new_name)) {
        respond_error(id, -32602, "некорректное имя для переименования: '" + new_name + "'");
        return;
    }
    std::string name;
    bool field_mode = false;
    if (!word_at(path, text, line, col, name, field_mode)) {
        respond(id, "{\"changes\":{}}");
        return;
    }
    if (name == new_name) {
        respond(id, "{\"changes\":{}}");
        return;
    }
    DiagnosticEngine diags;
    SemaResult sema;
    sema.project_wide = true;
    Driver driver(diags, sema);
    compile_doc(path, text, diags, sema, driver);
    auto corpus = corpus_texts(corpus_paths_of(driver, sema));
    auto occs = find_occurrences(corpus, name, field_mode);
    std::map<std::string, std::string> by_uri;
    for (const auto& o : occs) {
        std::string edit = "{\"range\":" + o.range + ",\"newText\":" + jstr(new_name) + "}";
        auto it = by_uri.find(o.uri);
        if (it == by_uri.end()) by_uri[o.uri] = edit;
        else it->second += "," + edit;
    }
    std::string changes = "{";
    bool first = true;
    for (const auto& kv : by_uri) {
        if (!first) changes += ",";
        first = false;
        changes += jstr(kv.first) + ":[" + kv.second + "]";
    }
    changes += "}";
    respond(id, "{\"changes\":" + changes + "}");
}


int run() {
    // На Windows stdio по умолчанию в текстовом режиме: он портит \r\n из
    // фреймов Content-Length. Переводим stdin/stdout в бинарный режим.
#ifdef _WIN32
    _setmode(_fileno(stdin), _O_BINARY);
    _setmode(_fileno(stdout), _O_BINARY);
#endif

    std::cerr << "kinic lsp: готов\n";

    while (true) {
        size_t len = 0;
        if (!read_headers(len)) return 0;
        std::string body(len, '\0');
        if (len) std::cin.read(&body[0], (std::streamsize)len);
        if (!std::cin) return 0;

        Parser ps{body};
        Json m = ps.value();
        if (m.kind != Json::Obj) continue;

        const Json* method = jf(m, "method");
        const Json* idv = jf(m, "id");

        // ответные сообщения клиента игнорируем
        if (!method) continue;
        const std::string& name = method->s;

        if (name == "initialize") {
            const Json* iparams = jf(m, "params");
            if (iparams && iparams->kind == Json::Obj) {
                const Json* ru = jf(*iparams, "rootUri");
                if (ru && ru->kind == Json::Str && !ru->s.empty())
                    g_root_path = uri_to_path(ru->s);
                else {
                    const Json* wf = jf(*iparams, "workspaceFolders");
                    if (wf && wf->kind == Json::Arr && !wf->arr.empty()) {
                        const Json* u0 = jf(wf->arr[0], "uri");
                        if (u0 && u0->kind == Json::Str)
                            g_root_path = uri_to_path(u0->s);
                    }
                }
            }
            const Json* id = idv;
            if (id)
                respond(*id,
                        "{\"capabilities\":{"
                        "\"textDocumentSync\":{\"openClose\":true,\"change\":1},"
                        "\"hoverProvider\":true,"
                        "\"definitionProvider\":true,"
                        "\"completionProvider\":{\"triggerCharacters\":[\".\"]},"
                        "\"formattingProvider\":true,"
                        "\"referencesProvider\":true,"
                        "\"renameProvider\":true"
                        "},\"serverInfo\":{\"name\":\"kinic\",\"version\":\"" + std::string(kinii::kKiniiVersion) + "\"}}");
            continue;
        }
        if (name == "initialized") continue;
        if (name == "shutdown") {
            if (idv) respond(*idv, "null");
            continue;
        }
        if (name == "exit") return 0;

        const Json* params = jf(m, "params");
        if (!params) continue;

        if (name == "textDocument/didOpen") {
            const Json* td = jf(*params, "textDocument");
            if (!td) continue;
            std::string uri = td->kind == Json::Obj ? jf(*td, "uri") ? jf(*td, "uri")->s : ""
                                                           : "";
            std::string text;
            const Json* tx = jf(*td, "text");
            if (tx && tx->kind == Json::Str) text = tx->s;
            if (!uri.empty()) {
                g_open_docs[uri] = text;
                check_file(uri_to_path(uri), uri, text);
            }
            continue;
        }

        if (name == "textDocument/didChange") {
            const Json* td = jf(*params, "textDocument");
            const Json* changes = jf(*params, "contentChanges");
            if (!td || !changes || changes->arr.empty()) continue;
            std::string uri = jf(*td, "uri") ? jf(*td, "uri")->s : "";
            const Json* tx = jf(changes->arr.back(), "text");
            if (tx && tx->kind == Json::Str && !uri.empty()) {
                g_open_docs[uri] = tx->s;
                check_file(uri_to_path(uri), uri, tx->s);
            }
            continue;
        }

        if (name == "textDocument/definition") {
            const Json* td = jf(*params, "textDocument");
            const Json* pos = jf(*params, "position");
            const Json* id = idv;
            if (!id) continue;
            std::string uri = td && td->kind == Json::Obj
                                  ? (jf(*td, "uri") ? jf(*td, "uri")->s : "")
                                  : "";
            auto doc = g_open_docs.find(uri);
            std::string text =
                doc != g_open_docs.end() ? doc->second : std::string();
            if (text.empty() || !pos || pos->kind != Json::Obj) {
                respond(*id, "null");
                continue;
            }
            long long line = 0, chr = 0;
            const Json* jline = jf(*pos, "line");
            const Json* jchar = jf(*pos, "character");
            if (jline && jline->kind == Json::Num) line = (long long)jline->n;
            if (jchar && jchar->kind == Json::Num) chr = (long long)jchar->n;
            definition_at(uri_to_path(uri), uri, text, line, chr, *id);
            continue;
        }

        if (name == "textDocument/hover") {
            const Json* td = jf(*params, "textDocument");
            const Json* pos = jf(*params, "position");
            const Json* id = idv;
            if (!id) continue; // hover — всегда запрос, id обязателен
            std::string uri = td && td->kind == Json::Obj
                                  ? (jf(*td, "uri") ? jf(*td, "uri")->s : "")
                                  : "";
            auto doc = g_open_docs.find(uri);
            std::string text =
                doc != g_open_docs.end() ? doc->second : std::string();
            if (text.empty() || !pos || pos->kind != Json::Obj) {
                respond(*id, "null");
                continue;
            }
            long long line = 0, chr = 0;
            const Json* jline = jf(*pos, "line");
            const Json* jchar = jf(*pos, "character");
            if (jline && jline->kind == Json::Num) line = (long long)jline->n;
            if (jchar && jchar->kind == Json::Num) chr = (long long)jchar->n;
            hover_at(uri_to_path(uri), uri, text, line, chr, *id);
            continue;
        }

        if (name == "workspace/didChangeWatchedFiles") {
            // E-4.2: внешние изменения проекта переопрашиваются — изменившиеся
            // файлы читаются с диска, все открытые перепроверяются целиком.
            std::vector<std::string> changed;
            const Json* changes = jf(*params, "changes");
            if (changes && changes->kind == Json::Arr)
                for (const auto& ch : changes->arr) {
                    const Json* u = jf(ch, "uri");
                    if (u && u->kind == Json::Str) changed.push_back(u->s);
                }
            for (const auto& u : changed) {
                std::string pth = uri_to_path(u);
                auto it = g_open_docs.find(u);
                if (it != g_open_docs.end()) {
                    check_file(pth, u, it->second);
                } else {
                    std::ifstream in(pth, std::ios::binary);
                    if (in) {
                        std::ostringstream ss;
                        ss << in.rdbuf();
                        check_file(pth, u, ss.str());
                    }
                }
            }
            for (const auto& kv : g_open_docs) {
                bool dup = false;
                for (const auto& u : changed)
                    if (u == kv.first) dup = true;
                if (!dup) check_file(uri_to_path(kv.first), kv.first, kv.second);
            }
            continue;
        }

        if (name == "textDocument/completion" || name == "textDocument/formatting" ||
            name == "textDocument/references" || name == "textDocument/rename") {
            const Json* td = jf(*params, "textDocument");
            const Json* pos = jf(*params, "position");
            const Json* id = idv;
            if (!id) continue;
            std::string uri = td && td->kind == Json::Obj ? jf(*td, "uri") ? jf(*td, "uri")->s : "" : "";
            auto doc = g_open_docs.find(uri);
            std::string text = doc != g_open_docs.end() ? doc->second : std::string();
            std::string path = uri_to_path(uri);
            if (name == "textDocument/formatting") {
                formatting_at(path, uri, text, *id);
                continue;
            }
            long long line = 0, chr = 0;
            if (pos && pos->kind == Json::Obj) {
                const Json* jline = jf(*pos, "line");
                const Json* jchar = jf(*pos, "character");
                if (jline && jline->kind == Json::Num) line = (long long)jline->n;
                if (jchar && jchar->kind == Json::Num) chr = (long long)jchar->n;
            }
            if (text.empty() || !pos || pos->kind != Json::Obj) {
                respond(*id, name == "textDocument/rename" ? "{\"changes\":{}}" : "null");
                continue;
            }
            if (name == "textDocument/completion") {
                completion_at(path, uri, text, line, chr, *id);
            } else if (name == "textDocument/references") {
                bool incl = true;
                const Json* ctx = jf(*params, "context");
                if (ctx && ctx->kind == Json::Obj) {
                    const Json* d = jf(*ctx, "includeDeclaration");
                    if (d && d->kind == Json::Bool) incl = d->b;
                }
                references_at(path, uri, text, line, chr, *id, incl);
            } else {
                const Json* nn = jf(*params, "newName");
                std::string new_name = nn && nn->kind == Json::Str ? nn->s : "";
                rename_at(path, uri, text, line, chr, new_name, *id);
            }
            continue;
        }

        if (name == "textDocument/didClose") {
            // подчистим диагностики редактора для закрытого файла
            const Json* td = jf(*params, "textDocument");
            std::string uri = td ? (jf(*td, "uri") ? jf(*td, "uri")->s : "") : "";
            if (!uri.empty())
                send("{\"jsonrpc\":\"2.0\",\"method\":\"textDocument/"
                     "publishDiagnostics\",\"params\":{\"uri\":" + jstr(uri) +
                     ",\"diagnostics\":[]}}");
            continue;
        }

        // всё остальное не критично: тишина
    }
}

} // namespace

int cmd_lsp() { return run(); }

} // namespace kinii
