#include "hcl/HclValue.hpp"

#include <cmath>
#include <cstdio>
#include <locale>
#include <sstream>

namespace hcl {

namespace {

// Shortest decimal text that reads back as the same double, with a '.' or exponent.
std::string formatDouble(double number) {
    std::string numberText;
    for (int precision = 15; precision <= 17; ++precision) {
        std::ostringstream stream;
        stream.imbue(std::locale::classic());
        stream.precision(precision);
        stream << number;
        numberText = stream.str();
        std::istringstream readBack(numberText);
        readBack.imbue(std::locale::classic());
        double readNumber = 0.0;
        readBack >> readNumber;
        if (readNumber == number) {
            break;
        }
    }
    // HCL needs digits after the dot and before an exponent.
    std::size_t exponentPos = numberText.find_first_of("eE");
    std::string mantissaText = numberText.substr(0, exponentPos);
    std::string exponentText = exponentPos == std::string::npos ? "" : numberText.substr(exponentPos);
    if (mantissaText.find('.') == std::string::npos) {
        mantissaText += ".0";
    }
    if (!exponentText.empty() && exponentText[1] == '+') {
        exponentText.erase(1, 1);
    }
    return mantissaText + exponentText;
}

} // namespace

bool isIdentifier(std::string_view text) {
    if (text.empty()) {
        return false;
    }
    auto isAsciiLetter = [](char c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_'; };
    if (!isAsciiLetter(text[0])) {
        return false;
    }
    for (char c : text) {
        if (!isAsciiLetter(c) && !(c >= '0' && c <= '9') && c != '-') {
            return false;
        }
    }
    for (std::string_view keyword : {"true", "false", "null", "for", "if", "in"}) {
        if (text == keyword) {
            return false;
        }
    }
    return true;
}

double Value::getDouble() const {
    if (isInt()) {
        return static_cast<double>(getInt());
    }
    return std::get<double>(data);
}

const Value* Value::findKey(const std::string& key) const {
    if (!isObject()) {
        return nullptr;
    }
    for (const ObjectEntry& entry : getObject()) {
        if (entry.key == key) {
            return &entry.value;
        }
    }
    return nullptr;
}

bool Value::operator==(const Value& other) const { return data == other.data; }

std::string quoteString(const std::string& text) {
    std::string quotedText = "\"";
    for (std::size_t i = 0; i < text.size(); ++i) {
        char c = text[i];
        std::size_t runEnd = i;
        while ((c == '$' || c == '%') && runEnd < text.size() && text[runEnd] == c) {
            ++runEnd;
        }
        bool isTemplateStart = runEnd > i && runEnd < text.size() && text[runEnd] == '{';
        if (isTemplateStart && runEnd - i > 1) {
            // Only the last character of the run may use the doubled form.
            quotedText += c == '$' ? "\\u0024" : "\\u0025";
        } else if (isTemplateStart) {
            quotedText += c;
            quotedText += c;
        } else if (c == '"') {
            quotedText += "\\\"";
        } else if (c == '\\') {
            quotedText += "\\\\";
        } else if (c == '\n') {
            quotedText += "\\n";
        } else if (c == '\r') {
            quotedText += "\\r";
        } else if (c == '\t') {
            quotedText += "\\t";
        } else if (static_cast<unsigned char>(c) < 0x20) {
            char escapeText[8];
            std::snprintf(escapeText, sizeof(escapeText), "\\u%04x", static_cast<unsigned>(c));
            quotedText += escapeText;
        } else {
            quotedText += c;
        }
    }
    return quotedText + "\"";
}

std::optional<std::string> formatValue(const Value& value) {
    if (value.isNull()) {
        return "null";
    }
    if (value.isBool()) {
        return value.getBool() ? "true" : "false";
    }
    if (value.isInt()) {
        return std::to_string(value.getInt());
    }
    if (value.isDouble()) {
        double number = value.getDouble();
        if (!std::isfinite(number)) {
            return std::nullopt;
        }
        return formatDouble(number);
    }
    if (value.isString()) {
        return quoteString(value.getString());
    }
    if (value.isList()) {
        std::string listText = "[";
        for (const Value& element : value.getList()) {
            std::optional<std::string> elementText = formatValue(element);
            if (!elementText) {
                return std::nullopt;
            }
            listText += (listText.size() > 1 ? ", " : "") + *elementText;
        }
        return listText + "]";
    }
    const Object& object = value.getObject();
    if (object.empty()) {
        return "{}";
    }
    std::string objectText = "{ ";
    for (std::size_t i = 0; i < object.size(); ++i) {
        std::optional<std::string> elementText = formatValue(object[i].value);
        if (!elementText) {
            return std::nullopt;
        }
        std::string keyText = isIdentifier(object[i].key) ? object[i].key : quoteString(object[i].key);
        objectText += (i > 0 ? ", " : "") + keyText + " = " + *elementText;
    }
    return objectText + " }";
}

} // namespace hcl
