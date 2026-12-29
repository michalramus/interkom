#include "check.hpp"
#include "hcl/HclDocument.hpp"

#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <limits>
#include <sstream>
#include <string>

using namespace hcl;

namespace {

HclDocument parseOk(const std::string& text) {
    ParseResult result = HclDocument::parse(text, "test.hcl");
    if (!result.isOk()) {
        std::fprintf(stderr, "parse failed: %s\n", result.error->message.c_str());
    }
    CHECK(result.isOk());
    return std::move(*result.document);
}

const Value& getValue(const Body& body, std::string_view name) {
    const Attribute* attribute = body.findAttribute(name);
    CHECK(attribute != nullptr);
    CHECK(attribute->value.isOk());
    return *attribute->value.value;
}

const std::string kValuesText = R"(# hash comment
// slash comment
/* block
   comment */
name = "Anna \"A\"\n\t\\ é $${x}"
count = 42
negative = -7
hex = 0x1F
ratio = 0.25
big = 1.5e3
on = true
off = false
nothing = null
empty = ""
list = [1, "two", [3], {}] # trailing
object = { a = 1, "b c" = "x", nested = { d = [] } }
multi = [
  1, # one
  2,
]
)";

void parseAllValueTypes() {
    HclDocument document = parseOk(kValuesText);
    const Body& root = document.getRoot();
    CHECK(getValue(root, "name").getString() == "Anna \"A\"\n\t\\ \xc3\xa9 ${x}");
    CHECK(getValue(root, "count").getInt() == 42);
    CHECK(getValue(root, "negative").getInt() == -7);
    CHECK(getValue(root, "hex").getInt() == 31);
    CHECK(getValue(root, "ratio").getDouble() == 0.25);
    CHECK(getValue(root, "ratio").isDouble());
    CHECK(getValue(root, "big").getDouble() == 1500.0);
    CHECK(getValue(root, "count").getDouble() == 42.0);
    CHECK(getValue(root, "on").getBool() == true);
    CHECK(getValue(root, "off").getBool() == false);
    CHECK(getValue(root, "nothing").isNull());
    CHECK(getValue(root, "empty").getString().empty());
    CHECK(getValue(root, "list") == Value(List{1, "two", List{3}, Object{}}));
    CHECK(getValue(root, "object") ==
          Value(Object{{"a", 1}, {"b c", "x"}, {"nested", Object{{"d", List{}}}}}));
    CHECK(getValue(root, "object").findKey("b c")->getString() == "x");
    CHECK(getValue(root, "multi") == Value(List{1, 2}));
    CHECK(root.findAttribute("name")->line == 5);
    CHECK(root.findAttribute("multi")->line == 17);
    CHECK(root.getAttributes().size() == 13);
    CHECK(root.findAttribute("missing") == nullptr);
}

const std::string kBlocksText = R"(server {
  port = 5004

  group "stage" {
    member "a" "b" {
      volume = 80
    }
  }
  group "foh" {}
  limit = 3
}
client x {}
)";

void parseNestedBlocksWithLabels() {
    HclDocument document = parseOk(kBlocksText);
    const Body& root = document.getRoot();
    CHECK(root.getBlocks().size() == 2);
    const Block* server = root.findBlock("server");
    CHECK(server != nullptr);
    CHECK(server->line == 1);
    CHECK(server->labels.empty());
    // Items keep source order across attributes and blocks.
    const std::vector<BodyItem>& serverItems = server->body.items;
    CHECK(serverItems.size() == 4);
    CHECK(!serverItems[0].isBlock() && serverItems[0].getAttribute().name == "port");
    CHECK(serverItems[1].isBlock() && serverItems[1].getBlock().labels == std::vector<std::string>{"stage"});
    CHECK(serverItems[2].isBlock() && serverItems[2].getBlock().labels == std::vector<std::string>{"foh"});
    CHECK(!serverItems[3].isBlock() && serverItems[3].getAttribute().name == "limit");
    const Block* member = server->body.findBlock("group", {"stage"})->body.findBlock("member", {"a", "b"});
    CHECK(member != nullptr);
    CHECK(member->line == 5);
    CHECK(getValue(member->body, "volume").getInt() == 80);
    CHECK(server->body.findBlock("group", {"nope"}) == nullptr);
    CHECK(server->body.findBlock("group", {"foh"})->body.items.empty());
    CHECK(root.findBlock("client", {"x"}) != nullptr);
    const Body* memberBody = document.findBody({{"server", {}}, {"group", {"stage"}}, {"member", {"a", "b"}}});
    CHECK(memberBody == &member->body);
    CHECK(document.findBody({{"server", {}}, {"group", {"x"}}}) == nullptr);
    CHECK(document.findBody({}) == &root);
}

