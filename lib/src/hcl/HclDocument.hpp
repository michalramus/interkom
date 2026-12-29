#pragma once

#include "hcl/HclValue.hpp"

#include <cstddef>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

namespace hcl {

// A filesystem path from UTF-8 text on every platform.
std::filesystem::path getPathFromUtf8(const std::string& text);

struct HclError {
    enum class Kind { Syntax, UnsupportedExpression, NotFound, Io, InvalidValue };
    Kind kind = Kind::Syntax;
    std::string message;
    int line = 0; // 1-based, 0 if not tied to a line
    bool isFileReplaced = false; // a save failed after the target was already replaced
};

// Byte offsets into the document text, end exclusive.
struct SourceRange {
    std::size_t startByte = 0;
    std::size_t endByte = 0;
};

// A typed attribute value, or why it could not be read.
struct ValueResult {
    std::optional<Value> value;
    std::optional<HclError> error;

    bool isOk() const { return value.has_value(); }
};

struct Attribute {
    std::string name;
    int line = 0;
    ValueResult value;
    SourceRange range;      // name to end of value
    SourceRange valueRange; // the value expression
};

struct Block;
struct BodyItem;

// The attributes and blocks of a file or of a block, in source order.
struct Body {
    std::vector<BodyItem> items;
    std::string indentation; // used for appended lines

    std::vector<const Attribute*> getAttributes() const;
    std::vector<const Block*> getBlocks() const;
    // The first attribute with this name, or null.
    const Attribute* findAttribute(std::string_view name) const;
    // The first block with this type and exactly these labels, or null.
    const Block* findBlock(std::string_view type, const std::vector<std::string>& labels = {}) const;
};

struct Block {
    std::string type;
    std::vector<std::string> labels;
    int line = 0;
    Body body;
    SourceRange range;             // type to closing brace
    std::size_t bodyStartByte = 0; // just after the opening brace
    std::size_t bodyEndByte = 0;   // where the closing brace starts
    std::string indentation;       // of the block's own line
};

struct BodyItem {
    std::variant<Attribute, Block> node;

    bool isBlock() const { return std::holds_alternative<Block>(node); }
    const Block& getBlock() const { return std::get<Block>(node); }
    const Attribute& getAttribute() const { return std::get<Attribute>(node); }
};

// One step of a path to a block body.
struct BlockKey {
    std::string type;
    std::vector<std::string> labels;
};
// Blocks from the root; empty is the root body.
using BlockPath = std::vector<BlockKey>;

struct ParseResult;

// An HCL file kept as text plus a parsed model; edits change the text and re-parse.
// References into getRoot() are invalidated by every edit.
// Not thread-safe: one document per owner, and the caller serializes saves of the same path.
class HclDocument {
public:
    // Syntax errors read `<source>:<line>:<col>: message` for the first error in the file.
    static ParseResult parse(std::string text, std::string sourceName);
    static ParseResult loadFile(const std::string& path);

    // Writes a unique `<path>.tmp.*` file, flushes it, keeps the target's permissions and renames it over the target.
    // An error about the directory sync means the file was already replaced.
    std::optional<HclError> saveFile(const std::string& path) const;

    const Body& getRoot() const { return root_; }
    // The body at the path, or null if a block on it is missing.
    const Body* findBody(const BlockPath& path) const;
    const std::string& getSourceName() const { return sourceName_; }
    const std::string& toString() const { return text_; }

    // Replaces the value text of an existing attribute, else appends `name = value` at the end of the body.
    std::optional<HclError> setAttribute(const BlockPath& path, std::string_view name, const Value& value);
    // Removes the attribute's lines; a trailing line comment goes with it.
    std::optional<HclError> removeAttribute(const BlockPath& path, std::string_view name);
    // Appends an empty block at the end of the parent body.
    std::optional<HclError> addBlock(const BlockPath& parentPath, std::string_view type,
                                     const std::vector<std::string>& labels = {});
    // Inserts an empty block on its own lines above the sibling block and the comment lines right above it.
    std::optional<HclError> addBlockBefore(const BlockPath& siblingPath, std::string_view type,
                                           const std::vector<std::string>& labels = {});
    // Removes the block's own lines; comments above it stay.
    std::optional<HclError> removeBlock(const BlockPath& path);

private:
    HclDocument() = default;
    // The block at the end of the path, or null for the root or a missing block.
    const Block* findBlock(const BlockPath& path) const;
    // Swaps in the edited text if it still parses.
    std::optional<HclError> applyText(std::string editedText);

    std::string text_;
    std::string sourceName_;
    Body root_;
};

struct ParseResult {
    std::optional<HclDocument> document;
    std::optional<HclError> error;

    bool isOk() const { return document.has_value(); }
};

} // namespace hcl
