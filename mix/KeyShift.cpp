#include "KeyShift.h"

namespace deejai::mix
{
std::optional<int> semitonesToMatch(media::MusicalKey moving, media::MusicalKey fixed)
{
    for (const int shift : {0, -1, 1, -2, 2})
    {
        const auto tonic = static_cast<media::PitchClass>((static_cast<int>(moving.tonic) + shift + 12) % 12);
        if (media::keysCompatible({tonic, moving.mode}, fixed))
            return shift;
    }
    return std::nullopt;
}
} // namespace deejai::mix