void parseHeredoc() {
    HclDocument document = parseOk("text = <<EOT\nhello\n  world\nEOT\nindented = <<-EOT\n    a\n      b\n    EOT\n");
    CHECK(getValue(document.getRoot(), "text").getString() == "hello\n  world\n");
    CHECK(getValue(document.getRoot(), "indented").getString() == "a\n  b\n");
}

void reportUnsupportedExpressions() {
    HclDocument document = parseOk("a = 1\nb = \"x${var.y}\"\nc = max(1, 2)\nd = 1 + 2\ne = var.x\nf = [1, foo(2)]\n");
    const Body& root = document.getRoot();
    CHECK(root.findAttribute("a")->value.isOk());
    const char* names[] = {"b", "c", "d", "e", "f"};
    int expectedLine = 2;
    for (const char* name : names) {
        const ValueResult& result = root.findAttribute(name)->value;
        CHECK(!result.isOk());
        CHECK(result.error->kind == HclError::Kind::UnsupportedExpression);
        CHECK(result.error->line == expectedLine);
        CHECK(result.error->message == "unsupported expression at line " + std::to_string(expectedLine));
        ++expectedLine;
    }
}

void reportSyntaxErrorLine() {
    ParseResult result = HclDocument::parse("a = 1\nblock {\n  b = 2\n  c = = 3\n}\n", "server.hcl");
    CHECK(!result.isOk());
    CHECK(result.error->kind == HclError::Kind::Syntax);
    CHECK(result.error->line == 4);
    CHECK(result.error->message == "server.hcl:4:7: syntax error, unexpected \"= 3\"");

    ParseResult unclosed = HclDocument::parse("a = 1\nblock {\n  b = 2\n", "x.hcl");
    CHECK(!unclosed.isOk());
    CHECK(unclosed.error->message == "x.hcl:4:1: syntax error, missing \"}\"");
    std::printf("syntax errors:\n%s\n%s\n", result.error->message.c_str(), unclosed.error->message.c_str());
}

void parseEmptyText() {
    HclDocument document = parseOk("");
    CHECK(document.getRoot().items.empty());
    HclDocument commentsOnly = parseOk("# only a comment\n");
    CHECK(commentsOnly.getRoot().items.empty());
}


const std::string kEditText = R"(# server config
audio {
  rate = 12000 # samples per second
  /* keep */
  depth = [2, 4]
}

group "stage" {
  # members
  member "a" {
    volume = 80
  }
}
)";

void setExistingAttributeKeepsComments() {
    HclDocument document = parseOk(kEditText);
    CHECK(!document.setAttribute({{"audio", {}}}, "rate", 48000));
    std::string expectedText = kEditText;
    expectedText.replace(expectedText.find("12000"), 5, "48000");
    CHECK(document.toString() == expectedText);
    CHECK(getValue(*document.findBody({{"audio", {}}}), "rate").getInt() == 48000);
}

void setMissingAttributeAppendsIndented() {
    HclDocument document = parseOk(kEditText);
    CHECK(!document.setAttribute({{"audio", {}}}, "name", "main \"mix\""));
    CHECK(!document.setAttribute({}, "version", 2));
    std::string expectedText = kEditText;
    expectedText.insert(expectedText.find("}\n\ngroup"), "  name = \"main \\\"mix\\\"\"\n");
    expectedText += "version = 2\n";
    CHECK(document.toString() == expectedText);
    CHECK(getValue(*document.findBody({{"audio", {}}}), "name").getString() == "main \"mix\"");
}

