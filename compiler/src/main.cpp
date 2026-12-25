
// kinic — компилятор языка KINII (VOID-Core v3).
//
// Команды:
//   kinic lex <файлы...>   — показать разбор на токены (для отладки)
//   kinic check <файлы...> — проверить код: парсер + диагностики
//   kinic opt <файлы...>   — оптимизировать проект с отчётом «что и почему»
//   kinic build <файлы...> [-o x.exe] — собрать exe (генерация C++ + g++ -O2)
//   kinic lsp             — языковой сервер для VS Code (JSON-RPC поверх stdio)
//   kinic version          — версия
//
// Код выхода: 0 — ошибок нет, 1 — есть ошибки.

#include "kinii/codegen.h"
#include "kinii/codegen_ctos.h" // M-2: бэкенд ctos-bc
#include "kinii/diagnostic.h"
#include "kinii/driver.h"
#include "kinii/fmt.h"
#include "kinii/lexer.h"
#include "kinii/optimizer.h"
#include "kinii/parser.h"
#include "kinii/sema.h"
#include "kinii/version.h" // D-4.3: версия из одного места

#include <algorithm>
#include <cerrno>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iomanip>
#include <iostream>
#include <sstream>
#include <string>
#include <vector>

#ifdef _WIN32
#include <io.h>
#include <windows.h>
#define KINIC_ISATTY _isatty
#define KINIC_FILENO _fileno
#else
#include <fcntl.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>
#define KINIC_ISATTY isatty
#define KINIC_FILENO fileno
#endif

// ---- таргет сборки (B-2.2): заготовка кросс-сборки ----
// Пока таргет влияет только на суффикс артефакта (.exe у win); настоящий
// кросс-тулчейн задаётся --cxx. Неизвестный таргет — usage-ошибка (код 2).
enum class Target { Host, Win, Linux };

bool parse_target(const std::string& s, Target& t) {
    if (s == "host") { t = Target::Host; return true; }
    if (s == "win") { t = Target::Win; return true; }
    if (s == "linux") { t = Target::Linux; return true; }
    return false;
}

// ---- бэкенд сборки (M-2): cpp (натив) или ctos-bc (байткод CTOS v1.1) ----
bool parse_backend(const std::string& s, bool& ctos_bc) {
    if (s == "cpp") { ctos_bc = false; return true; }
    if (s == "ctos-bc") { ctos_bc = true; return true; }
    return false;
}

bool target_wants_exe(Target t) {
#ifdef _WIN32
    return t != Target::Linux;
#else
    return t == Target::Win;
#endif
}

// Абсолютный путь (POSIX /, Windows \ или диск C:\ / C:/) — такие в
// project.kinii не префиксуются папкой проекта (B-3.1).
bool is_absolute_path(const std::string& s) {
    if (!s.empty() && (s[0] == '/' || s[0] == '\\')) return true;
    return s.size() >= 2 && s[1] == ':' &&
           ((s[0] >= 'A' && s[0] <= 'Z') || (s[0] >= 'a' && s[0] <= 'z'));
}

// ---- project.kinii: аналог csproj ----
// Файл в папке проекта:
//   // комментарий
//   files: util.ctos, util2.ctos   (общий код для всех сборок)
//   entry: demo.vc                 (один exe на каждый entry)
// Команды без аргументов работают по этому файлу.

struct KiniiProject {
    bool found = false;
    std::vector<std::string> lib;
    std::vector<std::string> entries;
};

void rtrim(std::string& s) {
    while (!s.empty() && (s.back() == ' ' || s.back() == '\t' || s.back() == '\r'))
        s.pop_back();
}

std::string ltrim_str(const std::string& s) {
    size_t k = s.find_first_not_of(" \t");
    return k == std::string::npos ? "" : s.substr(k);
}

bool is_existing_dir(const std::string& path) {
    // директория: аргумент заканчивается на разделитель или реально существует
    if (!path.empty() && (path.back() == '/' || path.back() == '\\')) return true;
    std::error_code ec;
    return std::filesystem::is_directory(path, ec);
}

std::vector<std::string> prefixed(const std::string& dir,
                                  const std::vector<std::string>& v) {
    if (dir.empty() || dir == "." || dir == "./") return v;
    std::vector<std::string> out;
    for (const auto& s : v) {
        if (is_absolute_path(s)) { out.push_back(s); continue; }
        out.push_back(dir + (dir.back() == '/' ? s : "/" + s));
    }
    return out;
}


// ---- глобы project.kinii (B-3.2): ** — сегменты, * — внутри сегмента, ? — символ ----
std::vector<std::string> split_slash(const std::string& s) {
    std::vector<std::string> out;
    size_t a = 0;
    while (a <= s.size()) {
        size_t b = s.find('/', a);
        std::string one = s.substr(a, b == std::string::npos ? std::string::npos : b - a);
        if (!one.empty()) out.push_back(one);
        if (b == std::string::npos) break;
        a = b + 1;
    }
    return out;
}

bool seg_match(const std::string& pat, const std::string& s) {
    size_t p = 0, i = 0, sp = std::string::npos, si = 0;
    while (i < s.size()) {
        if (p < pat.size() && (pat[p] == '?' || pat[p] == s[i])) { ++p; ++i; }
        else if (p < pat.size() && pat[p] == '*') { sp = p++; si = i; }
        else if (sp != std::string::npos) { p = sp + 1; i = ++si; }
        else return false;
    }
    while (p < pat.size() && pat[p] == '*') ++p;
    return p == pat.size();
}

bool glob_match(const std::string& pat, const std::string& path) {
    std::vector<std::string> pp = split_slash(pat), sp = split_slash(path);
    std::function<bool(size_t, size_t)> rec = [&](size_t pi, size_t si) -> bool {
        if (pi == pp.size()) return si == sp.size();
        if (pp[pi] == "**") {
            for (size_t k = si; k <= sp.size(); ++k)
                if (rec(pi + 1, k)) return true;
            return false;
        }
        if (si >= sp.size()) return false;
        return seg_match(pp[pi], sp[si]) && rec(pi + 1, si + 1);
    };
    return rec(0, 0);
}

std::string to_slashes(std::string s) {
    for (char& c : s) if (c == '\\') c = '/';
    return s;
}

// Отрезать префикс папки от пути (префикс может кончаться слэшем, а может нет).
std::string strip_prefix_path(const std::string& p, std::string prefix) {
    while (prefix.size() > 1 && prefix.back() == '/') prefix.pop_back();
    if (p.rfind(prefix, 0) != 0) return p;
    size_t at = prefix.size();
    if (at < p.size() && p[at] == '/') ++at;
    return p.substr(at);
}

