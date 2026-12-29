#include "hcl/HclDocument.hpp"

#include <tree_sitter/api.h>

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <charconv>
#include <filesystem>
#include <fstream>
#include <limits>
#include <locale>
#include <memory>
#include <sstream>
#include <system_error>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

extern "C" const TSLanguage* tree_sitter_hcl(void);

namespace hcl {

// A filesystem path from UTF-8 text on every platform.
std::filesystem::path getPathFromUtf8(const std::string& text) {
    return std::filesystem::path(std::u8string(reinterpret_cast<const char8_t*>(text.data()), text.size()));
}

namespace {

std::string_view getNodeType(TSNode node) { return ts_node_type(node); }

int getNodeLine(TSNode node) { return static_cast<int>(ts_node_start_point(node).row) + 1; }

#ifdef _WIN32
// Creates the file, writes all text and flushes it to disk.
bool writeFileDurably(const std::filesystem::path& filePath, const std::string& text) {
    HANDLE fileHandle = CreateFileW(filePath.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (fileHandle == INVALID_HANDLE_VALUE) {
        return false;
    }
    bool isWritten = true;
    for (std::size_t doneBytes = 0; isWritten && doneBytes < text.size();) {
        DWORD writtenBytes = 0;
        isWritten = WriteFile(fileHandle, text.data() + doneBytes, static_cast<DWORD>(text.size() - doneBytes),
                              &writtenBytes, nullptr) != 0;
        doneBytes += writtenBytes;
    }
    isWritten = isWritten && FlushFileBuffers(fileHandle) != 0;
    return CloseHandle(fileHandle) != 0 && isWritten;
}
#else
// Flushes the file to stable storage.
bool syncFileDescriptor(int fileDescriptor) {
#ifdef __APPLE__
    // Plain fsync does not flush the drive cache on macOS.
    if (::fcntl(fileDescriptor, F_FULLFSYNC) != -1) {
        return true;
    }
#endif
    return ::fsync(fileDescriptor) == 0;
}

// Creates the file with the given permission bits (the target's, if any), writes all text and syncs it.
bool writeFileDurably(const std::filesystem::path& filePath, const std::string& text, std::optional<mode_t> modeBits) {
    int fileDescriptor = ::open(filePath.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0666);
    if (fileDescriptor < 0) {
        return false;
    }
    bool isWritten = true;
    for (std::size_t doneBytes = 0; isWritten && doneBytes < text.size();) {
        ssize_t writtenBytes = ::write(fileDescriptor, text.data() + doneBytes, text.size() - doneBytes);
        if (writtenBytes < 0) {
            isWritten = errno == EINTR;
        } else {
            doneBytes += static_cast<std::size_t>(writtenBytes);
        }
    }
    isWritten = isWritten && (!modeBits || ::fchmod(fileDescriptor, *modeBits) == 0) && syncFileDescriptor(fileDescriptor);
    return ::close(fileDescriptor) == 0 && isWritten;
}

// Flushes the directory entry of a renamed file.
bool syncDirectory(const std::filesystem::path& directoryPath) {
    int directoryDescriptor = ::open(directoryPath.c_str(), O_RDONLY | O_CLOEXEC);
    if (directoryDescriptor < 0) {
        return false;
    }
    bool isSynced = syncFileDescriptor(directoryDescriptor);
    return ::close(directoryDescriptor) == 0 && isSynced;
}
#endif

// The children that are not comments.
std::vector<TSNode> getChildren(TSNode node) {
    std::vector<TSNode> children;
    std::uint32_t childCount = ts_node_child_count(node);
    for (std::uint32_t i = 0; i < childCount; ++i) {
        TSNode child = ts_node_child(node, i);
        if (!ts_node_is_extra(child)) {
            children.push_back(child);
        }
    }
    return children;
}

bool isBlank(std::string_view text, std::size_t startByte, std::size_t endByte) {
    for (std::size_t i = startByte; i < endByte; ++i) {
        if (text[i] != ' ' && text[i] != '\t') {
            return false;
        }
    }
    return true;
}

std::size_t getLineStart(std::string_view text, std::size_t byte) {
    std::size_t newlinePos = text.rfind('\n', byte == 0 ? 0 : byte - 1);
    return (byte == 0 || newlinePos == std::string_view::npos) ? 0 : newlinePos + 1;
}

// The spaces and tabs at the start of the line holding this byte.
std::string getLineIndentation(std::string_view text, std::size_t byte) {
    std::size_t lineStart = getLineStart(text, byte);
    std::size_t indentEnd = lineStart;
    while (indentEnd < byte && (text[indentEnd] == ' ' || text[indentEnd] == '\t')) {
        ++indentEnd;
    }
    return std::string(text.substr(lineStart, indentEnd - lineStart));
}

void appendUtf8(std::string& output, std::uint32_t codePoint) {
    if (codePoint < 0x80) {
        output += static_cast<char>(codePoint);
    } else if (codePoint < 0x800) {
        output += static_cast<char>(0xC0 | (codePoint >> 6));
        output += static_cast<char>(0x80 | (codePoint & 0x3F));
    } else if (codePoint < 0x10000) {
        output += static_cast<char>(0xE0 | (codePoint >> 12));
        output += static_cast<char>(0x80 | ((codePoint >> 6) & 0x3F));
        output += static_cast<char>(0x80 | (codePoint & 0x3F));
    } else {
        output += static_cast<char>(0xF0 | (codePoint >> 18));
        output += static_cast<char>(0x80 | ((codePoint >> 12) & 0x3F));
        output += static_cast<char>(0x80 | ((codePoint >> 6) & 0x3F));
        output += static_cast<char>(0x80 | (codePoint & 0x3F));
    }
}

// Decodes the escapes of a quoted string body; nullopt on a bad escape.
std::optional<std::string> decodeQuoted(std::string_view rawText) {
    std::string decodedText;
    for (std::size_t i = 0; i < rawText.size(); ++i) {
        char c = rawText[i];
        bool isDoubledTemplateStart = (c == '$' || c == '%') && rawText.substr(i, 3) == std::string{c, c, '{'};
        if (isDoubledTemplateStart) {
            decodedText += c;
            ++i;
            continue;
        }
        if ((c == '$' || c == '%') && rawText.substr(i + 1, 1) == "{") {
            return std::nullopt;
        }
        if (c != '\\') {
            decodedText += c;
            continue;
        }
        if (++i >= rawText.size()) {
            return std::nullopt;
        }
        char escapeChar = rawText[i];
        switch (escapeChar) {
        case 'n': decodedText += '\n'; break;
        case 'r': decodedText += '\r'; break;
        case 't': decodedText += '\t'; break;
        case '"': decodedText += '"'; break;
        case '\\': decodedText += '\\'; break;
        case 'u':
        case 'U': {
            std::size_t digitCount = escapeChar == 'u' ? 4 : 8;
            if (i + digitCount >= rawText.size()) {
                return std::nullopt;
            }
            std::uint32_t codePoint = 0;
            const char* digitsStart = rawText.data() + i + 1;
            auto [digitsEnd, errorCode] = std::from_chars(digitsStart, digitsStart + digitCount, codePoint, 16);
            if (errorCode != std::errc() || digitsEnd != digitsStart + digitCount || codePoint > 0x10FFFF) {
                return std::nullopt;
            }
            appendUtf8(decodedText, codePoint);
            i += digitCount;
            break;
        }
        default: return std::nullopt;
        }
    }
    return decodedText;
}

// Heredoc body: drops the first newline, keeps the last, `<<-` strips the common indentation.
std::string decodeHeredoc(std::string_view rawText, bool isIndented) {
    if (!rawText.empty() && rawText.front() == '\r') {
        rawText.remove_prefix(1);
    }
    if (!rawText.empty() && rawText.front() == '\n') {
        rawText.remove_prefix(1);
    }
    std::size_t lastNewline = rawText.rfind('\n');
    rawText = lastNewline == std::string_view::npos ? std::string_view{} : rawText.substr(0, lastNewline + 1);
    std::vector<std::string_view> lines;
    for (std::size_t lineStart = 0; lineStart < rawText.size();) {
        std::size_t lineEnd = rawText.find('\n', lineStart);
        lines.push_back(rawText.substr(lineStart, lineEnd + 1 - lineStart));
        lineStart = lineEnd + 1;
    }
    std::size_t commonIndent = 0;
    if (isIndented) {
        commonIndent = std::string_view::npos;
        for (std::string_view line : lines) {
            std::size_t indent = line.find_first_not_of(" \t");
            if (indent != std::string_view::npos && line[indent] != '\n' && line[indent] != '\r') {
                commonIndent = std::min(commonIndent, indent);
            }
        }
        if (commonIndent == std::string_view::npos) {
            commonIndent = 0;
        }
    }
    std::string decodedText;
    for (std::string_view line : lines) {
        std::string_view keptLine = line.substr(std::min(commonIndent, line.find_first_not_of(" \t")));
        for (std::size_t i = 0; i < keptLine.size(); ++i) {
            char c = keptLine[i];
            decodedText += c;
            if ((c == '$' || c == '%') && keptLine.substr(i, 3) == std::string{c, c, '{'}) {
                ++i;
            }
        }
    }
    return decodedText;
}

std::optional<TSNode> findFirstErrorNode(TSNode node) {
    if (ts_node_is_error(node) || ts_node_is_missing(node)) {
        return node;
    }
    if (!ts_node_has_error(node)) {
        return std::nullopt;
    }
    std::uint32_t childCount = ts_node_child_count(node);
    for (std::uint32_t i = 0; i < childCount; ++i) {
        if (std::optional<TSNode> errorNode = findFirstErrorNode(ts_node_child(node, i))) {
            return errorNode;
        }
    }
    return node;
}

// The 1-based column of the node start, counted in UTF-8 characters.
std::size_t getErrorColumn(std::string_view text, TSNode node) {
    std::size_t startByte = ts_node_start_byte(node);
    std::size_t columnCount = 1;
    for (std::size_t i = getLineStart(text, startByte); i < startByte; ++i) {
        if ((static_cast<unsigned char>(text[i]) & 0xC0) != 0x80) {
            ++columnCount;
        }
    }
    return columnCount;
}

// What a syntax error node stands for: a missing closing bracket or the unexpected text.
std::string getSyntaxErrorDetail(TSNode errorNode, std::string_view text) {
    std::string_view missingType = getNodeType(errorNode);
    if (ts_node_is_missing(errorNode) && (missingType == "}" || missingType == "]" || missingType == ")")) {
        return "missing \"" + std::string(missingType) + "\"";
    }
    std::string_view restText = text.substr(ts_node_start_byte(errorNode));
    restText = restText.substr(0, std::min<std::size_t>(restText.find('\n'), 20));
    return restText.empty() ? "unexpected end of file" : "unexpected \"" + std::string(restText) + "\"";
}

// Builds the Body model of a parsed file.
class ModelBuilder {
public:
    explicit ModelBuilder(std::string_view text) : text_(text) {}

    void buildBody(TSNode bodyNode, Body& body, const std::string& fallbackIndentation) {
        for (TSNode child : getChildren(bodyNode)) {
            if (getNodeType(child) == "attribute") {
                body.items.push_back({buildAttribute(child)});
            } else if (getNodeType(child) == "block") {
                body.items.push_back({buildBlock(child)});
            }
        }
        body.indentation = fallbackIndentation;
        if (!body.items.empty()) {
            std::size_t firstStart = body.items.front().isBlock() ? body.items.front().getBlock().range.startByte
                                                                  : body.items.front().getAttribute().range.startByte;
            if (isBlank(text_, getLineStart(text_, firstStart), firstStart)) {
                body.indentation = getLineIndentation(text_, firstStart);
            }
        }
    }

    // The first unreadable block label, if any.
    const std::optional<HclError>& getLabelError() const { return labelError_; }

private:
    std::string_view getText(TSNode node) const {
        std::uint32_t startByte = ts_node_start_byte(node);
        return text_.substr(startByte, ts_node_end_byte(node) - startByte);
    }

    Attribute buildAttribute(TSNode node) {
        Attribute attribute;
        attribute.line = getNodeLine(node);
        attribute.range = {ts_node_start_byte(node), ts_node_end_byte(node)};
        for (TSNode child : getChildren(node)) {
            if (getNodeType(child) == "identifier") {
                attribute.name = std::string(getText(child));
            } else if (getNodeType(child) == "expression") {
                attribute.valueRange = {ts_node_start_byte(child), ts_node_end_byte(child)};
                error_.reset();
                if (std::optional<Value> value = readExpression(child)) {
                    attribute.value.value = std::move(value);
                } else {
                    attribute.value.error = error_;
                }
            }
        }
        return attribute;
    }

    Block buildBlock(TSNode node) {
        Block block;
        block.line = getNodeLine(node);
        block.range = {ts_node_start_byte(node), ts_node_end_byte(node)};
        block.indentation = getLineIndentation(text_, block.range.startByte);
        std::optional<TSNode> bodyNode;
        for (TSNode child : getChildren(node)) {
            std::string_view childType = getNodeType(child);
            if (childType == "identifier") {
                (block.type.empty() ? block.type : block.labels.emplace_back()) = std::string(getText(child));
            } else if (childType == "string_lit") {
                error_.reset();
                if (std::optional<std::string> labelText = readStringLit(child)) {
                    block.labels.push_back(std::move(*labelText));
                } else {
                    setUnsupported(child);
                    if (!labelError_) {
                        labelError_ = error_;
                    }
                }
            } else if (childType == "body") {
                bodyNode = child;
            } else if (childType == "block_start") {
                block.bodyStartByte = ts_node_end_byte(child);
            } else if (childType == "block_end") {
                block.bodyEndByte = ts_node_start_byte(child);
            }
        }
        std::string nestedIndentation = block.indentation + "  ";
        if (bodyNode) {
            buildBody(*bodyNode, block.body, nestedIndentation);
        } else {
            block.body.indentation = nestedIndentation;
        }
        return block;
    }

    std::nullopt_t setUnsupported(TSNode node) {
        if (!error_) {
            int line = getNodeLine(node);
            error_ = HclError{HclError::Kind::UnsupportedExpression,
                              "unsupported expression at line " + std::to_string(line), line};
        }
        return std::nullopt;
    }

    std::optional<std::string> readStringLit(TSNode node) const {
        std::vector<TSNode> children = getChildren(node);
        std::uint32_t rawStart = ts_node_end_byte(children.front());
        std::uint32_t rawEnd = ts_node_start_byte(children.back());
        return decodeQuoted(text_.substr(rawStart, rawEnd - rawStart));
    }

    // A number literal; an integer outside int64 reads as a double.
    std::optional<Value> readNumber(TSNode node, bool isNegative) {
        std::string_view numberText = getText(node);
        std::string signedText = (isNegative ? "-" : "") + std::string(numberText);
        bool isHex = numberText.rfind("0x", 0) == 0;
        if (!isHex && numberText.find_first_of(".eE") == std::string_view::npos) {
            std::int64_t intValue = 0;
            auto [numberEnd, errorCode] =
                std::from_chars(signedText.data(), signedText.data() + signedText.size(), intValue);
            if (errorCode == std::errc() && numberEnd == signedText.data() + signedText.size()) {
                return Value(intValue);
            }
            if (errorCode != std::errc::result_out_of_range) {
                return setUnsupported(node);
            }
        }
        if (isHex) {
            std::uint64_t unsignedValue = 0;
            auto [numberEnd, errorCode] =
                std::from_chars(numberText.data() + 2, numberText.data() + numberText.size(), unsignedValue, 16);
            if (errorCode != std::errc() || numberEnd != numberText.data() + numberText.size()) {
                return setUnsupported(node);
            }
            if (unsignedValue <= static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max())) {
                std::int64_t intValue = static_cast<std::int64_t>(unsignedValue);
                return Value(isNegative ? -intValue : intValue);
            }
            return Value(static_cast<double>(unsignedValue) * (isNegative ? -1 : 1));
        }
        std::istringstream stream{signedText};
        stream.imbue(std::locale::classic());
        double doubleValue = 0.0;
        stream >> doubleValue;
        if (stream.fail()) {
            return setUnsupported(node);
        }
        return Value(doubleValue);
    }

    std::optional<Value> readLiteral(TSNode node, bool isNegative = false) {
        std::vector<TSNode> children = getChildren(node);
        if (children.size() != 1) {
            return setUnsupported(node);
        }
        TSNode literalNode = children.front();
        std::string_view literalType = getNodeType(literalNode);
        if (literalType == "numeric_lit") {
            return readNumber(literalNode, isNegative);
        }
        if (literalType == "bool_lit") {
            return Value(getText(literalNode) == "true");
        }
        if (literalType == "null_lit") {
            return Value();
        }
        if (literalType == "string_lit") {
            if (std::optional<std::string> stringValue = readStringLit(literalNode)) {
                return Value(std::move(*stringValue));
            }
        }
        return setUnsupported(literalNode);
    }

    std::optional<Value> readTuple(TSNode node) {
        List listValue;
        for (TSNode child : getChildren(node)) {
            if (getNodeType(child) == "expression") {
                std::optional<Value> elementValue = readExpression(child);
                if (!elementValue) {
                    return std::nullopt;
                }
                listValue.push_back(std::move(*elementValue));
            }
        }
        return Value(std::move(listValue));
    }

    // An object key: a bare identifier or a literal string.
    std::optional<std::string> readObjectKey(TSNode keyNode) {
        std::vector<TSNode> children = getChildren(keyNode);
        if (children.size() == 1 && getNodeType(children.front()) == "variable_expr") {
            return std::string(getText(children.front()));
        }
        if (children.size() == 1 && getNodeType(children.front()) == "literal_value") {
            std::optional<Value> keyValue = readLiteral(children.front());
            if (keyValue && keyValue->isString()) {
                return keyValue->getString();
            }
        }
        setUnsupported(keyNode);
        return std::nullopt;
    }

    std::optional<Value> readObject(TSNode node) {
        Object objectValue;
        for (TSNode child : getChildren(node)) {
            if (getNodeType(child) != "object_elem") {
                continue;
            }
            std::optional<std::string> key = readObjectKey(ts_node_child_by_field_name(child, "key", 3));
            if (!key) {
                return std::nullopt;
            }
            std::optional<Value> elementValue = readExpression(ts_node_child_by_field_name(child, "val", 3));
            if (!elementValue) {
                return std::nullopt;
            }
            objectValue.push_back({std::move(*key), std::move(*elementValue)});
        }
        return Value(std::move(objectValue));
    }

    std::optional<Value> readHeredoc(TSNode node) {
        std::vector<TSNode> children = getChildren(node);
        std::vector<TSNode> identifierNodes;
        bool isIndented = false;
        for (TSNode child : children) {
            std::string_view childType = getNodeType(child);
            if (childType == "heredoc_start") {
                isIndented = getText(child) == "<<-";
            } else if (childType == "heredoc_identifier") {
                identifierNodes.push_back(child);
            } else if (childType != "template_literal") {
                return setUnsupported(child);
            }
        }
        if (identifierNodes.size() != 2) {
            return setUnsupported(node);
        }
        std::uint32_t rawStart = ts_node_end_byte(identifierNodes[0]);
        std::uint32_t rawEnd = ts_node_start_byte(identifierNodes[1]);
        return Value(decodeHeredoc(text_.substr(rawStart, rawEnd - rawStart), isIndented));
    }

    // A single expression term; anything but literals, tuples, objects, heredocs and negative numbers is unsupported.
    std::optional<Value> readTerm(TSNode node) {
        std::string_view termType = getNodeType(node);
        std::vector<TSNode> children = getChildren(node);
        if (termType == "literal_value") {
            return readLiteral(node);
        }
        if (termType == "collection_value" && children.size() == 1) {
            return getNodeType(children.front()) == "tuple" ? readTuple(children.front()) : readObject(children.front());
        }
        if (termType == "template_expr" && children.size() == 1 && getNodeType(children.front()) == "heredoc_template") {
            return readHeredoc(children.front());
        }
        if (termType == "operation" && children.size() == 1 && getNodeType(children.front()) == "unary_operation") {
            std::vector<TSNode> operationChildren = getChildren(children.front());
            if (operationChildren.size() == 2 && getText(operationChildren[0]) == "-" &&
                getNodeType(operationChildren[1]) == "literal_value") {
                std::optional<Value> numberValue = readLiteral(operationChildren[1], true);
                if (numberValue && numberValue->isNumber()) {
                    return numberValue;
                }
            }
        }
        return setUnsupported(node);
    }

    std::optional<Value> readExpression(TSNode node) {
        std::vector<TSNode> children = getChildren(node);
        if (children.size() != 1) {
            return setUnsupported(node);
        }
        return readTerm(children.front());
    }

    std::string_view text_;
    std::optional<HclError> error_;
    std::optional<HclError> labelError_;
};

struct ParserDeleter {
    void operator()(TSParser* parser) const { ts_parser_delete(parser); }
};
struct TreeDeleter {
    void operator()(TSTree* tree) const { ts_tree_delete(tree); }
};

} // namespace

std::vector<const Attribute*> Body::getAttributes() const {
    std::vector<const Attribute*> attributes;
    for (const BodyItem& item : items) {
        if (!item.isBlock()) {
            attributes.push_back(&item.getAttribute());
        }
    }
    return attributes;
}

std::vector<const Block*> Body::getBlocks() const {
    std::vector<const Block*> blocks;
    for (const BodyItem& item : items) {
        if (item.isBlock()) {
            blocks.push_back(&item.getBlock());
        }
    }
    return blocks;
}

const Attribute* Body::findAttribute(std::string_view name) const {
    for (const BodyItem& item : items) {
        if (!item.isBlock() && item.getAttribute().name == name) {
            return &item.getAttribute();
        }
    }
    return nullptr;
}

const Block* Body::findBlock(std::string_view type, const std::vector<std::string>& labels) const {
    for (const BodyItem& item : items) {
        if (item.isBlock() && item.getBlock().type == type && item.getBlock().labels == labels) {
            return &item.getBlock();
        }
    }
    return nullptr;
}

ParseResult HclDocument::parse(std::string text, std::string sourceName) {
    std::unique_ptr<TSParser, ParserDeleter> parser(ts_parser_new());
    ts_parser_set_language(parser.get(), tree_sitter_hcl());
    std::unique_ptr<TSTree, TreeDeleter> tree(
        ts_parser_parse_string(parser.get(), nullptr, text.data(), static_cast<std::uint32_t>(text.size())));
    TSNode rootNode = ts_tree_root_node(tree.get());

    if (std::optional<TSNode> errorNode = findFirstErrorNode(rootNode)) {
        TSPoint errorPoint = ts_node_start_point(*errorNode);
        std::string detailText = getSyntaxErrorDetail(*errorNode, text);
        int line = static_cast<int>(errorPoint.row) + 1;
        std::string message = sourceName + ":" + std::to_string(line) + ":" + std::to_string(getErrorColumn(text, *errorNode)) +
                              ": syntax error, " + detailText;
        return {std::nullopt, HclError{HclError::Kind::Syntax, std::move(message), line}};
    }

    HclDocument document;
    ModelBuilder builder(text);
    for (TSNode child : getChildren(rootNode)) {
        if (getNodeType(child) == "body") {
            builder.buildBody(child, document.root_, "");
        } else if (getNodeType(child) == "object") {
            int line = getNodeLine(child);
            return {std::nullopt, HclError{HclError::Kind::UnsupportedExpression,
                                           sourceName + ":" + std::to_string(line) + ": top-level object not supported",
                                           line}};
        }
    }
    if (builder.getLabelError()) {
        const HclError& labelError = *builder.getLabelError();
        return {std::nullopt, HclError{labelError.kind, sourceName + ":" + std::to_string(labelError.line) +
                                                          ": unsupported block label",
                                       labelError.line}};
    }
    document.text_ = std::move(text);
    document.sourceName_ = std::move(sourceName);
    return {std::move(document), std::nullopt};
}

ParseResult HclDocument::loadFile(const std::string& path) {
    std::ifstream input(getPathFromUtf8(path), std::ios::binary);
    if (!input) {
        return {std::nullopt, HclError{HclError::Kind::Io, path + ": cannot open", 0}};
    }
    std::ostringstream content;
    content << input.rdbuf();
    return parse(content.str(), path);
}

std::optional<HclError> HclDocument::saveFile(const std::string& path) const {
    static std::atomic<unsigned> tmpCounter{0};
#ifdef _WIN32
    unsigned long processId = GetCurrentProcessId();
#else
    unsigned long processId = static_cast<unsigned long>(::getpid());
#endif
    std::string tmpName = path + ".tmp." + std::to_string(processId) + "." + std::to_string(tmpCounter++);
    std::filesystem::path targetPath = getPathFromUtf8(path);
    std::filesystem::path tmpPath = getPathFromUtf8(tmpName);
    auto makeIoError = [&](const std::string& what) {
        std::error_code removeError;
        std::filesystem::remove(tmpPath, removeError);
        return HclError{HclError::Kind::Io, path + ": " + what, 0};
    };
#ifdef _WIN32
    if (!writeFileDurably(tmpPath, text_)) {
        return makeIoError("cannot write " + tmpName);
    }
    // MoveFileExW replaces an existing target, std::rename would fail on it.
    if (!MoveFileExW(tmpPath.c_str(), targetPath.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        return makeIoError("cannot replace with " + tmpName);
    }
#else
    struct stat targetStatus;
    std::optional<mode_t> modeBits;
    if (::stat(targetPath.c_str(), &targetStatus) == 0) {
        modeBits = targetStatus.st_mode & 07777;
    }
    if (!writeFileDurably(tmpPath, text_, modeBits)) {
        return makeIoError("cannot write " + tmpName);
    }
    std::error_code renameError;
    std::filesystem::rename(tmpPath, targetPath, renameError);
    if (renameError) {
        return makeIoError("cannot replace with " + tmpName + ": " + renameError.message());
    }
    std::filesystem::path directoryPath = targetPath.has_parent_path() ? targetPath.parent_path() : std::filesystem::path(".");
    if (!syncDirectory(directoryPath)) {
        return HclError{HclError::Kind::Io, path + ": file replaced, but syncing its directory failed", 0, true};
    }
#endif
    return std::nullopt;
}

const Body* HclDocument::findBody(const BlockPath& path) const {
    const Body* body = &root_;
    for (const BlockKey& key : path) {
        const Block* block = body->findBlock(key.type, key.labels);
        if (!block) {
            return nullptr;
        }
        body = &block->body;
    }
    return body;
}

namespace {

HclError makeNotFoundError(const std::string& what) { return HclError{HclError::Kind::NotFound, what + " not found", 0}; }

HclError makeInvalidError(const std::string& what) { return HclError{HclError::Kind::InvalidValue, what, 0}; }

// The line ending of the first line in the text, `\n` if it has none.
std::string getLineEnding(std::string_view text) {
    std::size_t newlinePos = text.find('\n');
    return (newlinePos != std::string_view::npos && newlinePos > 0 && text[newlinePos - 1] == '\r') ? "\r\n" : "\n";
}

// The text with `lines` appended at the end of a body, each line indented like the body.
std::string insertLines(const std::string& text, const Block* block, const Body& body,
                        const std::vector<std::string>& lines) {
    std::string lineEnding = getLineEnding(text);
    std::string insertedText;
    for (const std::string& line : lines) {
        insertedText += body.indentation + line + lineEnding;
    }
    std::string editedText = text;
    if (!block) {
        if (!editedText.empty() && editedText.back() != '\n') {
            editedText += lineEnding;
        }
        return editedText + insertedText;
    }
    std::size_t closeByte = block->bodyEndByte;
    std::size_t closeLineStart = getLineStart(text, closeByte);
    if (isBlank(text, closeLineStart, closeByte)) {
        return editedText.insert(closeLineStart, insertedText);
    }
    // The closing brace shares its line, so it moves to a line of its own.
    std::size_t blankStart = closeByte;
    while (blankStart > 0 && (text[blankStart - 1] == ' ' || text[blankStart - 1] == '\t')) {
        --blankStart;
    }
    bool isSingleLine = text.find('\n', block->bodyStartByte) >= closeByte;
    if (!isSingleLine) {
        return editedText.replace(blankStart, closeByte - blankStart, lineEnding + insertedText + block->indentation);
    }
    // A one-line block keeps its content, now on its own line.
    std::string_view innerText = std::string_view(text).substr(block->bodyStartByte, closeByte - block->bodyStartByte);
    std::size_t innerStart = innerText.find_first_not_of(" \t");
    std::string innerLine;
    if (innerStart != std::string_view::npos) {
        std::size_t innerEnd = innerText.find_last_not_of(" \t");
        innerLine = body.indentation + std::string(innerText.substr(innerStart, innerEnd + 1 - innerStart)) + lineEnding;
    }
    return editedText.replace(block->bodyStartByte, closeByte - block->bodyStartByte,
                              lineEnding + innerLine + insertedText + block->indentation);
}

// The text without the range; whole lines go when nothing else is on them, a trailing line comment too.
std::string removeLines(const std::string& text, SourceRange range) {
    std::size_t lineStart = getLineStart(text, range.startByte);
    std::size_t restByte = range.endByte;
    while (restByte < text.size() && (text[restByte] == ' ' || text[restByte] == '\t')) {
        ++restByte;
    }
    if (text[restByte] == '#' || text.compare(restByte, 2, "//") == 0) {
        restByte = std::min(text.find('\n', restByte), text.size());
        if (restByte > 0 && restByte <= text.size() && text[restByte - 1] == '\r') {
            --restByte;
        }
    }
    std::size_t lineEndSize = text.compare(restByte, 2, "\r\n") == 0 ? 2 : 1;
    bool isLineEnd = restByte >= text.size() || text[restByte] == '\n' || lineEndSize == 2;
    std::string editedText = text;
    if (isLineEnd && isBlank(text, lineStart, range.startByte)) {
        return editedText.erase(lineStart, std::min(restByte + lineEndSize, text.size()) - lineStart);
    }
    return editedText.erase(range.startByte, restByte - range.startByte);
}

} // namespace

std::optional<HclError> HclDocument::setAttribute(const BlockPath& path, std::string_view name, const Value& value) {
    if (!isIdentifier(name)) {
        return makeInvalidError("invalid attribute name \"" + std::string(name) + "\"");
    }
    std::optional<std::string> valueText = formatValue(value);
    if (!valueText) {
        return makeInvalidError("value of \"" + std::string(name) + "\" cannot be written");
    }
    const Body* body = findBody(path);
    if (!body) {
        return makeNotFoundError("block");
    }
    if (const Attribute* attribute = body->findAttribute(name)) {
        std::string editedText = text_;
        editedText.replace(attribute->valueRange.startByte,
                           attribute->valueRange.endByte - attribute->valueRange.startByte, *valueText);
        return applyText(std::move(editedText));
    }
    const Block* block = findBlock(path);
    return applyText(insertLines(text_, block, *body, {std::string(name) + " = " + *valueText}));
}

std::optional<HclError> HclDocument::removeAttribute(const BlockPath& path, std::string_view name) {
    const Body* body = findBody(path);
    const Attribute* attribute = body ? body->findAttribute(name) : nullptr;
    if (!attribute) {
        return makeNotFoundError("attribute \"" + std::string(name) + "\"");
    }
    return applyText(removeLines(text_, attribute->range));
}

std::optional<HclError> HclDocument::addBlock(const BlockPath& parentPath, std::string_view type,
                                              const std::vector<std::string>& labels) {
    if (!isIdentifier(type)) {
        return makeInvalidError("invalid block type \"" + std::string(type) + "\"");
    }
    const Body* body = findBody(parentPath);
    if (!body) {
        return makeNotFoundError("block");
    }
    std::string headerText(type);
    for (const std::string& label : labels) {
        headerText += " " + quoteString(label);
    }
    return applyText(insertLines(text_, findBlock(parentPath), *body, {headerText + " {", "}"}));
}

std::optional<HclError> HclDocument::addBlockBefore(const BlockPath& siblingPath, std::string_view type,
                                                    const std::vector<std::string>& labels) {
    if (!isIdentifier(type)) {
        return makeInvalidError("invalid block type \"" + std::string(type) + "\"");
    }
    const Block* sibling = findBlock(siblingPath);
    if (!sibling) {
        return makeNotFoundError("block");
    }
    const BlockPath parentPath(siblingPath.begin(), siblingPath.end() - 1);
    const Block* parent = findBlock(parentPath);
    if (parent && text_.find('\n', parent->bodyStartByte) >= sibling->range.startByte) {
        // The sibling shares a line with its parent's header, so the parent goes multi-line first.
        if (auto error = applyText(insertLines(text_, parent, *findBody(parentPath), {}))) {
            return error;
        }
        sibling = findBlock(siblingPath);
    }
    std::size_t insertByte = getLineStart(text_, sibling->range.startByte);
    while (insertByte > 0) {
        std::size_t previousLineStart = getLineStart(text_, insertByte - 1);
        std::string_view previousLine = std::string_view(text_).substr(previousLineStart, insertByte - previousLineStart);
        std::size_t contentStart = previousLine.find_first_not_of(" \t");
        if (contentStart == std::string_view::npos ||
            !(previousLine.substr(contentStart).starts_with("#") || previousLine.substr(contentStart).starts_with("//"))) {
            break;
        }
        insertByte = previousLineStart;
    }
    std::string headerText(type);
    for (const std::string& label : labels) {
        headerText += " " + quoteString(label);
    }
    const std::string lineEnding = getLineEnding(text_);
    std::string editedText = text_;
    editedText.insert(insertByte, sibling->indentation + headerText + " {" + lineEnding + sibling->indentation + "}" + lineEnding);
    return applyText(std::move(editedText));
}

std::optional<HclError> HclDocument::removeBlock(const BlockPath& path) {
    const Block* block = path.empty() ? nullptr : findBlock(path);
    if (!block) {
        return makeNotFoundError("block");
    }
    return applyText(removeLines(text_, block->range));
}

const Block* HclDocument::findBlock(const BlockPath& path) const {
    if (path.empty()) {
        return nullptr;
    }
    const Body* parentBody = findBody(BlockPath(path.begin(), path.end() - 1));
    return parentBody ? parentBody->findBlock(path.back().type, path.back().labels) : nullptr;
}

std::optional<HclError> HclDocument::applyText(std::string editedText) {
    ParseResult result = parse(std::move(editedText), sourceName_);
    if (!result.isOk()) {
        return result.error;
    }
    *this = std::move(*result.document);
    return std::nullopt;
}

} // namespace hcl