void setAttributeInNestedBlockByLabels() {
    HclDocument document = parseOk(kEditText);
    BlockPath memberPath = {{"group", {"stage"}}, {"member", {"a"}}};
    CHECK(!document.setAttribute(memberPath, "volume", 55));
    CHECK(!document.setAttribute(memberPath, "mute", true));
    CHECK(!document.setAttribute(memberPath, "tags", List{"x", 1.5, Object{{"k", nullptr}}}));
    std::string expectedText = kEditText;
    expectedText.replace(expectedText.find("80"), 2, "55\n    mute = true\n    tags = [\"x\", 1.5, { k = null }]");
    CHECK(document.toString() == expectedText);
    std::optional<HclError> missingError = document.setAttribute({{"group", {"nope"}}}, "a", 1);
    CHECK(missingError && missingError->kind == HclError::Kind::NotFound);
    CHECK(document.toString() == expectedText);
}

void addAndRemoveBlocks() {
    HclDocument document = parseOk(kEditText);
    CHECK(!document.addBlock({}, "group", {"foh"}));
    CHECK(!document.addBlock({{"group", {"foh"}}}, "member", {"b"}));
    CHECK(!document.setAttribute({{"group", {"foh"}}, {"member", {"b"}}}, "volume", 70));
    CHECK(document.toString() == kEditText + "group \"foh\" {\n  member \"b\" {\n    volume = 70\n  }\n}\n");
    CHECK(!document.removeBlock({{"group", {"stage"}}, {"member", {"a"}}}));
    CHECK(!document.removeBlock({{"group", {"foh"}}}));
    std::string expectedText = kEditText;
    expectedText.erase(expectedText.find("  member \"a\""), std::string("  member \"a\" {\n    volume = 80\n  }\n").size());
    CHECK(document.toString() == expectedText);
    std::optional<HclError> missingError = document.removeBlock({{"group", {"foh"}}});
    CHECK(missingError && missingError->kind == HclError::Kind::NotFound);
}

void addBlockBeforeSibling() {
    const std::string text = "client \"Anna\" {\n  id = \"x\"\n  key \"Stage\" {}\n  # Ben is direct\n  key \"Ben\" {}\n}\n";
    HclDocument document = parseOk(text);
    CHECK(!document.addBlockBefore({{"client", {"Anna"}}, {"key", {"Ben"}}}, "key", {"Cam"}));
    CHECK(document.toString() ==
          "client \"Anna\" {\n  id = \"x\"\n  key \"Stage\" {}\n  key \"Cam\" {\n  }\n  # Ben is direct\n  key \"Ben\" {}\n}\n");
    CHECK(!document.addBlockBefore({{"client", {"Anna"}}}, "group", {"FOH"}));
    CHECK(document.toString().starts_with("group \"FOH\" {\n}\nclient"));
    std::optional<HclError> missingError = document.addBlockBefore({{"client", {"Nope"}}}, "key", {"X"});
    CHECK(missingError && missingError->kind == HclError::Kind::NotFound);
}

void addBlockBeforeOneLineParent() {
    HclDocument document = parseOk("client \"Anna\" { key \"Ben\" {} }\n");
    CHECK(!document.addBlockBefore({{"client", {"Anna"}}, {"key", {"Ben"}}}, "key", {"Cam"}));
    CHECK(document.toString() == "client \"Anna\" {\n  key \"Cam\" {\n  }\n  key \"Ben\" {}\n}\n");
}

void addToInlineEmptyBlock() {
    HclDocument document = parseOk("a {\n  b {}\n}\n");
    CHECK(!document.setAttribute({{"a", {}}, {"b", {}}}, "x", 1));
    CHECK(document.toString() == "a {\n  b {\n    x = 1\n  }\n}\n");
    HclDocument noNewline = parseOk("a = 1");
    CHECK(!noNewline.setAttribute({}, "b", 2));
    CHECK(noNewline.toString() == "a = 1\nb = 2\n");
}

