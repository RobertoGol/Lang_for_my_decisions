// Реализация разрешённых типов KINII (см. type.h).

#include "kinii/type.h"

namespace kinii {

namespace {

TypePtr make(Type::Kind k) {
    auto t = std::make_shared<Type>();
    t->kind = k;
    return t;
}

} // namespace

TypePtr type_unknown() {
    static const TypePtr t = make(Type::Unknown);
    return t;
}
TypePtr type_void() {
    static const TypePtr t = make(Type::Void);
    return t;
}
TypePtr type_bool() {
    static const TypePtr t = make(Type::Bool);
    return t;
}
TypePtr type_char() {
    static const TypePtr t = make(Type::Char);
    return t;
}
TypePtr type_string() {
    static const TypePtr t = make(Type::String);
    return t;
}
TypePtr type_int(int bits, const std::string& name, bool is_signed) {
    auto t = make(Type::Int);
    t->int_bits = bits;
    t->name = name;
    t->is_signed = is_signed;
    return t;
}
TypePtr type_cell(const std::string& mod) {
    auto t = make(Type::Cell);
    t->name = mod;
    return t;
}
TypePtr type_list(TypePtr elem) {
    auto t = make(Type::List);
    t->elem = std::move(elem);
    return t;
}
TypePtr type_map(TypePtr key, TypePtr val) {
    auto t = make(Type::Map);
    t->elem = std::move(key);
    t->val = std::move(val);
    return t;
}
TypePtr type_array(TypePtr elem, uint32_t len) {
    auto t = make(Type::Array);
    t->elem = std::move(elem);
    t->array_len = len;
    return t;
}
TypePtr type_struct(const std::string& name) {
    auto t = make(Type::Struct);
    t->name = name;
    return t;
}
TypePtr type_enum(const std::string& name) {
    auto t = make(Type::Enum);
    t->name = name;
    return t;
}
TypePtr type_map_entry(TypePtr key, TypePtr val) {
    auto t = make(Type::MapEntry);
    t->elem = std::move(key);
    t->val = std::move(val);
    return t;
}
TypePtr type_fn(std::vector<TypePtr> params, TypePtr ret) {
    auto t = make(Type::Fn);
    t->fn_params = std::move(params);
    t->fn_ret = std::move(ret);
    return t;
}

TypePtr type_channel(TypePtr elem) { // L-12
    auto t = make(Type::Channel);
    t->elem = std::move(elem);
    return t;
}

TypePtr resolve_type(const TypeExpr* t) {
    if (!t) return type_unknown();
    switch (t->kind) {
        case TypeExpr::Named: {
            const std::string& n = t->name;
            if (n == "u8") return type_int(8, n);
            if (n == "u16") return type_int(16, n);
            if (n == "u32") return type_int(32, n);
            if (n == "u64") return type_int(64, n);
            if (n == "i8") return type_int(8, n, true);
            if (n == "i16") return type_int(16, n, true);
            if (n == "i32") return type_int(32, n, true);
            if (n == "i64") return type_int(64, n, true);
            if (n == "ptr") return type_int(64, n);
            if (n == "v_addr") return type_int(64, n);
            if (n == "v_word") return type_int(32, n);
            if (n == "bool") return type_bool();
            if (n == "char") return type_char();
            if (n == "string") return type_string();
            return type_struct(n); // имя структуры (или мусор — валидация в T-6)
        }
        case TypeExpr::Cell:
            return type_cell(t->name);
        case TypeExpr::List:
            return type_list(resolve_type(t->elem.get()));
        case TypeExpr::Map:
            return type_map(resolve_type(t->elem.get()), resolve_type(t->val.get()));
        case TypeExpr::Array:
            return type_array(resolve_type(t->elem.get()), t->array_len);
        case TypeExpr::Channel: // L-12
            return type_channel(resolve_type(t->elem.get()));
        case TypeExpr::Fn: { // L-5: fn(T...) [-> R], без '->' — void
            std::vector<TypePtr> params;
            for (const auto& pt : t->params)
                params.push_back(resolve_type(pt.get()));
            return type_fn(params,
                           t->elem ? resolve_type(t->elem.get()) : type_void());
        }
    }
    return type_unknown();
}

bool types_equal(const Type& a, const Type& b) {
    if (a.kind != b.kind) return false;
    switch (a.kind) {
        case Type::Unknown:
        case Type::Void:
        case Type::Bool:
        case Type::Char:
        case Type::String:
            return true;
        case Type::Int:
            return a.int_bits == b.int_bits && a.is_signed == b.is_signed;
        case Type::Cell:
            return true; // модификатор на равенство типов не влияет
        case Type::Struct:
        case Type::Enum:
            return a.name == b.name;
        case Type::List:
            return (!a.elem || !b.elem) ? (!a.elem && !b.elem)
                                        : types_equal(*a.elem, *b.elem);
        case Type::Map:
        case Type::MapEntry:
            return types_equal(*a.elem, *b.elem) && types_equal(*a.val, *b.val);
        case Type::Array:
            return a.array_len == b.array_len && types_equal(*a.elem, *b.elem);
        case Type::Channel:
            return (!a.elem || !b.elem) ? (!a.elem && !b.elem)
                                        : types_equal(*a.elem, *b.elem);
        case Type::Fn:
            if (a.fn_params.size() != b.fn_params.size()) return false;
            for (size_t i = 0; i < a.fn_params.size(); ++i)
                if (!types_equal(*a.fn_params[i], *b.fn_params[i])) return false;
            return types_equal(*a.fn_ret, *b.fn_ret);
    }
    return false;
}

bool types_assignable(const Type& dst, const Type& src) {
    if (dst.kind == Type::Unknown || src.kind == Type::Unknown) return true;
    if (types_equal(dst, src)) return true;
    if (dst.kind == Type::Int && src.kind == Type::Int) return true;
    if (dst.kind == Type::Cell || src.kind == Type::Cell) return true;
    switch (dst.kind) {
        case Type::List:
            return src.kind == Type::List && dst.elem && src.elem &&
                   types_assignable(*dst.elem, *src.elem);
        case Type::Map:
            return src.kind == Type::Map && dst.elem && src.elem && dst.val &&
                   src.val && types_assignable(*dst.elem, *src.elem) &&
                   types_assignable(*dst.val, *src.val);
        case Type::Array:
            return src.kind == Type::Array && dst.array_len == src.array_len &&
                   dst.elem && src.elem &&
                   types_assignable(*dst.elem, *src.elem);
        case Type::Channel: // L-12: канал неизвестного элемента — assignable
            return src.kind == Type::Channel &&
                   (!dst.elem || !src.elem ||
                    dst.elem->kind == Type::Unknown ||
                    src.elem->kind == Type::Unknown ||
                    types_assignable(*dst.elem, *src.elem));
        default:
            return false;
    }
}

uint32_t type_byte_size(const Type* t) {
    if (!t) return 0;
    switch (t->kind) {
        case Type::Bool:
        case Type::Char:
            return 1;
        case Type::Int:
            return (uint32_t)(t->int_bits / 8);
        case Type::Array:
            return t->array_len * type_byte_size(t->elem.get());
        default:
            return 0;
    }
}

std::string type_to_text(const Type* t) {
    if (!t || t->kind == Type::Unknown) return "<неизвестно>";
    switch (t->kind) {
        case Type::Void: return "void";
        case Type::Bool: return "bool";
        case Type::Char: return "char";
        case Type::String: return "string";
        case Type::Int:
            return t->name.empty() ? ("u" + std::to_string(t->int_bits)) : t->name;
        case Type::Cell:
            return t->name.empty() ? "cell" : "cell:" + t->name;
        case Type::Channel:
            return "channel<" + type_to_text(t->elem.get()) + ">";
        case Type::List:
            return "list<" + type_to_text(t->elem.get()) + ">";
        case Type::Map:
            return "map<" + type_to_text(t->elem.get()) + ", " +
                   type_to_text(t->val.get()) + ">";
        case Type::MapEntry:
            return "<запись словаря>";
        case Type::Array:
            return type_to_text(t->elem.get()) + "[" + std::to_string(t->array_len) + "]";
        case Type::Struct:
        case Type::Enum:
            return t->name;
        case Type::Fn: {
            std::string s = "fn(";
            for (size_t i = 0; i < t->fn_params.size(); ++i) {
                if (i) s += ", ";
                s += type_to_text(t->fn_params[i].get());
            }
            s += ") -> " + type_to_text(t->fn_ret.get());
            return s;
        }
    }
    return "?";
}

} // namespace kinii
