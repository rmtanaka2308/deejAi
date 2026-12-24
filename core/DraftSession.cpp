#include "DraftSession.h"

#include "CommandBus.h"

#include <utility>

namespace deejai
{
// Not ready: this is only what the pieces that exist do when put together, so that the acceptance tests show the rest.
DraftSession::DraftSession(CommandBus &bus, Assembly assemble) : bus_(&bus), assemble_(std::move(assemble))
{
}

std::optional<Id> DraftSession::open(std::string label)
{
    request_ = Request{generateId(), std::move(label), Draft::open(bus_->snapshot(), bus_->revision()).draft};
    return request_->id;
}

Draft *DraftSession::find(const Id &)
{
    return request_ ? request_->draft.get() : nullptr;
}

void DraftSession::apply(const Id &, Done done)
{
    if (!request_)
        return done({});
    auto result = bus_->executeGroup(request_->label, request_->draft->commands());
    done({result.ok ? Outcome::Applied : Outcome::Refused, {}, std::move(result.error)});
}

bool DraftSession::discard(const Id &)
{
    return std::exchange(request_, std::nullopt).has_value();
}

void DraftSession::update()
{
}

void DraftSession::projectReplaced(CommandBus &bus)
{
    bus_ = &bus;
}
} // namespace deejai
