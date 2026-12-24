#pragma once
#include <string_view>

namespace deejai::internal
{
// Returns true if text is valid UTF-8 and contains no NUL bytes (empty is valid).
bool isValidUtf8Text(std::string_view text);
} // namespace deejai::internal
