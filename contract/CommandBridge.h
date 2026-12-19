#pragma once
#include "CommandBus.h"
#include <string>
#include <string_view>

namespace deejai
{
// Both functions run on the message thread, with the caller's existing bus.
std::string handleRequest(CommandBus &bus, std::string_view request);
std::string encodeChange(const CommandBus &bus, const ChangeEvent &event);
} // namespace deejai
