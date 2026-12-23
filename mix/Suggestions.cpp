#include "Suggestions.h"

namespace deejai::mix
{
void Suggestions::turn(bool shouldBeOn)
{
    on = shouldBeOn;
}

// Not written yet: it suggests nothing.
std::optional<Suggestion> Suggestions::suggest(const Room &)
{
    return {};
}

std::optional<Suggestion> Suggestions::accept(std::string_view, const Room &)
{
    return {};
}

bool Suggestions::dismiss(std::string_view, const Room &)
{
    return false;
}
} // namespace deejai::mix