void removeAttributes() {
    HclDocument document = parseOk(kEditText);
    CHECK(!document.removeAttribute({{"audio", {}}}, "rate"));
    CHECK(!document.removeAttribute({{"audio", {}}}, "depth"));
    CHECK(document.toString() == "# server config\naudio {\n  /* keep */\n}\n" + kEditText.substr(kEditText.find("\ngroup")));
    std::optional<HclError> missingError = document.removeAttribute({{"audio", {}}}, "rate");
    CHECK(missingError && missingError->kind == HclError::Kind::NotFound);
}

void editsInSequenceRoundTrip() {
    HclDocument document = parseOk(kEditText);
    std::printf("before:\n%s", document.toString().c_str());
    CHECK(!document.setAttribute({{"audio", {}}}, "depth", List{1, 2, 3}));
    CHECK(!document.addBlock({}, "client", {"c1"}));
    CHECK(!document.setAttribute({{"client", {"c1"}}}, "name", "Ben"));
    CHECK(!document.setAttribute({{"client", {"c1"}}}, "name", "Cleo"));
    CHECK(!document.removeAttribute({{"audio", {}}}, "rate"));
    CHECK(!document.setAttribute({{"group", {"stage"}}, {"member", {"a"}}}, "volume", -3));
    std::printf("after:\n%s", document.toString().c_str());
    const std::string expectedText = R"(# server config
audio {
  /* keep */
  depth = [1, 2, 3]
}

group "stage" {
  # members
  member "a" {
    volume = -3
  }
}
client "c1" {
  name = "Cleo"
}
)";
    CHECK(document.toString() == expectedText);
    HclDocument reparsed = parseOk(document.toString());
    CHECK(reparsed.toString() == expectedText);
    CHECK(getValue(*reparsed.findBody({{"audio", {}}}), "depth") == Value(List{1, 2, 3}));
    CHECK(getValue(*reparsed.findBody({{"client", {"c1"}}}), "name").getString() == "Cleo");
    CHECK(getValue(*reparsed.findBody({{"group", {"stage"}}, {"member", {"a"}}}), "volume").getInt() == -3);
}

void formatValuesRoundTrip() {
    Value values[] = {Value(0.1), Value(-2.5), Value(1e20), Value(3.0), Value("a${b}%{c}\x01\r"), Value(Object{{"has space", 1}, {"ok_key", List{}}})};
    for (const Value& value : values) {
        HclDocument document = parseOk("");
        CHECK(!document.setAttribute({}, "v", value));
        CHECK(getValue(parseOk(document.toString()).getRoot(), "v") == value);
    }
    HclDocument document = parseOk("");
    std::optional<HclError> nanError = document.setAttribute({}, "v", Value(std::numeric_limits<double>::infinity()));
    CHECK(nanError && nanError->kind == HclError::Kind::InvalidValue);
    std::optional<HclError> nameError = document.setAttribute({}, "bad name", 1);
    CHECK(nameError && nameError->kind == HclError::Kind::InvalidValue);
}


std::string readFile(const std::filesystem::path& path) {
    std::ifstream input(path, std::ios::binary);
    std::ostringstream content;
    content << input.rdbuf();
    return content.str();
}

void saveFileAtomically() {
    std::filesystem::path testDir = std::filesystem::temp_directory_path() / "interkom_hcl_test";
    std::filesystem::remove_all(testDir);
    std::filesystem::create_directories(testDir);
    std::string filePath = (testDir / "db.hcl").string();

    HclDocument document = parseOk(kEditText);
    CHECK(!document.saveFile(filePath));
    CHECK(readFile(filePath) == kEditText);

    // An existing file is replaced.
    CHECK(!document.setAttribute({{"audio", {}}}, "rate", 8000));
    CHECK(!document.saveFile(filePath));
    CHECK(readFile(filePath) == document.toString());
    CHECK(!std::filesystem::exists(filePath + ".tmp"));
    CHECK(std::distance(std::filesystem::directory_iterator(testDir), std::filesystem::directory_iterator()) == 1);

    ParseResult loaded = HclDocument::loadFile(filePath);
    CHECK(loaded.isOk());
    CHECK(loaded.document->toString() == document.toString());
    CHECK(loaded.document->getSourceName() == filePath);

    ParseResult missing = HclDocument::loadFile((testDir / "missing.hcl").string());
    CHECK(!missing.isOk() && missing.error->kind == HclError::Kind::Io);
    std::optional<HclError> badDirError = document.saveFile((testDir / "no-dir" / "x.hcl").string());
    CHECK(badDirError && badDirError->kind == HclError::Kind::Io);
    std::filesystem::remove_all(testDir);
}