// Разворот одного пункта files:/entry: папка → все .vc/.ctos рекурсивно,
// глоб → по маске; обычный файл — как есть. Пути результата — относительно
// папки проекта (абсолютные паттерны остаются абсолютными), отсортированы.
std::vector<std::string> expand_project_item(const std::string& dir,
                                             const std::string& item) {
    namespace fs = std::filesystem;
    std::string base = (dir.empty() || dir == "." || dir == "./") ? "." : dir;
    auto join = [&](const std::string& a, const std::string& b) {
        if (b.empty()) return a;
        if (is_absolute_path(b)) return b;
        return a + (a.back() == '/' ? b : "/" + b);
    };
    auto has_glob = item.find_first_of("*?") != std::string::npos;
    std::error_code ec;
    std::string full = join(base, item);
    if (!has_glob && fs::is_directory(full, ec)) {
        // результат — относительно папки проекта (prefixed() добавит dir сам)
        std::string full_sl = to_slashes(full);
        std::vector<std::string> out;
        for (auto& e : fs::recursive_directory_iterator(full, ec)) {
            if (!e.is_regular_file(ec)) continue;
            std::string p = to_slashes(e.path().string());
            if (!(p.ends_with(".vc") || p.ends_with(".ctos"))) continue;
            std::string sub = strip_prefix_path(p, full_sl);
            out.push_back(join(item, sub));
        }
        std::sort(out.begin(), out.end());
        return out;
    }
    if (has_glob) {
        std::string pat = to_slashes(item);
        // корень обхода — статическая часть паттерна до первого wildcard
        std::string head = pat.substr(0, pat.find_first_of("*?"));
        size_t ls = head.find_last_of('/');
        std::string root_rel = (ls == std::string::npos) ? "" : head.substr(0, ls);
        std::string root = join(base, root_rel);
        if (root_rel.empty() && is_absolute_path(pat)) root = "";
        // для абсолютных паттернов матчим от корня ФС по полному пути
        std::vector<std::string> out;
        for (auto& e : fs::recursive_directory_iterator(root.empty() ? "." : root, ec)) {
            if (!e.is_regular_file(ec)) continue;
            std::string p = to_slashes(e.path().string());
            std::string rel;
            if (is_absolute_path(pat)) rel = p;
            else if (base == ".") rel = strip_prefix_path(p, "./");
            else rel = strip_prefix_path(p, to_slashes(base));
            if (glob_match(pat, rel)) out.push_back(rel);
        }
        std::sort(out.begin(), out.end());
        return out;
    }
    return {item};
}

// Комментарий после значения: '//' в начале или после пробела режет хвост (B-3.3).
std::string strip_inline_comment(std::string s) {
    for (size_t i = 0; i + 1 < s.size(); ++i) {
        if (s[i] == '/' && s[i + 1] == '/' &&
            (i == 0 || s[i - 1] == ' ' || s[i - 1] == '\t')) {
            s.resize(i);
            rtrim(s);
            return s;
        }
    }
    return s;
}

KiniiProject load_project_file(const std::string& dir) {
    KiniiProject p;
    // dir может прийти как "examples", "examples/" или empty
    std::string marker;
    if (dir.empty()) marker = "project.kinii";
    else marker = dir + (dir.back() == '/' ? "project.kinii" : "/project.kinii");
    std::ifstream f(marker);
    if (!f) return p;
    p.found = true;
    std::string line;
    while (std::getline(f, line)) {
        rtrim(line);
        std::string t = ltrim_str(line);
        if (t.empty()) continue;
        if (t.rfind("//", 0) == 0 || t[0] == '#') continue;
        // B-3.1: разделитель — ':' после известного ключа; путь с диском
        // (C:\proj\main.vc) не путается с разделителем.
        std::string key, rest;
        bool known = false;
        for (const char* kn : {"entry", "files"}) {
            std::string name = kn;
            if (t.rfind(name, 0) != 0) continue;
            size_t k = name.size();
            while (k < t.size() && (t[k] == ' ' || t[k] == '\t')) ++k;
            if (k < t.size() && t[k] == ':') {
                key = name;
                rest = t.substr(k + 1);
                known = true;
                break;
            }
        }
        if (!known) continue;
        rest = strip_inline_comment(rest);
        rtrim(rest);
        if (key == "entry") {
            std::string v = ltrim_str(rest);
            if (!v.empty()) p.entries.push_back(v);
        } else if (key == "files") {
            size_t a = 0;
            while (a <= rest.size()) {
                size_t comma = rest.find(',', a);
                std::string one = rest.substr(a, comma == std::string::npos ? rest.size() - a
                                                                            : comma - a);
                rtrim(one);
                one = ltrim_str(one);
                if (!one.empty()) p.lib.push_back(one);
                if (comma == std::string::npos) break;
                a = comma + 1;
            }
        }
    }
    // B-3.2: папки и глобы разворачиваем сразу (пути — относительно dir).
    std::vector<std::string> lib2, ent2;
    for (const auto& it : p.lib)
        for (const auto& x : expand_project_item(dir, it)) lib2.push_back(x);
    for (const auto& it : p.entries)
        for (const auto& x : expand_project_item(dir, it)) ent2.push_back(x);
    p.lib = lib2;
    p.entries = ent2;
    return p;
}

