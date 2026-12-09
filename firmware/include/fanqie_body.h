#pragma once

#include <string>
#include <string_view>

namespace fqapp {
bool decodeBody(std::string_view payload, bool compressed, std::string& html);
}
