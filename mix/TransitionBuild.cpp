#include "TransitionBuild.h"

namespace deejai::mix
{
// Not written yet: the acceptance tests come first.
std::variant<BuiltTransition, std::string> buildTransition(const SongToMix &, const SongToMix &, double,
                                                           const std::optional<TransitionWish> &)
{
    return std::string("Ainda não monta nenhuma passagem.");
}
} // namespace deejai::mix
