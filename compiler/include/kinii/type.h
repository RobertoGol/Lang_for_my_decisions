#pragma once
// Внутренний (разрешённый) тип KINII — фаза T-1.
//
// TypeExpr в ast.h — синтаксическая запись («как написано в исходнике»).
// Type здесь — тип ПОСЛЕ разрешения: примитивы распознаны по именам и
// ширине, у списков/словарей/массивов рекурсивные типы элементов, у fn
// есть сигнатура. Семантика сравнивает типы ТОЛЬКО через types_equal /
// types_assignable; строки нужны лишь для сообщений человеку
// (type_to_text). Сравнение вида type_text=="u32" запрещено: литерал 1
// и объявленный u32 совпадали строками случайно, а list<u32> и u32[3]
// по строкам не сравнивались никак (фасад, см. AUDIT).

#include "kinii/ast.h"

#include <cstdint>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace kinii {

struct Type {
    enum Kind {
        Unknown,  // тип не вычислен (неизвестное имя, пустой литерал и т.п.)
        Void,
        Bool,
        Char,     // L-2: один байт-символ; индексация строки даёт Char
        Int,      // name: "u8"/"u16"/"u32"/"u64"/"i8".."i64"/"ptr"/"v_word"/"v_addr"
        String,
        List,     // elem
        Map,      // elem=ключ, val=значение
        Array,    // elem, array_len
        Struct,   // name; fields
        Enum,     // name
        Fn,       // fn_params, fn_ret
        Channel,  // channel<T>: elem = T (L-12; очередь с блокировкой)
        Cell,     // name = модификатор ("" = vocal)
        MapEntry, // запись словаря из for-in: elem=ключ, val=значение (.key/.value)
    };
    Kind kind = Unknown;
    std::string name;
    int int_bits = 0;       // Int: 8/16/32/64
    bool is_signed = false; // Int: i8..i64 (L-1) против u8..u64
    uint32_t array_len = 0; // Array
    std::shared_ptr<Type> elem;
    std::shared_ptr<Type> val;
    // Struct: поля (имя, тип) в порядке объявления
    std::vector<std::pair<std::string, std::shared_ptr<Type>>> fields;
    // Fn: сигнатура
    std::vector<std::shared_ptr<Type>> fn_params;
    std::shared_ptr<Type> fn_ret;
};

using TypePtr = std::shared_ptr<Type>;

// Фабрики. Скаляры-одиночки (unknown/void/bool/string) разделяемы и
// никогда не мутируются; контейнеры и Int создаются свежими.
TypePtr type_unknown();
TypePtr type_void();
TypePtr type_bool();
TypePtr type_char();
TypePtr type_string();
TypePtr type_int(int bits, const std::string& name, bool is_signed = false);
TypePtr type_cell(const std::string& mod);
TypePtr type_list(TypePtr elem);
TypePtr type_map(TypePtr key, TypePtr val);
TypePtr type_array(TypePtr elem, uint32_t len);
TypePtr type_struct(const std::string& name);
TypePtr type_enum(const std::string& name);
TypePtr type_map_entry(TypePtr key, TypePtr val);
TypePtr type_fn(std::vector<TypePtr> params, TypePtr ret);
TypePtr type_channel(TypePtr elem); // L-12

// Синтаксический TypeExpr -> разрешённый Type. Без реестра проекта:
// незнакомое имя становится Struct(name) — валидность имени проверяет
// семантика по реестру (T-6), а не разрешение.
TypePtr resolve_type(const TypeExpr* t);

// Структурное равенство. Int — по ширине (u32 == v_word по смыслу битности).
bool types_equal(const Type& a, const Type& b);

// Присваиваемость dst <- src:
//   - Unknown с любой стороны пропускает (нет основания для ошибки);
//   - int <-> int любой ширины (ширина литерала отдельно ловится K2005);
//   - cell с любой стороны пропускает (совместимость ячеек — не дело типов);
//   - списки/словари/массивы — рекурсивно по элементам (у массива ещё и длина);
//   - иначе — строгое равенство.
bool types_assignable(const Type& dst, const Type& src);

// Размер в байтах (примитивы и массивы; 0 = не фиксирован/куча).
uint32_t type_byte_size(const Type* t);

// Только для сообщений человеку. nullptr/Unknown -> "<неизвестно>".
std::string type_to_text(const Type* t);

} // namespace kinii
