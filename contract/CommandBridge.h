#pragma once
#include "CommandBus.h"
#include <string>
#include <string_view>

namespace deejai
{
// Both functions run on the message thread, with the caller's existing bus.
std::string handleRequest(CommandBus &bus, std::string_view request);
// A session may cache its immutable project ID to avoid copying every clip on each drag.
std::string encodeChange(const CommandBus &bus, const ChangeEvent &event, std::string_view projectId = {});
} // namespace deejai
