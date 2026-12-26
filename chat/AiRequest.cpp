#include "AiRequest.h"

#include <utility>

// Only declarations, for the acceptance tests to compile. The behavior comes after they are approved.
namespace deejai::chat
{
struct AiRequest::Impl
{
    Services services;
    Callbacks callbacks;
};

AiRequest::AiRequest(Services services, Callbacks callbacks)
    : impl_(std::make_unique<Impl>(Impl{std::move(services), std::move(callbacks)}))
{
}
AiRequest::~AiRequest() = default;

std::optional<CommandError> AiRequest::start(std::string, std::string)
{
    return {};
}
std::optional<CommandError> AiRequest::accept()
{
    return {};
}
bool AiRequest::stop()
{
    return false;
}
void AiRequest::update()
{
}
bool AiRequest::agentSaid(const agent::Event &)
{
    return false;
}
AiRequest::Phase AiRequest::phase() const
{
    return Phase::Idle;
}
const Draft *AiRequest::draft() const
{
    return nullptr;
}
} // namespace deejai::chat
