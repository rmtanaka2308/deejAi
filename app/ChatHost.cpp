#include "ChatHost.h"

#include <utility>

namespace deejai
{
// Nothing here works yet: only what the acceptance tests need to compile (#77).
ChatHost::ChatHost(BridgeServices &services, Options options) : services_(services), options_(std::move(options))
{
}
ChatHost::~ChatHost() = default;

void ChatHost::open(const Project &)
{
}
void ChatHost::close()
{
}
void ChatHost::tick()
{
}
} // namespace deejai