void roundTripTemplateEscapes() {
    const char* texts[] = {"$${", "a$${b", "%%{", "${x}", "%{x}", "$$", "$", "$$${", "%${", "a$", "{$"};
    for (const char* text : texts) {
        HclDocument document = parseOk("");
        CHECK(!document.setAttribute({}, "v", Value(text)));
        ParseResult reparsed = HclDocument::parse(document.toString(), "t.hcl");
        if (!reparsed.isOk()) {
            std::fprintf(stderr, "text %s gives %s\n", text, document.toString().c_str());
        }
        CHECK(reparsed.isOk());
        const ValueResult& result = reparsed.document->getRoot().findAttribute("v")->value;
        if (!result.isOk() || *result.value != Value(text)) {
            std::fprintf(stderr, "text %s gives %s\n", text, document.toString().c_str());
        }
        CHECK(result.isOk() && *result.value == Value(text));
    }
}

void roundTripExtremeNumbers() {
    HclDocument document = parseOk("");
    CHECK(!document.setAttribute({}, "low", Value(std::numeric_limits<std::int64_t>::min())));
    CHECK(!document.setAttribute({}, "high", Value(std::numeric_limits<std::int64_t>::max())));
    HclDocument reparsed = parseOk(document.toString());
    CHECK(getValue(reparsed.getRoot(), "low").getInt() == std::numeric_limits<std::int64_t>::min());
    CHECK(getValue(reparsed.getRoot(), "high").getInt() == std::numeric_limits<std::int64_t>::max());
    HclDocument huge = parseOk("a = 9223372036854775808\nb = -9223372036854775809\nc = 123456789012345678901234567890\n");
    CHECK(getValue(huge.getRoot(), "a").isDouble());
    CHECK(getValue(huge.getRoot(), "a").getDouble() == 9223372036854775808.0);
    CHECK(getValue(huge.getRoot(), "b").isDouble());
    CHECK(getValue(huge.getRoot(), "b").getDouble() == -9223372036854775809.0);
    CHECK(getValue(huge.getRoot(), "c").isDouble());
}

void quoteKeywordObjectKeys() {
    const char* keys[] = {"for", "if", "in", "true", "false", "null", "1a", "a b", ""};
    for (const char* key : keys) {
        Value value(Object{{key, 1}, {"ok", 2}});
        HclDocument document = parseOk("");
        CHECK(!document.setAttribute({}, "v", value));
        ParseResult reparsed = HclDocument::parse(document.toString(), "t.hcl");
        CHECK(reparsed.isOk());
        CHECK(getValue(reparsed.document->getRoot(), "v") == value);
    }
    HclDocument document = parseOk("a = { \"for\" = 1 }\n");
    CHECK(getValue(document.getRoot(), "a") == Value(Object{{"for", 1}}));
}

void rejectInterpolatedLabels() {
    ParseResult result = HclDocument::parse("a \"x${y}\" {}\n", "t.hcl");
    CHECK(!result.isOk());
    CHECK(result.error->kind == HclError::Kind::UnsupportedExpression);
    CHECK(result.error->line == 1);
    ParseResult plain = HclDocument::parse("a \"x$${y}\" {}\n", "t.hcl");
    CHECK(plain.isOk());
    CHECK(plain.document->getRoot().findBlock("a", {"x${y}"}) != nullptr);
}

void countSyntaxErrorColumnInCharacters() {
    ParseResult result = HclDocument::parse("\xc3\xa9\xc3\xa9 a = 1 !\n", "t.hcl");
    CHECK(!result.isOk());
    CHECK(result.error->message.rfind("t.hcl:1:4: ", 0) == 0);
}

