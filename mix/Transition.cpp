#include "Transition.h"

#include <stdexcept>

namespace deejai::mix
{
TransitionPlan planTransition(const media::AudioAnalysis &, const media::AudioAnalysis &, const TransitionOptions &)
{
    throw std::logic_error("planTransition is not written yet (F1-18)");
}
} // namespace deejai::mix
