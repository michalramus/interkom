#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

namespace hcl {

struct Value;
struct ObjectEntry;
using List = std::vector<Value>;
using Object = std::vector<ObjectEntry>; // keys in source order

// One literal HCL value: null, bool, int64, double, string, list (tuple) or object.
struct Value {
    std::variant<std::nullptr_t, bool, std::int64_t, double, std::string, List, Object> data;

    Value();
    Value(std::nullptr_t);
    Value(bool boolValue);
    Value(int intValue);
    Value(std::int64_t intValue);
    Value(double doubleValue);
    Value(const char* stringValue);
    Value(std::string stringValue);
    Value(List listValue);
    Value(Object objectValue);

    bool isNull() const { return std::holds_alternative<std::nullptr_t>(data); }
    bool isBool() const { return std::holds_alternative<bool>(data); }
    bool isInt() const { return std::holds_alternative<std::int64_t>(data); }
    bool isDouble() const { return std::holds_alternative<double>(data); }
    bool isNumber() const { return isInt() || isDouble(); }
    bool isString() const { return std::holds_alternative<std::string>(data); }
    bool isList() const { return std::holds_alternative<List>(data); }
    bool isObject() const { return std::holds_alternative<Object>(data); }

    // The getters throw std::bad_variant_access on the wrong type.
    bool getBool() const { return std::get<bool>(data); }
    std::int64_t getInt() const { return std::get<std::int64_t>(data); }
    // An int is converted.
    double getDouble() const;
    const std::string& getString() const { return std::get<std::string>(data); }
    const List& getList() const { return std::get<List>(data); }
    const Object& getObject() const { return std::get<Object>(data); }
    // The value of the first entry with this key, or null if this is no object or the key is missing.
    const Value* findKey(const std::string& key) const;

    bool operator==(const Value& other) const;
};

struct ObjectEntry {
    std::string key;
    Value value;

    bool operator==(const ObjectEntry& other) const = default;
};

// Defined after ObjectEntry is complete.
inline Value::Value() : data(nullptr) {}
inline Value::Value(std::nullptr_t) : data(nullptr) {}
inline Value::Value(bool boolValue) : data(boolValue) {}
inline Value::Value(int intValue) : data(std::int64_t{intValue}) {}
inline Value::Value(std::int64_t intValue) : data(intValue) {}
inline Value::Value(double doubleValue) : data(doubleValue) {}
inline Value::Value(const char* stringValue) : data(std::string(stringValue)) {}
inline Value::Value(std::string stringValue) : data(std::move(stringValue)) {}
inline Value::Value(List listValue) : data(std::move(listValue)) {}
inline Value::Value(Object objectValue) : data(std::move(objectValue)) {}

// The canonical HCL text of a value: strings quoted and escaped, lists `[a, b]`, objects `{ k = v }`.
// Nullopt for a non-finite double.
std::optional<std::string> formatValue(const Value& value);

// True for a bare HCL identifier: ASCII letter or _ first, then letters, digits, _ or -; not a keyword.
bool isIdentifier(std::string_view text);

// A quoted, escaped HCL string literal.
std::string quoteString(const std::string& text);

} // namespace hcl
