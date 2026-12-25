#include "RoomTools.h"

namespace deejai::mcp
{
// Only the boundary, for the acceptance tests in tests/RoomToolsTests.cpp. The tools come next.
struct RoomTools::Impl
{
    Services services;
};

RoomTools::RoomTools(Services services) : impl_(std::make_unique<Impl>(Impl{services}))
{
}
RoomTools::~RoomTools() = default;

std::vector<Tool> RoomTools::tools()
{
    return {};
}
void RoomTools::begin(const Id &)
{
}
std::optional<CommandError> RoomTools::end(DraftSession::Outcome)
{
    return {};
}
} // namespace deejai::mcp