namespace {

bool read_file(const std::string& path, std::string& out) {
    std::ifstream f(path, std::ios::binary);
    if (!f) return false;
    std::ostringstream ss;
    ss << f.rdbuf();
    out = ss.str();
    return true;
}

bool stdout_is_tty() { return KINIC_ISATTY(KINIC_FILENO(stdout)) != 0; }

void print_help(std::ostream& os) {
    os << "kinic — компилятор KINII (VOID-Core v3)\n"
       << "\n"
       << "Быстрый старт:\n"
       << "  kinic check demo.vc           проверить файл\n"
       << "  kinic build demo.vc -o demo   собрать программу demo\n"
       << "  kinic run demo.vc -- a b      собрать и запустить (a b — программе)\n"
       << "\n"
       << "Команды:\n"
       << "  kinic lex <файлы...>          разбор на токены (отладка лексера)\n"
       << "  kinic check <файлы...>        проверить код: лексер + парсер + семантика\n"
       << "  kinic opt <файлы...>          оптимизировать с отчётом «что и почему»\n"
       << "  kinic build <файлы...>        собрать программу (внутри — g++)\n"
       << "  kinic run <файлы...> [-- args...]\n"
       << "                                собрать и запустить; всё после -- идёт\n"
       << "                                программе, её код выхода — код выхода kinic\n"
       << "  kinic test [подстрока]        прогнать регрессионный харнесс; с аргументом —\n"
       << "                                только тесты, чьё имя его содержит\n"
       << "  kinic fmt <файлы...> [-i]     форматировать: в stdout, с -i — на месте;\n"
       << "                                битый код не трогаем (файл остаётся как был)\n"
       << "  kinic lsp                     языковой сервер для VS Code (stdio)\n"
       << "  kinic version                 версия компилятора\n"
       << "  kinic help                    эта справка\n"
       << "\n"
       << "Флаги build и run:\n"
       << "  -o <имя>                      (только build) имя выходного файла\n"
       << "  --cxx <путь>                  внешний компилятор C++ (или env KINII_CXX)\n"
       << "  --target <host|win|linux>     (только build) профиль артефакта; пока влияет\n"
       << "                                на суффикс .exe: win — с .exe, linux — без\n"
       << "  --tiny                        профиль -O1 без исключений и RTTI\n"
       << "  --backend <cpp|ctos-bc>       (только build) cpp — натив, ctos-bc —\n"
       << "                                байткод CTOS v1.1 (docs/ctos-bc-spec.md)\n"
       << "  --freestanding                сборка без CRT (только kernel32)\n"
       << "  --no-opt                      без оптимизатора\n"
       << "  --force                       собрать заново, даже если C++ не менялся\n"
       << "\n"
       << "Общие флаги (до --):\n"
       << "  --no-color                    отключить цвета (иначе: авто)\n"
       << "  --color                       включить цвета принудительно\n"
       << "\n"
       << "Без файлов check/opt/build/run работают по project.kinii:\n"
       << "  files: util.vc, src/**/*.vc   общие файлы (можно папки и глобы)\n"
       << "  entry: demo.vc // вход        своя программа на каждый entry\n"
       << "\n"
       << "Коды выхода:\n"
       << "  0  всё хорошо\n"
       << "  1  ошибки в коде (диагностики компилятора)\n"
       << "  2  ошибка использования (неверные аргументы)\n"
       << "  3  внутренний сбой (нет внешнего компилятора, не запустилась программа)\n";
}

// Форматтер: при inplace — пишем на место, иначе печатаем в stdout.
int cmd_fmt(const std::vector<std::string>& files, bool inplace) {
    for (const auto& path : files) {
        std::string src;
        if (!read_file(path, src)) {
            std::cerr << "kinic fmt: не могу открыть файл: " << path << "\n";
            return 2;
        }
        kinii::DiagnosticEngine diags;
        kinii::FileId fid = diags.add_file(path, src);
        // E-7.2: битый ввод — ошибка ≠0; stdout пуст, файл при -i не трогаем.
        auto toks = kinii::lex_file(fid, src, diags);
        auto prog = kinii::parse_file(fid, toks, diags);
        (void)prog;
        if (diags.had_errors()) {
            diags.render_all(std::cerr, false);
            std::cerr << "kinic fmt: файл не разобран — не форматирую: " << path << "\n";
            return 1;
        }
        std::string pretty = kinii::format_source(fid, src);
        if (inplace) {
            if (pretty != src) {
                std::ofstream out(path, std::ios::binary);
                if (!out) {
                    std::cerr << "kinic fmt: не могу записать файл: " << path << "\n";
                    return 2;
                }
                out << pretty;
            }
            std::cout << "отформатировано: " << path << "\n";
        } else {
            std::cout << pretty;
        }
    }
    return 0;
}

int cmd_lex(const std::vector<std::string>& files, bool color) {
    kinii::DiagnosticEngine diags;

    for (const auto& path : files) {
        std::string src;
        if (!read_file(path, src)) {
            std::cerr << "kinic: не могу открыть файл: " << path << "\n";
            return 2;
        }
        kinii::FileId fid = diags.add_file(path, src);
        std::vector<kinii::Token> toks = kinii::lex_file(fid, src, diags);

        std::cout << "-- " << path << " : " << toks.size() << " токенов --\n";
        for (const auto& t : toks) {
            std::string text = t.text;
            if (text.size() > 40) text = text.substr(0, 37) + "...";
            for (auto& ch : text)
                if (ch == '\n' || ch == '\t') ch = ' ';
            std::cout << std::setw(5) << t.begin.line << ":" << std::left << std::setw(4)
                      << t.begin.col << std::right << "  " << std::setw(10) << std::left
                      << kinii::tok_name(t.type) << std::right << "  " << text << "\n";
        }
        std::cout << "\n";
    }

    // Показываем накопленные диагностики (ошибки с фрагментами кода).
    diags.render_all(std::cout, color);
    if (diags.error_count() > 0)
        std::cout << "итог: " << diags.error_count() << " ошибок(и)\n";
    if (diags.warning_count() > 0)
        std::cout << "итог: " << diags.warning_count() << " предупреждений(е)\n";
    return diags.had_errors() ? 1 : 0;
}

int cmd_check(const std::vector<std::string>& files, bool color) {
    kinii::DiagnosticEngine diags;
    kinii::SemaResult sema;
    sema.project_wide = true; // файлы проекта видят друг друга без import
    kinii::Driver driver(diags, sema);

    for (const auto& path : files) {
        kinii::Span empty;
        driver.compile(path, empty);
    }
    driver.finalize();

    diags.render_all(std::cout, color);
    if (diags.error_count() > 0)
        std::cout << "итог: " << diags.error_count() << " ошибок(и)\n";
    if (diags.warning_count() > 0)
        std::cout << "итог: " << diags.warning_count() << " предупреждений(е)\n";
    if (diags.error_count() == 0 && diags.warning_count() == 0)
        std::cout << "ошибок нет — код корректен (" << sema.files.size() << " файл(ов) проверено)\n";
    return diags.had_errors() ? 1 : 0;
}

int cmd_opt(const std::vector<std::string>& files, bool color) {
    kinii::DiagnosticEngine diags;
    kinii::SemaResult sema;
    sema.project_wide = true;
    kinii::Driver driver(diags, sema);

    for (const auto& path : files) {
        kinii::Span empty;
        driver.compile(path, empty);
    }
    driver.finalize();

    // Оптимизировать можно только корректный код: сначала проверки.
    if (diags.had_errors()) {
        diags.render_all(std::cout, color);
        std::cout << "итог: сначала исправьте ошибки — оптимизировать некорректный код нельзя\n";
        return 1;
    }

    kinii::OptReport rep;
    for (kinii::FileId fid : driver.order()) {
        kinii::Stmt* ast = driver.ast_of(fid);
        if (!ast) continue;
        size_t before = kinii::count_nodes(ast);
        kinii::optimize_file(ast, diags.file_path(fid), rep);
        size_t after = kinii::count_nodes(ast);
        rep.nodes_before += before;
        rep.nodes_after += after;
    }

    // Совет: импорт, из которого не взято ни одного имени.
    for (kinii::FileId fid : driver.order()) {
        kinii::Stmt* ast = driver.ast_of(fid);
        if (!ast || fid >= sema.files.size()) continue;
        std::set<std::string> used;
        kinii::collect_reads(ast, used);
        const auto& fs = sema.files[fid];
        for (kinii::FileId imp : fs.imported_ids) {
            if (imp >= sema.files.size()) continue;
            const auto& top = sema.files[imp].top_decls;
            if (top.empty()) continue; // пустой файл — про импорт ничего не скажем
            bool any_used = false;
            for (const auto& kv : top)
                if (used.count(kv.first)) { any_used = true; break; }
            if (!any_used) {
                rep.actions.push_back(
                    {fs.path, 0,
                     "импорт не используется: ни одно имя из него в этом файле не нужно",
                     kinii::OptKind::Advice});
            }
        }
    }

    if (rep.actions.empty()) {
        std::cout << "оптимизатор: без изменений — код уже компактен\n";
        return 0;
    }

    // Отчёт по файлам (действия приходят в порядке прохождения).
    std::string cur;
    bool first = true;
    for (const auto& a : rep.actions) {
        if (a.file != cur || first) {
            std::cout << a.file << ":\n";
            cur = a.file;
            first = false;
        }
        if (a.line) std::cout << "  строка " << a.line << ": " << a.text << "\n";
        else std::cout << "  " << a.text << "\n";
    }
    std::cout << "итог: изменений " << rep.actions.size() << " (свёрток: " << rep.folded
              << ", мёртвого кода: " << rep.dead << ", веток: " << rep.branches << ")\n";
    if (rep.nodes_before > rep.nodes_after)
        std::cout << "место: узлов AST " << rep.nodes_before << " → " << rep.nodes_after
                  << " (минус " << (rep.nodes_before - rep.nodes_after) << ")\n";
    else
        std::cout << "место: узлов AST без изменений (" << rep.nodes_before << ")\n";
    return 0;
}

// Сборка: kinic build <файлы...> [-o out.exe] [--tiny] [--freestanding]
// B-1: внешний компилятор запускается без shell (argv-массив) — пути с
// пробелами и кавычками не требуют квотирования и не ломаются о shell.
// Компилятор: --cxx <путь> или env KINII_CXX, по умолчанию g++.
// Возврат: код выхода компилятора; -1 — не запустился (spawn_errno задан).
std::string cxx_from_env() {
    const char* e = std::getenv("KINII_CXX");
    return (e && *e) ? std::string(e) : std::string("g++");
}

#ifdef _WIN32
// Правила квотирования командной строки MSVC/CreateProcess.
std::string quote_arg_win(const std::string& a) {
    if (!a.empty() && a.find_first_of(" \t\"") == std::string::npos) return a;
    std::string out = "\"";
    size_t run = 0;
    for (char c : a) {
        if (c == '\\') { ++run; continue; }
        for (size_t i = 0; i < run * 2; ++i) out += '\\';
        run = 0;
        if (c == '"') out += "\\\"";
        else out += c;
    }
    for (size_t i = 0; i < run * 2; ++i) out += '\\';
    out += '"';
    return out;
}

int run_cxx(const std::vector<std::string>& argv, const std::string& log_path,
            int& spawn_errno) {
    spawn_errno = 0;
    HANDLE hlog = CreateFileA(log_path.c_str(), GENERIC_WRITE, FILE_SHARE_READ,
                              nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (hlog == INVALID_HANDLE_VALUE) {
        spawn_errno = static_cast<int>(GetLastError());
        return -1;
    }
    std::string cmdline;
    for (size_t i = 0; i < argv.size(); ++i) {
        if (i) cmdline += ' ';
        cmdline += quote_arg_win(argv[i]);
    }
    STARTUPINFOA si{};
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdInput = GetStdHandle(STD_INPUT_HANDLE);
    si.hStdOutput = GetStdHandle(STD_OUTPUT_HANDLE);
    si.hStdError = hlog;
    PROCESS_INFORMATION pi{};
    BOOL ok = CreateProcessA(nullptr, cmdline.data(), nullptr, nullptr, TRUE, 0,
                             nullptr, nullptr, &si, &pi);
    CloseHandle(hlog);
    if (!ok) {
        spawn_errno = static_cast<int>(GetLastError());
        return -1;
    }
    WaitForSingleObject(pi.hProcess, INFINITE);
    DWORD code = 1;
    GetExitCodeProcess(pi.hProcess, &code);
    CloseHandle(pi.hProcess);
    CloseHandle(pi.hThread);
    return static_cast<int>(code);
}
#else
int run_cxx(const std::vector<std::string>& argv, const std::string& log_path,
            int& spawn_errno) {
    spawn_errno = 0;
    int errpipe[2];
    if (pipe(errpipe) != 0) { spawn_errno = errno; return -1; }
    fcntl(errpipe[1], F_SETFD, FD_CLOEXEC);
    pid_t pid = fork();
    if (pid < 0) {
        spawn_errno = errno;
        close(errpipe[0]);
        close(errpipe[1]);
        return -1;
    }
    if (pid == 0) {
        close(errpipe[0]);
        int fd = open(log_path.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0644);
        if (fd < 0) {
            int e = errno;
            ssize_t w = write(errpipe[1], &e, sizeof(e));
            (void)w;
            _exit(127);
        }
        dup2(fd, 2);
        if (fd > 2) close(fd);
        std::vector<char*> args;
        args.reserve(argv.size() + 1);
        for (const auto& a : argv) args.push_back(const_cast<char*>(a.c_str()));
        args.push_back(nullptr);
        execvp(args[0], args.data());
        int e = errno;
        ssize_t w = write(errpipe[1], &e, sizeof(e));
        (void)w;
        _exit(127);
    }
    close(errpipe[1]);
    int child_errno = 0;
    ssize_t got = read(errpipe[0], &child_errno, sizeof(child_errno));
    close(errpipe[0]);
    int status = 0;
    while (waitpid(pid, &status, 0) < 0) {
        if (errno != EINTR) break;
    }
    if (got == static_cast<ssize_t>(sizeof(child_errno))) {
        spawn_errno = child_errno;
        return -1;
    }
    if (WIFEXITED(status)) return WEXITSTATUS(status);
    return 1;
}
#endif

// Полный конвейер: проверки -> оптимизация -> генерация C++ -> g++ -> exe.
//
// Профиль tiny (для охоты за байтом и будущей freestanding-ОС):
//   -Os                       оптимизация на размер вместо скорости
//   -fno-exceptions -fno-rtti — обработчики исключений и RTTI с их таблицами
//                              не включаются (generated код их не использует)
//   -fno-threadsafe-statics   — статический mt_раблокировки локальных static
//   --gc-sections             — линкер выкидывает неиспользуемые функции/данные
//
// Режим --freestanding (целевая ОС CtOs, 32 МБ RAM, без libc/std):
//   прелюдия только kernel32, честная точка входа _start, урезанный язык
//   (K3001 на string/list/map/read/node). Линкуем: -nostdlib -lkernel32,
//   вход — наша _start.
int cmd_build(const std::vector<std::string>& files, const std::string& out,
              bool color, bool tiny, bool freestanding = false, bool optimize = true,
              const std::string& cxx = "", Target target = Target::Host,
              bool force = false, std::string* built_exe = nullptr,
              bool ctos_bc = false) {
    if (files.empty()) return 0;
    if (!out.empty() && files.size() > 1) {
        std::cerr << "kinic build: -o задаётся для одного входного файла\n";
        return 2;
    }

    kinii::DiagnosticEngine diags;
    kinii::SemaResult sema;
    sema.project_wide = true;
    kinii::Driver driver(diags, sema);

    std::vector<kinii::FileId> entries;
    for (const auto& path : files) {
        kinii::Span empty;
        kinii::FileId fid = driver.compile(path, empty);
        if (fid != kinii::kNoFile) entries.push_back(fid);
    }
    driver.finalize();

    if (diags.had_errors()) {
        diags.render_all(std::cout, color);
        std::cout << "итог: сначала исправьте ошибки — собрать нельзя\n";
        return 1;
    }

    // M-2: бэкенд ctos-bc — свой генератор байткода, C++-путь пропускаем.
    if (ctos_bc) {
        if (freestanding) {
            std::cerr << "kinic build: --backend ctos-bc и --freestanding "
                         "несовместимы (ctos-bc уже без CRT)\n";
            return 2;
        }
        std::vector<const kinii::Stmt*> roots;
        for (kinii::FileId fid : driver.order()) roots.push_back(driver.ast_of(fid));
        std::string bytes;
        if (!kinii::generate_ctos(roots, diags, bytes)) {
            diags.render_all(std::cout, color);
            std::cout << "итог: бэкенд ctos-bc не собрал программу — .ctos не записан\n";
            return 1;
        }
        std::string stem = kinii::stem_of(files[0]);
        std::string ctos_path = out.empty() ? ("kinic_build/" + stem + ".ctos") : out;
        std::filesystem::create_directories("kinic_build");
        std::ofstream f(ctos_path, std::ios::binary);
        if (!f) {
            std::cerr << "kinic build: не могу создать " << ctos_path << "\n";
            return 2;
        }
        f << bytes;
        std::cout << "ctos-bc: собран " << ctos_path << " (" << bytes.size()
                  << " байт, v1.1 + CRC) — запуск: python ctos_vm.py "
                  << ctos_path << "\n";
        return 0;
    }

    // Барьер ДО оптимизации (O-4.2; начался как freestanding-барьер):
    // полная генерация в никуда ловит бэкенд-ошибки (K3001/K3002/K3004)
    // даже в мёртвых ветках — оптимизатор не должен молча «воскресить»
    // отклоняемый бэкендом код, просто удалив его до генерации.
    if (optimize) {
        std::ostringstream sink;
        kinii::CodeGen cg_pre(diags, sink);
        if (freestanding) {
            cg_pre.set_freestanding(true);
            cg_pre.set_freestanding_linux(target == Target::Linux); // N-4
        }
        for (kinii::FileId fid : driver.order())
            cg_pre.scan_features(driver.ast_of(fid));
        cg_pre.begin();
        for (kinii::FileId fid : driver.order())
            cg_pre.declare_types(driver.ast_of(fid));
        for (kinii::FileId fid : driver.order())
            cg_pre.declare_fns(driver.ast_of(fid));
        for (kinii::FileId fid : driver.order())
            cg_pre.define_globals(driver.ast_of(fid));
        cg_pre.snapshot_globals();
        for (kinii::FileId fid : driver.order())
            cg_pre.define_fns(driver.ast_of(fid));
        for (kinii::FileId fid : entries)
            cg_pre.define_entry(driver.ast_of(fid));
        if (!cg_pre.ok() || diags.had_errors()) {
            diags.render_all(std::cout, color);
            std::cout << "итог: "
                      << (freestanding
                              ? "freestanding запрещает использованное — сборки нет, как и должно быть"
                              : "бэкенд отклонил использованное (в т.ч. в мёртвом коде) — сборки нет")
                      << "\n";
            return 1;
        }

        // Оптимизация перед генерацией (правила те же, что у kinic opt).
        kinii::OptReport opt;
        for (kinii::FileId fid : driver.order())
            if (kinii::Stmt* ast = driver.ast_of(fid))
                kinii::optimize_file(ast, diags.file_path(fid), opt);
    }

    // Имя сборки берём у файла с app_entry (в проектах это всегда один входной файл).
    std::string stem;
    for (kinii::FileId fid : entries) {
        const kinii::Stmt* ast = driver.ast_of(fid);
        if (!ast) continue;
        bool has_entry = false;
        for (const auto& s : ast->body)
            if (s && s->kind == kinii::Stmt::AppEntry) { has_entry = true; break; }
        if (has_entry) {
            stem = kinii::stem_of(diags.file_path(fid));
            break;
        }
    }
    if (stem.empty()) stem = kinii::stem_of(diags.file_path(entries.back()));

    // Честная проверка B-10: в проекте без app_entry честной точки входа
    // нет — раньше сборка доезжала до ld и выдавала сырую ошибку
    // «undefined reference to WinMain». Честная K4005 объясняет по-человечески.
    bool any_entry = false;
    kinii::Span entry_span_hint;
    for (kinii::FileId fid : driver.order()) {
        if (kinii::Stmt* ast = driver.ast_of(fid)) {
            for (const auto& s : ast->body)
                if (s && s->kind == kinii::Stmt::AppEntry) { any_entry = true; break; }
            if (entry_span_hint.begin.line == 0) entry_span_hint = ast->span;
            if (any_entry) break;
        }
    }
    if (!any_entry) {
        diags.error("K4005",
                    "в проекте нет app_entry — нечего собирать",
                    entry_span_hint)
            .hint("добавьте честную точку входа: app_entry { ... }")
            .fix("как должно выглядеть:", "app_entry {\n    print(\"привет\");\n}")
            .emit();
        diags.render_all(std::cout, color);
        std::cout << "итог: сначала исправьте ошибки — собрать нельзя\n";
        return 1;
    }

    // Генерация C++ проекта (все единицы загрузки в одну трансляционную).
    // B-8: генерируем в память; .cpp не изменился и exe на месте — внешний
    // компилятор не зовём (--force собирает принудительно).
    std::filesystem::create_directories("kinic_build");
    std::string cpp_path = "kinic_build/" + stem + ".cpp";
    std::string exe_path =
        out.empty() ? "kinic_build/" + stem + (target_wants_exe(target) ? ".exe" : "")
                    : out;

    {
        std::ostringstream gen;
        // «не добавлять ни байта»: сперва сканируем всё, что реально используется
        kinii::CodeGen cg(diags, gen);
        if (freestanding) {
            cg.set_freestanding(true);
            cg.set_freestanding_linux(target == Target::Linux); // N-4
            std::cout << (target == Target::Linux
                              ? "freestanding Linux: без CRT/libc, только syscall'ы ядра; "
                                "запрещённое честно пойдёт в K3001\n"
                              : "freestanding: только kernel32, без CRT/libstdc++; "
                                "запрещённое честно пойдёт в K3001\n");
        }
        for (kinii::FileId fid : driver.order())
            cg.scan_features(driver.ast_of(fid));
        cg.begin();
        for (kinii::FileId fid : driver.order())
            cg.declare_types(driver.ast_of(fid));
        // G-4: прототипы функций ДО глобальных инициализаторов — иначе
        // `let g = init();` упирался в g++ «init was not declared».
        for (kinii::FileId fid : driver.order())
            cg.declare_fns(driver.ast_of(fid));
        for (kinii::FileId fid : driver.order())
            cg.define_globals(driver.ast_of(fid));
        cg.snapshot_globals(); // G-5: база области видимости для тел функций
        for (kinii::FileId fid : driver.order())
            cg.define_fns(driver.ast_of(fid));
        for (kinii::FileId fid : entries)
            cg.define_entry(driver.ast_of(fid));
        if (!cg.ok()) {
            diags.render_all(std::cout, color);
            std::cout << "итог: " << diags.error_count()
                      << " ошибок(и) в поддержке бэкенда — код не собран\n";
            return 1;
        }
        std::string fresh = gen.str();
        std::string existing;
        bool have_cpp = read_file(cpp_path, existing);
        if (have_cpp && existing == fresh && !force &&
            std::filesystem::exists(exe_path)) {
            std::cout << "без изменений: " << cpp_path
                      << " актуален — компиляцию пропускаю (--force соберёт заново)\n";
            if (built_exe) *built_exe = exe_path;
            return 0;
        }
        if (!have_cpp || existing != fresh) {
            std::ofstream f(cpp_path, std::ios::binary);
            if (!f) {
                std::cerr << "kinic build: не могу создать " << cpp_path << "\n";
                return 2;
            }
            f << fresh;
        }
    }

    std::string cxx_path = !cxx.empty() ? cxx : cxx_from_env(); // B-1.2
    std::cout << "сгенерирован " << cpp_path << " — запускаю " << cxx_path << "...\n";
    std::vector<std::string> cxx_argv = {cxx_path, cpp_path, "-o", exe_path, "-std=c++20"};
    if (tiny) {
        std::cout << "профиль tiny: -O1 + выкинуты исключения/RTTI, "
                     "мёртвые секции отброшены\n";
        // -Os/-Oz на этом тулчейне (gcc 16.1, MinGW) ломают линковку
        // std::string (undefined basic_string move ctor) — поэтому -O1.
        cxx_argv.insert(cxx_argv.end(), {"-O1", "-fno-exceptions", "-fno-rtti",
                                         "-fno-threadsafe-statics", "-ffunction-sections",
                                         "-fdata-sections", "-Wl,--gc-sections", "-s"});
    } else {
        cxx_argv.insert(cxx_argv.end(), {"-O2", "-s"});
    }
    if (freestanding) {
        // -nostdlib: никакой CRT; вход задаёт сгенерированная _start.
        if (target == Target::Linux) {
            // N-4: Linux без libc — статика, без kernel32.
            cxx_argv.insert(cxx_argv.end(),
                            {"-nostdlib", "-static", "-ffreestanding",
                             "-fno-builtin", "-e", "_start"});
        } else {
            cxx_argv.insert(cxx_argv.end(), {"-nostdlib", "-lkernel32", "-e", "_start"});
        }
    }
    std::string log_path = "kinic_build/" + stem + ".g++.log"; // G-11
    int spawn_errno = 0;
    int rc = run_cxx(cxx_argv, log_path, spawn_errno);
    if (rc < 0) {
        // B-1.3: компилятора нет — честное сообщение с подсказкой, не тихий 127.
        std::cout << "внешний компилятор '" << cxx_path << "' не найден или не запустился: "
                  << std::strerror(spawn_errno) << "\n"
                  << "  подсказка: поставьте MinGW (g++) или укажите компилятор: "
                     "--cxx <путь> либо env KINII_CXX\n";
        return 3;
    }
    if (rc != 0) {
        // G-11: вывод внешнего компилятора пользователю не показываем — это шум
        // чужого тулчейна, а не диагностики kinic. Полный лог — в файл.
        std::cout << "ошибка внешнего компилятора (" << cxx_path
                  << "): сгенерированный C++ не собрался\n"
                  << "  C++-файл: " << cpp_path << "\n"
                  << "  полный лог компилятора: " << log_path << "\n";
        return 3;
    }
    std::filesystem::remove(log_path);
    std::cout << "собрано: " << exe_path << "\n";
    if (built_exe) *built_exe = exe_path;
    return 0;
}

// Запуск программы с наследованием stdio (kinic run / kinic test).
// Возврат: код выхода программы; -1 — не запустилась (spawn_errno задан).
int run_program(const std::vector<std::string>& argv, int& spawn_errno) {
    spawn_errno = 0;
#ifdef _WIN32
    std::string cmdline;
    for (size_t i = 0; i < argv.size(); ++i) {
        if (i) cmdline += ' ';
        cmdline += quote_arg_win(argv[i]);
    }
    STARTUPINFOA si{};
    si.cb = sizeof(si);
    PROCESS_INFORMATION pi{};
    BOOL ok = CreateProcessA(nullptr, cmdline.data(), nullptr, nullptr, TRUE, 0,
                             nullptr, nullptr, &si, &pi);
    if (!ok) { spawn_errno = static_cast<int>(GetLastError()); return -1; }
    WaitForSingleObject(pi.hProcess, INFINITE);
    DWORD code = 1;
    GetExitCodeProcess(pi.hProcess, &code);
    CloseHandle(pi.hProcess);
    CloseHandle(pi.hThread);
    return static_cast<int>(code);
#else
    int errpipe[2];
    if (pipe(errpipe) != 0) { spawn_errno = errno; return -1; }
    fcntl(errpipe[1], F_SETFD, FD_CLOEXEC);
    pid_t pid = fork();
    if (pid < 0) {
        spawn_errno = errno;
        close(errpipe[0]);
        close(errpipe[1]);
        return -1;
    }
    if (pid == 0) {
        close(errpipe[0]);
        std::vector<char*> args;
        args.reserve(argv.size() + 1);
        for (const auto& a : argv) args.push_back(const_cast<char*>(a.c_str()));
        args.push_back(nullptr);
        execvp(args[0], args.data());
        int e = errno;
        ssize_t w = write(errpipe[1], &e, sizeof(e));
        (void)w;
        _exit(127);
    }
    close(errpipe[1]);
    int child_errno = 0;
    ssize_t got = read(errpipe[0], &child_errno, sizeof(child_errno));
    close(errpipe[0]);
    int status = 0;
    while (waitpid(pid, &status, 0) < 0) {
        if (errno != EINTR) break;
    }
    if (got == static_cast<ssize_t>(sizeof(child_errno))) {
        spawn_errno = child_errno;
        return -1;
    }
    if (WIFEXITED(status)) return WEXITSTATUS(status);
    if (WIFSIGNALED(status)) return 128 + WTERMSIG(status);
    return 1;
#endif
}

// kinic run: собрать (под хост) и запустить; код выхода программы
// становится кодом выхода kinic (B-4.1/B-4.2).
int cmd_run(const std::vector<std::string>& files,
            const std::vector<std::string>& prog_args,
            bool color, bool tiny, bool freestanding, bool optimize,
            const std::string& cxx, bool force) {
    std::string exe;
    int rc = cmd_build(files, "", color, tiny, freestanding, optimize, cxx,
                       Target::Host, force, &exe);
    if (rc != 0) return rc;
    if (exe.empty()) {
        std::cerr << "kinic run: не знаю, какой файл запускать\n";
        return 3;
    }
    std::vector<std::string> argv{exe};
    argv.insert(argv.end(), prog_args.begin(), prog_args.end());
    int spawn_errno = 0;
    int code = run_program(argv, spawn_errno);
    if (code < 0) {
        std::cerr << "kinic run: не могу запустить " << exe << ": "
                  << std::strerror(spawn_errno) << "\n";
        return 3;
    }
    return code;
}

std::string exe_dir_of() {
#ifdef _WIN32
    char buf[MAX_PATH];
    DWORD n = GetModuleFileNameA(nullptr, buf, MAX_PATH);
    if (n == 0) return "";
    std::string p(buf, n);
    size_t slash = p.find_last_of("\\/");
    return slash == std::string::npos ? "" : p.substr(0, slash);
#else
    std::error_code ec;
    std::filesystem::path p = std::filesystem::read_symlink("/proc/self/exe", ec);
    if (ec) return "";
    return p.parent_path().string();
#endif
}

// kinic test [фильтр]: регрессионный харнесс tests/run_all.* (B-5).
// Скрипт ищем: в текущей папке, рядом с kinic, папкой выше kinic.
int cmd_test(const std::string& filter) {
#ifdef _WIN32
    const char* script_rel = "tests/run_all.ps1";
#else
    const char* script_rel = "tests/run_all.sh";
#endif
    std::vector<std::string> candidates{script_rel};
    std::string ed = exe_dir_of();
    if (!ed.empty()) {
        candidates.push_back(ed + "/" + script_rel);
        candidates.push_back(ed + "/../" + script_rel);
    }
    std::string script;
    for (const auto& c : candidates) {
        std::error_code ec;
        if (std::filesystem::exists(c, ec)) { script = c; break; }
    }
    if (script.empty()) {
        std::cerr << "kinic test: не нашёл харнесс (tests/run_all.*) — ни в текущей папке, "
                     "ни рядом с kinic\n"
                  << "  запустите из корня репозитория или положите kinic рядом с tests/\n";
        return 2;
    }
#ifdef _WIN32
    std::vector<std::string> argv{"pwsh", "-File", script};
#else
    std::vector<std::string> argv{"bash", script};
#endif
    if (!filter.empty()) argv.push_back(filter);
    int spawn_errno = 0;
    int rc = run_program(argv, spawn_errno);
    if (rc < 0) {
#ifdef _WIN32
        argv[0] = "powershell"; // pwsh нет — классический PowerShell 5.1
        rc = run_program(argv, spawn_errno);
        if (rc < 0) {
            std::cerr << "kinic test: не найден ни pwsh, ни powershell — поставьте PowerShell\n";
            return 3;
        }
#else
        std::cerr << "kinic test: не могу запустить bash: "
                  << std::strerror(spawn_errno) << "\n";
        return 3;
#endif
    }
    return rc;
}

} // namespace

namespace kinii { int cmd_lsp(); } // lsp.cpp: LSP-сервер поверх stdio

int main(int argc, char** argv) {
#ifdef _WIN32
    SetConsoleOutputCP(CP_UTF8); // русский текст в консоли Windows
#endif

    std::vector<std::string> args(argv + 1, argv + argc);
    bool color = stdout_is_tty();
    std::vector<std::string> positional;

    // Глобальные --color/--no-color действуют только до '--': дальше —
    // аргументы программы (kinic run ... -- --color) не трогаем.
    bool after_dd = false;
    for (const auto& a : args) {
        if (!after_dd && a == "--") { after_dd = true; positional.push_back(a); continue; }
        if (!after_dd && a == "--no-color") color = false;
        else if (!after_dd && a == "--color") color = true;
        else positional.push_back(a);
    }

    if (positional.empty()) {
        print_help(std::cout);
        return 0;
    }

    const std::string& cmd = positional[0];
    if (cmd == "version") {
        std::cout << "kinic " << kinii::kKiniiVersion << " (KINII / VOID-Core v3)\n";
        return 0;
    }
    if (cmd == "help" || cmd == "--help" || cmd == "-h") {
        print_help(std::cout);
        return 0;
    }
    if (cmd == "lex") {
        if (positional.size() < 2) {
            std::cerr << "kinic lex: укажите хотя бы один файл\n";
            return 2;
        }
        std::vector<std::string> files(positional.begin() + 1, positional.end());
        return cmd_lex(files, color);
    }
    if (cmd == "check") {
        std::vector<std::string> files;
        for (size_t i = 1; i < positional.size(); ++i) files.push_back(positional[i]);
        // без аргументов — по project.kinii; один аргумент-папка — тоже
        if (files.empty() || (files.size() == 1 && is_existing_dir(files[0]))) {
            std::string dir = files.empty() ? "." : files[0];
            KiniiProject pr = load_project_file(dir);
            if (pr.found) {
                files = prefixed(dir, pr.lib);
                for (const auto& e : prefixed(dir, pr.entries)) files.push_back(e);
            } else if (files.empty()) {
                std::cerr << "kinic check: укажите файлы или создайте project.kinii\n"
                          << "  files: util.ctos, util2.ctos\n"
                          << "  entry: demo.vc\n";
                return 2;
            } else {
                files.clear();
            }
        }
        if (files.empty()) {
            std::cerr << "kinic check: нечего проверять\n";
            return 2;
        }
        return cmd_check(files, color);
    }
    if (cmd == "opt") {
        std::vector<std::string> files;
        for (size_t i = 1; i < positional.size(); ++i) files.push_back(positional[i]);
        if (files.empty() || (files.size() == 1 && is_existing_dir(files[0]))) {
            std::string dir = files.empty() ? "." : files[0];
            KiniiProject pr = load_project_file(dir);
            if (pr.found) {
                files = prefixed(dir, pr.lib);
                for (const auto& e : prefixed(dir, pr.entries)) files.push_back(e);
            } else if (files.empty()) {
                std::cerr << "kinic opt: укажите файлы или создайте project.kinii\n";
                return 2;
            } else {
                files.clear();
            }
        }
        if (files.empty()) {
            std::cerr << "kinic opt: нечего проверять\n";
            return 2;
        }
        return cmd_opt(files, color);
    }
    if (cmd == "build") {
        std::string out;
        bool tiny = false;
        bool freestanding = false;
        bool no_opt = false;
        bool force = false;
        Target target = Target::Host;
        bool ctos_bc = false;
        std::string cxx;
        std::vector<std::string> files;
        for (size_t i = 1; i < positional.size(); ++i) {
            if (positional[i] == "-o" && i + 1 < positional.size()) {
                out = positional[++i];
            } else if (positional[i] == "--tiny") {
                tiny = true;
            } else if (positional[i] == "--freestanding") {
                freestanding = true;
            } else if (positional[i] == "--cxx" && i + 1 < positional.size()) {
                cxx = positional[++i];
            } else if (positional[i] == "--no-opt") {
                no_opt = true;
            } else if (positional[i] == "--force") {
                force = true;
            } else if (positional[i] == "--target" && i + 1 < positional.size()) {
                if (!parse_target(positional[++i], target)) {
                    std::cerr << "kinic build: неизвестный таргет '" << positional[i]
                              << "' (подходит: host, win, linux)\n";
                    return 2;
                }
            } else if (positional[i] == "--backend" && i + 1 < positional.size()) {
                if (!parse_backend(positional[++i], ctos_bc)) {
                    std::cerr << "kinic build: неизвестный бэкенд '" << positional[i]
                              << "' (подходит: cpp, ctos-bc)\n";
                    return 2;
                }
            } else {
                files.push_back(positional[i]);
            }
        }
        // без файлов: собираем по project.kinii (каждый entry — свой exe)
        if (files.empty() || (files.size() == 1 && is_existing_dir(files[0]))) {
            std::string dir = files.empty() ? "." : files[0];
            KiniiProject pr = load_project_file(dir);
            if (pr.found && !pr.entries.empty()) {
                if (!out.empty() && pr.entries.size() > 1) {
                    std::cerr << "kinic build: -o задаётся только при одном entry\n";
                    return 2;
                }
                std::string this_out = (!out.empty() && pr.entries.size() == 1) ? out : "";
                for (const auto& e : prefixed(dir, pr.entries)) {
                    std::vector<std::string> one = prefixed(dir, pr.lib);
                    one.push_back(e);
                    int rc = cmd_build(one, this_out, color, tiny, freestanding, !no_opt, cxx,
                                       target, force, nullptr, ctos_bc);
                    if (rc != 0) return rc;
                }
                return 0;
            }
            if (files.empty()) {
                std::cerr << "kinic build: укажите файлы или создайте project.kinii с entry\n";
                return 2;
            }
            files.clear();
        }
        if (files.empty()) {
            std::cerr << "kinic build: укажите хотя бы один файл\n";
            return 2;
        }
        return cmd_build(files, out, color, tiny, freestanding, !no_opt, cxx, target, force,
                         nullptr, ctos_bc);
    }

    if (cmd == "run") {
        bool tiny = false;
        bool freestanding = false;
        bool no_opt = false;
        bool force = false;
        std::string cxx;
        std::vector<std::string> files, prog_args;
        bool after_dashdash = false;
        for (size_t i = 1; i < positional.size(); ++i) {
            const std::string& a = positional[i];
            if (after_dashdash) { prog_args.push_back(a); continue; }
            if (a == "--") after_dashdash = true;
            else if (a == "--tiny") tiny = true;
            else if (a == "--freestanding") freestanding = true;
            else if (a == "--no-opt") no_opt = true;
            else if (a == "--force") force = true;
            else if (a == "--cxx" && i + 1 < positional.size()) cxx = positional[++i];
            else if (a == "--backend") {
                std::cerr << "kinic run: --backend не нужен — run всегда собирает натив (cpp); для байткода — kinic build --backend ctos-bc\n";
                return 2;
            }
            else if (a == "--target") {
                std::cerr << "kinic run: --target не нужен — run всегда собирает под хост\n";
                return 2;
            }
            else if (!a.empty() && a[0] == '-' && a != "-") {
                std::cerr << "kinic run: неизвестный флаг '" << a << "' (см. kinic help)\n";
                return 2;
            }
            else files.push_back(a);
        }
        // без файлов — по project.kinii, но entry обязан быть ровно один
        if (files.empty() || (files.size() == 1 && is_existing_dir(files[0]))) {
            std::string dir = files.empty() ? "." : files[0];
            KiniiProject pr = load_project_file(dir);
            if (pr.found && pr.entries.size() == 1) {
                std::vector<std::string> one = prefixed(dir, pr.lib);
                one.push_back(prefixed(dir, pr.entries)[0]);
                return cmd_run(one, prog_args, color, tiny, freestanding, !no_opt, cxx, force);
            }
            if (pr.found) {
                std::cerr << "kinic run: в проекте несколько entry — укажите файл явно\n";
                return 2;
            }
            if (files.empty()) {
                std::cerr << "kinic run: укажите файлы или создайте project.kinii с одним entry\n";
                return 2;
            }
            files.clear();
        }
        if (files.empty()) {
            std::cerr << "kinic run: укажите хотя бы один файл\n";
            return 2;
        }
        return cmd_run(files, prog_args, color, tiny, freestanding, !no_opt, cxx, force);
    }

    if (cmd == "test") {
        std::string filter;
        if (positional.size() == 2) filter = positional[1];
        else if (positional.size() == 3 && positional[1] == "--") filter = positional[2];
        else if (positional.size() > 1) {
            std::cerr << "kinic test: максимум один аргумент — подстрока имени теста\n"
                      << "  пример: kinic test demo\n";
            return 2;
        }
        return cmd_test(filter);
    }

    if (cmd == "fmt") {
        // -i — писать на место; иначе печатаем в stdout
        bool inplace = false;
        std::vector<std::string> files;
        for (size_t k = 1; k < positional.size(); ++k) {
            if (positional[k] == "-i") inplace = true;
            else files.push_back(positional[k]);
        }
        if (files.empty()) {
            std::cerr << "kinic fmt: укажите хотя бы один файл\n";
            return 2;
        }
        return cmd_fmt(files, inplace);
    }

    if (cmd == "lsp") {
        // Языковой сервер (VS Code): JSON-RPC 2.0 поверх stdio.
        return kinii::cmd_lsp();
    }

    std::cerr << "kinic: неизвестная команда '" << cmd << "'\n";
    print_help(std::cerr);
    return 2;
}
