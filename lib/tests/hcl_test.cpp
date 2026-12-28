#include "check.hpp"
#include "hcl/HclDocument.hpp"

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
    CHECK(result.error->message.rfind("server.hcl:4:", 0) == 0);

    ParseResult unclosed = HclDocument::parse("a = 1\nblock {\n  b = 2\n", "x.hcl");
    CHECK(!unclosed.isOk());
    CHECK(unclosed.error->message.rfind("x.hcl:", 0) == 0);
}

void parseEmptyText() {
    HclDocument document = parseOk("");
    CHECK(document.getRoot().items.empty());
    HclDocument commentsOnly = parseOk("# only a comment\n");
    CHECK(commentsOnly.getRoot().items.empty());
}

} // namespace

int main() {
    parseAllValueTypes();
    parseNestedBlocksWithLabels();
    parseHeredoc();
    reportUnsupportedExpressions();
    reportSyntaxErrorLine();
    parseEmptyText();
    std::printf("hcl tests passed\n");
    return 0;
}
