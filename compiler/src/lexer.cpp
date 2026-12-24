// Лексер KINII.
// Особенности синтаксиса, которые он должен знать:
//   &-        — мост [LOGIC] -> [SYS]
//   <?sql .. ?> — встраиваемый SQL (один токен с телом запроса)
//   #if/#endif — директивы компилятора
//   0x1F      — шестнадцатеричные числа
// Колонки считаются в символах (кодпоинтах), чтобы кириллица не сбивала позиции.

#include "kinii/lexer.h"

#include <algorithm>
#include <string_view>
#include <unordered_map>

namespace kinii {

namespace {

bool is_cont(unsigned char c) { return (c & 0xC0) == 0x80; }
bool ident_start(char c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_'; }
bool ident_cont(char c) { return ident_start(c) || (c >= '0' && c <= '9'); }

// Кириллица в именах (как в SPEC: язык понятный — имена читаются по-русски).
// UTF-8: кириллица кодируется ведущим байтом 0xD0/0xD1 и байтом продолжения.
bool cyr_start(unsigned char c) { return c == 0xD0 || c == 0xD1; }
bool cyr_cont(unsigned char c) { return c >= 0x80 && c <= 0xBF; }
bool is_digit(char c) { return c >= '0' && c <= '9'; }
bool is_hex(char c) { return is_digit(c) || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F'); }

const std::unordered_map<std::string, Tok> kKeywords = {
    {"let", Tok::KwLet},         {"const", Tok::KwConst},
    {"fn", Tok::KwFn},           {"struct", Tok::KwStruct},
    {"enum", Tok::KwEnum},       {"node", Tok::KwNode},
    {"isolate", Tok::KwIsolate}, {"interface", Tok::KwInterface},
    {"page", Tok::KwPage},       {"app_entry", Tok::KwAppEntry},
    {"spawn", Tok::KwSpawn},     {"import", Tok::KwImport},
    {"from", Tok::KwFrom},       {"as", Tok::KwAs},
    {"pub", Tok::KwPub},         {"priv", Tok::KwPriv},
    {"async", Tok::KwAsync},     {"await", Tok::KwAwait},
    {"entry", Tok::KwEntry},     {"handler", Tok::KwHandler},
    {"if", Tok::KwIf},           {"else", Tok::KwElse},
    {"while", Tok::KwWhile},     {"loop", Tok::KwLoop},
    {"for", Tok::KwFor},         {"in", Tok::KwIn},
    {"return", Tok::KwReturn},   {"move", Tok::KwMove},
    {"decide", Tok::KwDecide},   {"weight", Tok::KwWeight},
    {"break", Tok::KwBreak},     {"continue", Tok::KwContinue},
    {"true", Tok::KwTrue},       {"false", Tok::KwFalse},
    {"cell", Tok::KwCell},       {"type", Tok::KwType},
    {"operator", Tok::KwOperator}, {"define", Tok::KwDefine},
    {"tag", Tok::KwTag},         {"asm", Tok::KwAsm},
    // типы
    {"char", Tok::TyChar},
    {"u8", Tok::TyU8},   {"u16", Tok::TyU16}, {"u32", Tok::TyU32},
    {"i8", Tok::TyI8},   {"i16", Tok::TyI16}, {"i32", Tok::TyI32}, {"i64", Tok::TyI64},
    {"u64", Tok::TyU64}, {"string", Tok::TyString}, {"bool", Tok::TyBool},
    {"ptr", Tok::TyPtr}, {"v_word", Tok::TyVWord}, {"v_addr", Tok::TyVAddr},
    {"list", Tok::TyList}, {"map", Tok::TyMap}, {"channel", Tok::TyChannel},
};

struct Lexer {
    FileId fid;
    const std::string& src;
    DiagnosticEngine& dg;
    size_t pos = 0;
    uint32_t line = 1, col = 1;

    bool at_end() const { return pos >= src.size(); }
    char cur(size_t d = 0) const { return pos + d < src.size() ? src[pos + d] : '\0'; }

    void bump() {
        if (at_end()) return;
        unsigned char c = (unsigned char)src[pos];
        if (c == '\n') {
            line++;
            col = 1;
        } else if (!is_cont(c)) {
            col++; // байт продолжения UTF-8 не начинает новый символ
        }
        pos++;
    }

    SourceLocation here() const { return {line, col, (uint32_t)pos}; }

    Token make(Tok t, SourceLocation b, std::string text, std::string value = "") {
        Token tk;
        tk.type = t;
        tk.text = std::move(text);
        tk.value = std::move(value);
        tk.begin = b;
        tk.end = here();
        return tk;
    }

    Span span_of(SourceLocation b) const {
        Span s;
        s.file = fid;
        s.begin = b;
        s.end = here();
        return s;
    }
};

// Читает идентификатор/ключевое слово, начиная с уже проверенного первого символа.
Token lex_ident(Lexer& L) {
    SourceLocation b = L.here();
    size_t start = L.pos;
    L.bump(); // первый символ
    if (cyr_cont((unsigned char)L.cur())) L.bump(); // его байт продолжения, если имя кириллическое
    // Продолжение имени: латиница/цифры — по байту, кириллица — по парам байт UTF-8.
    while (true) {
        unsigned char lead = (unsigned char)L.cur();
        if (ident_cont(lead)) { L.bump(); continue; }
        if (cyr_start(lead) && cyr_cont((unsigned char)L.cur(1))) { L.bump(); L.bump(); continue; }
        break;
    }
    std::string text = L.src.substr(start, L.pos - start);
    auto it = kKeywords.find(text);
    Tok t = (it != kKeywords.end()) ? it->second : Tok::Ident;
    return L.make(t, b, std::move(text));
}

Token lex_number(Lexer& L, DiagnosticEngine& dg) {
    SourceLocation b = L.here();
    size_t start = L.pos;
    auto span_to = [&](size_t p) {
        return Span{L.fid, b, SourceLocation{b.line, b.col + (uint32_t)(p - start), (uint32_t)p}};
    };
    (void)span_to;
    auto full_text = [&]() { return L.src.substr(start, L.pos - start); };

    // HEX 0x... (подчёркивания-разделители разрешены: 0xFF_FF)
    if (L.cur() == '0' && (L.cur(1) == 'x' || L.cur(1) == 'X')) {
        L.bump();
        L.bump();
        std::string digits;
        while (is_hex(L.cur()) || L.cur() == '_') {
            if (L.cur() != '_') digits.push_back(L.cur());
            L.bump();
        }
        if (digits.empty()) {
            while (ident_cont(L.cur())) L.bump();
            std::string full = full_text();
            Span sp = L.span_of(b);
            dg.error("K0004", "после '0x' ожидаются шестнадцатеричные цифры: '" + full + "'", sp)
                .hint("в 0x-числах допустимы только 0-9, a-f/A-F и подчёркивания")
                .fix("как должно выглядеть:", "let ptr addr = 0x11000000;")
                .emit();
            return L.make(Tok::Number, b, "0");
        }
        if (ident_start(L.cur())) {
            while (ident_cont(L.cur())) L.bump();
            std::string full = full_text();
            Span sp = L.span_of(b);
            dg.error("K0003", "число не может содержать буквы: '" + full + "'", sp)
                .hint("в 0x-числах допустимы только 0-9 и a-f/A-F")
                .emit();
            return L.make(Tok::Number, b, "0");
        }
        return L.make(Tok::Number, b, "0x" + digits);
    }

    // BIN 0b... (F-8.2: официальный синтаксис; 0b102 — одна K0003)
    if (L.cur() == '0' && (L.cur(1) == 'b' || L.cur(1) == 'B')) {
        L.bump();
        L.bump();
        std::string bits;
        while (L.cur() == '0' || L.cur() == '1' || L.cur() == '_') {
            if (L.cur() != '_') bits.push_back(L.cur());
            L.bump();
        }
        if (bits.empty()) {
            while (ident_cont(L.cur())) L.bump();
            std::string full = full_text();
            Span sp = L.span_of(b);
            dg.error("K0004", "после '0b' ожидаются бинарные цифры 0/1: '" + full + "'", sp)
                .hint("запись вида 0b1010")
                .emit();
            return L.make(Tok::Number, b, "0");
        }
        if (ident_start(L.cur()) || (L.cur() >= '2' && L.cur() <= '9')) {
            while (ident_cont(L.cur())) L.bump();
            std::string full = full_text();
            Span sp = L.span_of(b);
            dg.error("K0003", "в бинарном числе недопустимая цифра/буква: '" + full + "'", sp)
                .hint("в 0b-числах допустимы только 0, 1 и подчёркивания")
                .fix("как должно выглядеть:", "let u32 x = 0b1010;")
                .emit();
            return L.make(Tok::Number, b, "0");
        }
        // значение в десятичной записи (произвольно длинное, без переполнения)
        std::string dec = "0";
        for (char ch : bits) {
            int carry = (ch == '1') ? 1 : 0;
            for (size_t i = dec.size(); i-- > 0;) {
                int v = (dec[i] - '0') * 2 + carry;
                dec[i] = char('0' + (v % 10));
                carry = v / 10;
            }
            if (carry) dec = "1" + dec;
        }
        size_t nz = dec.find_first_not_of('0');
        if (nz != std::string::npos) dec.erase(0, nz); else dec = "0";
        return L.make(Tok::Number, b, std::move(dec));
    }

    // DEC (подчёркивания-разделители: 1_000_000)
    std::string digits;
    while (is_digit(L.cur()) || L.cur() == '_') {
        if (L.cur() != '_') digits.push_back(L.cur());
        L.bump();
    }

    // Дробные числа не поддерживаются. Точку и хвост СЪЕДАЕМ (F-3.1):
    // прежний код не съедал точку, и парсер видел «1 . 5» → каскад K1001.
    if (L.cur() == '.' && is_digit(L.cur(1))) {
        L.bump(); // точка
        while (is_digit(L.cur()) || L.cur() == '_') L.bump();
        while (ident_cont(L.cur())) L.bump(); // хвост вида e3
        std::string full = full_text();
        Span sp = L.span_of(b);
        dg.error("K0007", "дробные числа пока не поддерживаются в KINII: '" + full + "'", sp)
            .hint("для работы с дробями используйте целые с масштабированием: 1500 вместо 1.5")
            .emit();
        return L.make(Tok::Number, b, digits.empty() ? "0" : digits);
    }

    // Число с прилипшими буквами (50x) — одна K0003, токен остаётся числом,
    // чтобы парсер не сыпал следом K1012 (F-3).
    if (ident_start(L.cur())) {
        while (ident_cont(L.cur())) L.bump();
        std::string full = full_text();
        Span sp = L.span_of(b);
        dg.error("K0003", "число не может содержать буквы: '" + full + "'", sp)
            .hint("числовые литералы: 123, 0xFF, 0b101, 1_000 — цифры, префикс и подчёркивания")
            .fix("как должно выглядеть:",
                 "let u32 count = 50;      // десятичное\n"
                 "let ptr addr = 0x50FF;   // шестнадцатеричное")
            .emit();
        return L.make(Tok::Number, b, digits.empty() ? "0" : digits);
    }

    // Ведущий ноль запрещён (B-08): в KINII десятичный синтаксис, а C++
    // молча понял бы 010 как восьмеричное. Токен нормализуем без нулей.
    if (digits.size() > 1 && digits[0] == '0') {
        Span sp = L.span_of(b);
        dg.error("K0010", "ведущий ноль запрещён: '" + full_text() + "' — KINII десятичный", sp)
            .hint("C++ молча счёл бы это восьмеричным числом")
            .fix("как должно выглядеть:",
                 "let u32 count = 10;      // просто десятичное\n"
                 "let ptr addr = 0x10;     // если нужна шестнадцатеричная запись")
            .emit();
        size_t nz = digits.find_first_not_of('0');
        digits = (nz == std::string::npos) ? "0" : digits.substr(nz);
    }
    return L.make(Tok::Number, b, std::move(digits));
}


// L-2: char-литерал 'a' — ровно один ASCII-символ или escape (\n \\ \' \uXXXX до 127).
Token lex_char(Lexer& L, DiagnosticEngine& dg) {
    SourceLocation b = L.here();
    L.bump(); // открывающая кавычка
    std::string inner;
    bool closed = false;
    while (!L.at_end() && L.cur() != '\n') {
        if (L.cur() == '\'') { L.bump(); closed = true; break; }
        if (L.cur() == '\\') { inner.push_back('\\'); L.bump(); }
        inner.push_back(L.cur());
        L.bump();
    }
    auto fail = [&](const std::string& msg) {
        Span sp = L.span_of(b);
        dg.error("K0012", msg, sp)
            .hint("char-литерал — один символ в одинарных кавычках: 'a', '\\n'")
            .emit();
    };
    std::string value;
    if (!closed) {
        fail("char-литерал не закрыт — не хватает кавычки '");
        value = "?";
    } else if (inner.empty()) {
        fail("пустой char-литерал '' — нужен ровно один символ");
        value = "?";
    } else if (inner[0] == '\\') {
        if (inner.size() == 2) {
            switch (inner[1]) {
                case 'n': value = "\n"; break;
                case 't': value = "\t"; break;
                case 'r': value = "\r"; break;
                case '0': value = std::string(1, '\0'); break;
                case '\\': value = "\\"; break;
                case '\'': value = "'"; break;
                default: fail(std::string("неизвестный escape в char: '\\") + inner[1] + "'"); value = "?"; break;
            }
        } else if (inner.size() == 6 && inner[1] == 'u') {
            int cp = 0; bool okh = true;
            for (size_t i = 2; i < 6; i++) {
                char h = inner[i];
                if (!is_hex(h)) { okh = false; break; }
                cp = cp * 16 + (is_digit(h) ? h - '0' : (h >= 'a' && h <= 'f') ? h - 'a' + 10 : h - 'A' + 10);
            }
            if (!okh) { fail("неверный \\uXXXX в char-литерале"); value = "?"; }
            else if (cp > 127) { fail("char — один байт (ASCII); для символа вне ASCII используйте строку"); value = "?"; }
            else value = std::string(1, (char)cp);
        } else {
            fail("char-escape должен быть один: '\\n', '\\\\', '\\'' или '\\uXXXX'");
            value = "?";
        }
    } else if (inner.size() == 1 && (unsigned char)inner[0] < 0x80) {
        value = inner;
    } else {
        fail("в char-литерале должен быть ровно один символ (сейчас: " +
             std::to_string(inner.size()) + " байт)");
        value = inner.substr(0, 1);
    }
    std::string text = L.src.substr(b.offset, L.pos - b.offset);
    return L.make(Tok::CharLit, b, std::move(text), std::move(value));
}

Token lex_string(Lexer& L, DiagnosticEngine& dg) {
    SourceLocation b = L.here();
    L.bump(); // открывающая кавычка
    std::string value;
    bool closed = false;
    while (!L.at_end()) {
        char c = L.cur();
        if (c == '"') {
            L.bump();
            closed = true;
            break;
        }
        if (c == '\n') break; // строки не переходят на новую строку
        if (c == '\\') {
            L.bump();
            char e = L.cur();
            switch (e) {
                case 'n': value.push_back('\n'); L.bump(); break;
                case 't': value.push_back('\t'); L.bump(); break;
                case 'r': value.push_back('\r'); L.bump(); break;
                case '0': value.push_back('\0'); L.bump(); break;
                case '\\': value.push_back('\\'); L.bump(); break;
                case '"': value.push_back('"'); L.bump(); break;
                case 'u': {
                    // \uXXXX — кодпоинт в UTF-8 (F-9.1); пара суррогатов склеивается.
                    auto hex4 = [&](size_t off) -> int {
                        int v = 0;
                        for (int k = 0; k < 4; k++) {
                            char h = L.cur(off + (size_t)k);
                            if (!is_hex(h)) return -1;
                            v = v * 16 + (is_digit(h) ? h - '0'
                                       : (h >= 'a' && h <= 'f') ? h - 'a' + 10
                                       : h - 'A' + 10);
                        }
                        return v;
                    };
                    int cp = hex4(1);
                    if (cp < 0) {
                        Span sp = L.span_of(L.here());
                        dg.warning("K0008", "неверная escape-последовательность '\\u' — нужен код из 4 hex-цифр",
                                   sp)
                            .hint("пример: \\u041F — буква «П»")
                            .emit();
                        value.push_back('\\');
                        value.push_back('u');
                        L.bump();
                        break;
                    }
                    L.bump(); // u
                    for (int k = 0; k < 4; k++) L.bump();
                    if (cp >= 0xD800 && cp <= 0xDBFF && L.cur() == '\\' && L.cur(1) == 'u') {
                        int lo = hex4(2);
                        if (lo >= 0xDC00 && lo <= 0xDFFF) {
                            cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00);
                            L.bump(); L.bump();
                            for (int k = 0; k < 4; k++) L.bump();
                        }
                    }
                    if (cp < 0x80) {
                        value.push_back((char)cp);
                    } else if (cp < 0x800) {
                        value.push_back((char)(0xC0 | (cp >> 6)));
                        value.push_back((char)(0x80 | (cp & 0x3F)));
                    } else if (cp < 0x10000) {
                        value.push_back((char)(0xE0 | (cp >> 12)));
                        value.push_back((char)(0x80 | ((cp >> 6) & 0x3F)));
                        value.push_back((char)(0x80 | (cp & 0x3F)));
                    } else {
                        value.push_back((char)(0xF0 | (cp >> 18)));
                        value.push_back((char)(0x80 | ((cp >> 12) & 0x3F)));
                        value.push_back((char)(0x80 | ((cp >> 6) & 0x3F)));
                        value.push_back((char)(0x80 | (cp & 0x3F)));
                    }
                    break;
                }
                default: {
                    Span sp = L.span_of(L.here());
                    dg.warning("K0008", "неизвестная escape-последовательность '\\" +
                                             std::string(1, e) + "' — оставлена как есть",
                               sp)
                        .hint("известные: \\n \\t \\r \\0 \\\\ \\\"")
                        .emit();
                    value.push_back('\\');
                    value.push_back(e);
                    L.bump();
                    break;
                }
            }
            continue;
        }
        value.push_back(c);
        L.bump();
    }

    std::string text = L.src.substr(b.offset, L.pos - b.offset);
    if (!closed) {
        Span sp = L.span_of(b);
        dg.error("K0005", "строка не закрыта — не хватает кавычки \"", sp)
            .hint("строки в KINII не переносятся на новую строку; используйте \\n")
            .fix("как должно выглядеть:",
                 "let string msg = \"привет, мир\";")
            .emit();
    }
    return L.make(Tok::String, b, std::move(text), std::move(value));
}

// <?sql SELECT ...; ?> — один токен с телом запроса в value.
Token lex_sql_tag(Lexer& L, DiagnosticEngine& dg) {
    SourceLocation b = L.here();
    L.bump(); // <
    L.bump(); // ?
    // после <? ожидаем 'sql' (регистр не важен)
    size_t word_start = L.pos;
    while (ident_cont(L.cur())) L.bump();
    std::string word = L.src.substr(word_start, L.pos - word_start);
    for (auto& ch : word) ch = (char)tolower((unsigned char)ch);

    if (word != "sql") {
        Span sp = L.span_of(b);
        dg.error("K0009", "неизвестный встроенный тег '<?" + word + "?>' — существует только '<?sql ?>'", sp)
            .fix("как должно выглядеть:",
                 "<?sql SELECT name FROM ghost_table; ?>")
            .emit();
    }

    // ищем закрывающий ?>
    size_t body_start = L.pos;
    size_t close = std::string::npos;
    while (!L.at_end()) {
        if (L.cur() == '?' && L.cur(1) == '>') {
            close = L.pos;
            break;
        }
        L.bump();
    }
    std::string body = L.src.substr(body_start, (close == std::string::npos ? L.pos : close) - body_start);

    if (close == std::string::npos) {
        Span sp = L.span_of(b);
        dg.error("K0006", "SQL-тег не закрыт — не хватает '?>'", sp)
            .fix("как должно выглядеть:",
                 "<?sql SELECT name, status FROM ghost_table; ?>")
            .emit();
    } else {
        L.bump(); // ?
        L.bump(); // >
    }

    // убираем пробелы по краям тела
    size_t b0 = body.find_first_not_of(" \t\r\n");
    size_t b1 = body.find_last_not_of(" \t\r\n");
    std::string trimmed = (b0 == std::string::npos) ? "" : body.substr(b0, b1 - b0 + 1);

    std::string text = L.src.substr(b.offset, L.pos - b.offset);
    return L.make(Tok::SqlTag, b, std::move(text), std::move(trimmed));
}

} // namespace

std::vector<Token> lex_file(FileId fid, const std::string& src, DiagnosticEngine& diags,
                            bool keep_comments) {
    // Комментарии нормализуем к LF (убираем \r): иначе CRLF-вход протекает в вывод
    // fmt (хвостовой \r у строк) и форматирование перестаёт быть идемпотентным.
    auto strip_cr = [](std::string& s) {
        s.erase(std::remove(s.begin(), s.end(), '\r'), s.end());
    };
    Lexer L{fid, src, diags};
    std::vector<Token> out;

    // Пропускаем BOM, если редактор его добавил.
    if (src.size() >= 3 && (unsigned char)src[0] == 0xEF && (unsigned char)src[1] == 0xBB &&
        (unsigned char)src[2] == 0xBF) {
        L.bump();
        L.bump();
        L.bump();
    }

    while (true) {
        // --- пропускаем пробелы и комментарии ---
        while (!L.at_end()) {
            char c = L.cur();
            if (c == ' ' || c == '\t' || c == '\r' || c == '\n') {
                L.bump();
            } else if (c == '/' && L.cur(1) == '/') {
                if (keep_comments) {
                    SourceLocation cb = L.here();
                    size_t cs = L.pos;
                    while (!L.at_end() && L.cur() != '\n') L.bump();
                    Token t;
                    t.type = Tok::Comment;
                    t.text = L.src.substr(cs, L.pos - cs);
                    strip_cr(t.text);
                    t.begin = cb;
                    t.end = L.here();
                    out.push_back(std::move(t));
                } else {
                    while (!L.at_end() && L.cur() != '\n') L.bump();
                }
            } else if (c == '/' && L.cur(1) == '*') {
                SourceLocation cb = L.here();
                L.bump();
                L.bump();
                bool closed = false;
                while (!L.at_end()) {
                    if (L.cur() == '*' && L.cur(1) == '/') {
                        L.bump();
                        L.bump();
                        closed = true;
                        break;
                    }
                    L.bump();
                }
                if (keep_comments) {
                    size_t cs = cb.offset;
                    Token t;
                    t.type = Tok::Comment;
                    t.text = L.src.substr(cs, L.pos - cs);
                    strip_cr(t.text);
                    t.begin = cb;
                    t.end = L.here();
                    out.push_back(std::move(t));
                }
                if (!closed) {
                    Span sp = L.span_of(cb);
                    diags.error("K0011", "блок-комментарий не закрыт — не хватает '*/'", sp)
                        .fix("как должно выглядеть:", "/* это комментарий */")
                        .emit();
                }
            } else {
                break;
            }
        }

        if (L.at_end()) {
            out.push_back(L.make(Tok::Eof, L.here(), ""));
            break;
        }

        SourceLocation b = L.here();
        char c = L.cur();

        // --- идентификаторы и ключевые слова ---
        // Кириллическая буква тоже начинает имя (ведущий байт 0xD0/0xD1 + продолжение).
        if (ident_start(c) || (cyr_start((unsigned char)c) && cyr_cont((unsigned char)L.cur(1)))) {
            out.push_back(lex_ident(L));
            continue;
        }

        // --- числа ---
        if (is_digit(c)) {
            out.push_back(lex_number(L, diags));
            continue;
        }

        // --- строки ---
        if (c == '"') {
            out.push_back(lex_string(L, diags));
            continue;
        }
        if (c == '\'') {
            out.push_back(lex_char(L, diags));
            continue;
        }

        // --- SQL-тег <?sql ... ?> ---
        if (c == '<' && L.cur(1) == '?') {
            out.push_back(lex_sql_tag(L, diags));
            continue;
        }

        // --- мост &- ---
        if (c == '&' && L.cur(1) == '-') {
            L.bump();
            L.bump();
            out.push_back(L.make(Tok::Bridge, b, "&-"));
            continue;
        }

        // --- директивы #if / #endif ---
        if (c == '#' && ident_start(L.cur(1))) {
            L.bump();
            size_t start = L.pos;
            while (ident_cont(L.cur())) L.bump();
            std::string text = L.src.substr(start - 1, L.pos - start + 1);
            out.push_back(L.make(Tok::Directive, b, std::move(text)));
            continue;
        }

        // --- @ (системные вызовы и атрибуты) ---
        if (c == '@') {
            L.bump();
            out.push_back(L.make(Tok::At, b, "@"));
            continue;
        }

        // --- операторы и пунктуация ---
        L.bump();
        char n = L.cur();
        switch (c) {
            case '+':
                if (n == '=') { L.bump(); out.push_back(L.make(Tok::PlusEq, b, "+=")); }
                else out.push_back(L.make(Tok::Plus, b, "+"));
                continue;
            case '-':
                if (n == '>') { L.bump(); out.push_back(L.make(Tok::Arrow, b, "->")); }
                else if (n == '=') { L.bump(); out.push_back(L.make(Tok::MinusEq, b, "-=")); }
                else out.push_back(L.make(Tok::Minus, b, "-"));
                continue;
            case '*':
                if (n == '=') { L.bump(); out.push_back(L.make(Tok::StarEq, b, "*=")); }
                else out.push_back(L.make(Tok::Star, b, "*"));
                continue;
            case '/':
                if (n == '=') { L.bump(); out.push_back(L.make(Tok::SlashEq, b, "/=")); }
                else out.push_back(L.make(Tok::Slash, b, "/"));
                continue;
            case '%':
                if (n == '=') { L.bump(); out.push_back(L.make(Tok::PercentEq, b, "%=")); }
                else out.push_back(L.make(Tok::Percent, b, "%"));
                continue;
            case '&':
                if (n == '&') { L.bump(); out.push_back(L.make(Tok::And, b, "&&")); }
                else out.push_back(L.make(Tok::Amp, b, "&"));
                continue;
            case '|':
                if (n == '|') { L.bump(); out.push_back(L.make(Tok::Or, b, "||")); }
                else if (n == '>') { L.bump(); out.push_back(L.make(Tok::Pipeline, b, "|>")); }
                else out.push_back(L.make(Tok::Pipe, b, "|"));
                continue;
            case '^': out.push_back(L.make(Tok::Caret, b, "^")); continue;
            case '~': out.push_back(L.make(Tok::Tilde, b, "~")); continue;
            case '!':
                if (n == '=') { L.bump(); out.push_back(L.make(Tok::NotEq, b, "!=")); }
                else out.push_back(L.make(Tok::Bang, b, "!"));
                continue;
            case '=':
                if (n == '=') { L.bump(); out.push_back(L.make(Tok::Eq, b, "==")); }
                else if (n == '>') { L.bump(); out.push_back(L.make(Tok::FatArrow, b, "=>")); }
                else out.push_back(L.make(Tok::Assign, b, "="));
                continue;
            case '<':
                if (n == '=') { L.bump(); out.push_back(L.make(Tok::Le, b, "<=")); }
                else if (n == '<') { L.bump(); out.push_back(L.make(Tok::Shl, b, "<<")); }
                else out.push_back(L.make(Tok::Lt, b, "<"));
                continue;
            case '>':
                if (n == '=') { L.bump(); out.push_back(L.make(Tok::Ge, b, ">=")); }
                else if (n == '>') { L.bump(); out.push_back(L.make(Tok::Shr, b, ">>")); }
                else out.push_back(L.make(Tok::Gt, b, ">"));
                continue;
            case '.':
                if (n == '.') {
                    L.bump();
                    if (L.cur() == '=') { L.bump(); out.push_back(L.make(Tok::DotDotEq, b, "..=")); }
                    else out.push_back(L.make(Tok::DotDot, b, ".."));
                }
                else out.push_back(L.make(Tok::Dot, b, "."));
                continue;
            case ',': out.push_back(L.make(Tok::Comma, b, ",")); continue;
            case ';': out.push_back(L.make(Tok::Semi, b, ";")); continue;
            case ':': out.push_back(L.make(Tok::Colon, b, ":")); continue;
            case '?': out.push_back(L.make(Tok::Question, b, "?")); continue;
            case '(': out.push_back(L.make(Tok::LParen, b, "(")); continue;
            case ')': out.push_back(L.make(Tok::RParen, b, ")")); continue;
            case '[': out.push_back(L.make(Tok::LBracket, b, "[")); continue;
            case ']': out.push_back(L.make(Tok::RBracket, b, "]")); continue;
            case '{': out.push_back(L.make(Tok::LBrace, b, "{")); continue;
            case '}': out.push_back(L.make(Tok::RBrace, b, "}")); continue;
            default: {
                Span sp = L.span_of(b);
                if ((unsigned char)c & 0x80) {
                    // Байты UTF-8 за пределами латыни: одна буква = одна ошибка.
                    // Без этого на «сломано» сыпалось по две K0001 на букву
                    // (ведущий + байты продолжения) и Problems тонул в шуме.
                    std::string run(1, c);
                    L.bump();
                    while (is_cont((unsigned char)L.cur())) {
                        run += L.cur();
                        L.bump();
                    }
                    diags.error("K0001", "неизвестный символ '" + run + "'", sp)
                        .hint("имена — латиницей (a-z, A-Z, _) и кириллицей (а-я, Ё); а этот символ и там, и там не место")
                        .emit();
                    out.push_back(L.make(Tok::Unknown, b, std::move(run)));
                    continue;
                }
                std::string ch(1, c);
                diags.error("K0001", "неизвестный символ '" + ch + "'", sp)
                    .hint("в KINII используются: буквы (латиница и кириллица), цифры, _ и операторы + - * / % = < > ! & | ^ ~ ?")
                    .emit();
                out.push_back(L.make(Tok::Unknown, b, ch));
                continue;
            }
        }
    }

    return out;
}

const char* tok_name(Tok t) {
    switch (t) {
        case Tok::Ident: return "Ident";
        case Tok::Comment: return "Comment";
        case Tok::Number: return "Number";
        case Tok::String: return "String";
        case Tok::CharLit: return "CharLit";
        case Tok::SqlTag: return "SqlTag";
        case Tok::Directive: return "Directive";
        case Tok::Bridge: return "Bridge";
        case Tok::At: return "At";
        case Tok::KwLet: return "let";
        case Tok::KwConst: return "const";
        case Tok::KwFn: return "fn";
        case Tok::KwStruct: return "struct";
        case Tok::KwEnum: return "enum";
        case Tok::KwNode: return "node";
        case Tok::KwIsolate: return "isolate";
        case Tok::KwInterface: return "interface";
        case Tok::KwPage: return "page";
        case Tok::KwAppEntry: return "app_entry";
        case Tok::KwSpawn: return "spawn";
        case Tok::KwImport: return "import";
        case Tok::KwFrom: return "from";
        case Tok::KwAs: return "as";
        case Tok::KwPub: return "pub";
        case Tok::KwPriv: return "priv";
        case Tok::KwAsync: return "async";
        case Tok::KwAwait: return "await";
        case Tok::KwEntry: return "entry";
        case Tok::KwHandler: return "handler";
        case Tok::KwIf: return "if";
        case Tok::KwElse: return "else";
        case Tok::KwWhile: return "while";
        case Tok::KwLoop: return "loop";
        case Tok::KwFor: return "for";
        case Tok::KwIn: return "in";
        case Tok::KwReturn: return "return";
        case Tok::KwMove: return "move";
        case Tok::KwDecide: return "decide";
        case Tok::KwWeight: return "weight";
        case Tok::KwBreak: return "break";
        case Tok::KwContinue: return "continue";
        case Tok::KwTrue: return "true";
        case Tok::KwFalse: return "false";
        case Tok::KwCell: return "cell";
        case Tok::KwType: return "type";
        case Tok::KwOperator: return "operator";
        case Tok::KwDefine: return "define";
        case Tok::KwTag: return "tag";
        case Tok::KwAsm: return "asm";
        case Tok::TyU8: return "u8";
        case Tok::TyU16: return "u16";
        case Tok::TyU32: return "u32";
        case Tok::TyU64: return "u64";
        case Tok::TyI8: return "i8";
        case Tok::TyI16: return "i16";
        case Tok::TyI32: return "i32";
        case Tok::TyI64: return "i64";
        case Tok::TyString: return "string";
        case Tok::TyBool: return "bool";
        case Tok::TyChar: return "char";
        case Tok::TyPtr: return "ptr";
        case Tok::TyVWord: return "v_word";
        case Tok::TyVAddr: return "v_addr";
        case Tok::TyList: return "list";
        case Tok::TyMap: return "map";
        case Tok::TyChannel: return "channel";
        case Tok::Plus: return "+";
        case Tok::PlusEq: return "+=";
        case Tok::MinusEq: return "-=";
        case Tok::StarEq: return "*=";
        case Tok::SlashEq: return "/=";
        case Tok::PercentEq: return "%=";
        case Tok::Minus: return "-";
        case Tok::Star: return "*";
        case Tok::Slash: return "/";
        case Tok::Percent: return "%";
        case Tok::Amp: return "&";
        case Tok::Pipe: return "|";
        case Tok::Pipeline: return "|>";
        case Tok::Caret: return "^";
        case Tok::Tilde: return "~";
        case Tok::Bang: return "!";
        case Tok::Assign: return "=";
        case Tok::Eq: return "==";
        case Tok::NotEq: return "!=";
        case Tok::Lt: return "<";
        case Tok::Gt: return ">";
        case Tok::Le: return "<=";
        case Tok::Ge: return ">=";
        case Tok::And: return "&&";
        case Tok::Or: return "||";
        case Tok::Shl: return "<<";
        case Tok::Shr: return ">>";
        case Tok::Arrow: return "->";
        case Tok::FatArrow: return "=>";
        case Tok::Dot: return ".";
        case Tok::DotDot: return "..";
        case Tok::DotDotEq: return "..=";
        case Tok::Comma: return ",";
        case Tok::Semi: return ";";
        case Tok::Colon: return ":";
        case Tok::Question: return "?";
        case Tok::LParen: return "(";
        case Tok::RParen: return ")";
        case Tok::LBracket: return "[";
        case Tok::RBracket: return "]";
        case Tok::LBrace: return "{";
        case Tok::RBrace: return "}";
        case Tok::Eof: return "EOF";
        case Tok::Unknown: return "UNKNOWN";
    }
    return "?";
}

} // namespace kinii
