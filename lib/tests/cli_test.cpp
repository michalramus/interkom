// cli.hpp helpers: port parsing and leading-flag extraction.

#include "check.hpp"
#include "cli.hpp"

#include <iostream>
#include <string_view>

namespace {

void parsePort() {
    CHECK(parse_port("1") == 1);
    CHECK(parse_port("5004") == 5004);
    CHECK(parse_port("65535") == 65535);
    CHECK(!parse_port("0"));
    CHECK(!parse_port("65536"));
    CHECK(!parse_port("99999999999"));
    CHECK(!parse_port(""));
    CHECK(!parse_port("abc"));
    CHECK(!parse_port("80x"));
    CHECK(!parse_port("-1"));
    CHECK(!parse_port(" 80"));
}

void takesLeadingFlag() {
    char program[] = "prog", flag[] = "--config", file[] = "a.hcl", rest[] = "x";
    char* withFile[] = {program, flag, file, rest};
    int argc = 4;
    char** argv = withFile;
    const auto taken = takeLeadingFlag(argc, argv, "--config");
    CHECK(taken && taken->value == "a.hcl" && !taken->error);
    CHECK(argc == 2 && argv[0] == std::string_view{"prog"} && argv[1] == std::string_view{"x"});

    char* withoutFile[] = {program, flag};
    argc = 2;
    argv = withoutFile;
    const auto missing = takeLeadingFlag(argc, argv, "--config");
    CHECK(missing && missing->error == "--config needs a file" && argc == 2);

    char* otherFlag[] = {program, rest};
    argc = 2;
    argv = otherFlag;
    CHECK(!takeLeadingFlag(argc, argv, "--config") && argc == 2);
}

} // namespace

int main() {
    parsePort();
    takesLeadingFlag();
    std::cout << "cli: all passed\n";
    return 0;
}
