#include "TransitionChoices.h"

namespace deejai::mix
{
// Not written yet: it says that nothing fits.
TransitionChoices transitionChoices(const media::AudioAnalysis &, const media::AudioAnalysis &, double)
{
    return {.types = {{TransitionType::Crossfade, {}},
                      {TransitionType::BassSwap, {}},
                      {TransitionType::Fade, {}},
                      {TransitionType::Cut, {}}}};
}
} // namespace deejai::mix
