#pragma once

#include <cctype>
#include <functional>
#include <string>

// `<source>:<line>: <message>`; without a line or source only what is known.
inline std::string formatSettingsError(const std::string& sourceName, int line, const std::string& message) {
    if (sourceName.empty()) {
        return message;
    }
    return sourceName + (line > 0 ? ":" + std::to_string(line) : "") + ": " + message;
}

// ASCII lowercase copy, the canonical form of ids.
inline std::string toLowerAscii(std::string text) {
    for (char& letter : text) {
        letter = static_cast<char>(std::tolower(static_cast<unsigned char>(letter)));
    }
    return text;
}

// 8-4-4-4-12 hex digits.
inline bool isUuid(const std::string& text) {
    if (text.size() != 36) {
        return false;
    }
    for (std::size_t index = 0; index < text.size(); ++index) {
        const bool isDash = index == 8 || index == 13 || index == 18 || index == 23;
        if (isDash ? text[index] != '-' : std::isxdigit(static_cast<unsigned char>(text[index])) == 0) {
            return false;
        }
    }
    return true;
}

// Logs one restart-only field and keeps the old value when the new one differs.
template <typename Value>
void keepRestartOnlyField(const char* fieldName, const Value& oldValue, Value& newValue,
                          const std::function<void(const std::string&)>& writeLog) {
    if (oldValue == newValue) return;
    writeLog(std::string("config: ") + fieldName + " requires restart, keeping the old value");
    newValue = oldValue;
}
