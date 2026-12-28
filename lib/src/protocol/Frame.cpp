#include "protocol/Frame.hpp"

namespace protocol {

const std::string* Frame::getArg(std::string_view) const { return nullptr; }
const CommandInfo* findCommand(std::uint32_t, std::uint32_t) { return nullptr; }
std::string escapeValue(std::string_view) { return {}; }
std::optional<std::string> unescapeValue(std::string_view) { return std::nullopt; }
bool isValidKey(std::string_view) { return false; }
std::string encode(const Frame&) { return {}; }
DecodeResult decode(std::string_view) { return {}; }
Frame makeResponse(const Frame&, std::uint32_t) { return {}; }
Frame makeErrorResponse(std::uint32_t, std::uint32_t, std::string_view) { return {}; }
std::vector<LineSplitter::Line> LineSplitter::feed(std::string_view) { return {}; }

} // namespace protocol