void expandSingleLineBlockOnInsert() {
    HclDocument document = parseOk("a {\n  b { x = 1 }\n  c {}\n}\n");
    CHECK(!document.setAttribute({{"a", {}}, {"b", {}}}, "y", 2));
    CHECK(!document.setAttribute({{"a", {}}, {"c", {}}}, "z", 3));
    CHECK(document.toString() == "a {\n  b {\n    x = 1\n    y = 2\n  }\n  c {\n    z = 3\n  }\n}\n");
    HclDocument topLevel = parseOk("a { x = 1 } # note\n");
    CHECK(!topLevel.addBlock({{"a", {}}}, "b"));
    CHECK(topLevel.toString() == "a {\n  x = 1\n  b {\n  }\n} # note\n");
}

void keepCrlfLineEndings() {
    HclDocument document = parseOk("a {\r\n  x = 1\r\n  y = 2 # c\r\n}\r\nb {}\r\n");
    CHECK(!document.setAttribute({{"a", {}}}, "z", 3));
    CHECK(!document.addBlock({}, "c"));
    CHECK(document.toString() == "a {\r\n  x = 1\r\n  y = 2 # c\r\n  z = 3\r\n}\r\nb {}\r\nc {\r\n}\r\n");
    CHECK(!document.removeAttribute({{"a", {}}}, "x"));
    CHECK(!document.removeAttribute({{"a", {}}}, "y"));
    CHECK(!document.removeBlock({{"b", {}}}));
    CHECK(document.toString() == "a {\r\n  z = 3\r\n}\r\nc {\r\n}\r\n");
    HclDocument inlineBlock = parseOk("a { x = 1 }\r\n");
    CHECK(!inlineBlock.setAttribute({{"a", {}}}, "y", 2));
    CHECK(inlineBlock.toString() == "a {\r\n  x = 1\r\n  y = 2\r\n}\r\n");
}

#ifndef _WIN32
void keepFilePermissionsOnSave() {
    std::filesystem::path testDir = std::filesystem::temp_directory_path() / "interkom_hcl_perm_test";
    std::filesystem::remove_all(testDir);
    std::filesystem::create_directories(testDir);
    std::filesystem::path filePath = testDir / "db.hcl";
    HclDocument document = parseOk("a = 1\n");
    CHECK(!document.saveFile(filePath.string()));
    std::filesystem::permissions(filePath, std::filesystem::perms::owner_read | std::filesystem::perms::owner_write);
    CHECK(!document.setAttribute({}, "b", 2));
    CHECK(!document.saveFile(filePath.string()));
    CHECK(std::filesystem::status(filePath).permissions() ==
          (std::filesystem::perms::owner_read | std::filesystem::perms::owner_write));
    CHECK(readFile(filePath) == "a = 1\nb = 2\n");
    CHECK(std::distance(std::filesystem::directory_iterator(testDir), std::filesystem::directory_iterator()) == 1);
    std::filesystem::remove_all(testDir);
}
#endif

} // namespace

int main() {
    parseAllValueTypes();
    parseNestedBlocksWithLabels();
    parseHeredoc();
    reportUnsupportedExpressions();
    reportSyntaxErrorLine();
    parseEmptyText();
    setExistingAttributeKeepsComments();
    setMissingAttributeAppendsIndented();
    setAttributeInNestedBlockByLabels();
    addAndRemoveBlocks();
    addToInlineEmptyBlock();
    removeAttributes();
    editsInSequenceRoundTrip();
    formatValuesRoundTrip();
    saveFileAtomically();
    roundTripTemplateEscapes();
    roundTripExtremeNumbers();
    quoteKeywordObjectKeys();
    rejectInterpolatedLabels();
    countSyntaxErrorColumnInCharacters();
    expandSingleLineBlockOnInsert();
    keepCrlfLineEndings();
    addBlockBeforeSibling();
    addBlockBeforeOneLineParent();
#ifndef _WIN32
    keepFilePermissionsOnSave();
#endif
    std::printf("hcl tests passed\n");
    return 0;
}
