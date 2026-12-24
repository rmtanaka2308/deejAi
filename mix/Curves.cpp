#include "Curves.h"

#include "Transition.h"

#include <algorithm>
#include <cmath>
#include <span>
#include <utility>

namespace deejai::mix
{
namespace
{
// From beat 0 to beat 1. The Sala looks for them in every song each time that the queue changes.
struct Shapes
{
    Curve rise = volumeRise(0, 1), fall = volumeFall(0, 1);
    Curve bassRise = bassCurve(rise), bassFall = bassCurve(fall);
};
const Shapes &shapes()
{
    static const Shapes all;
    return all;
}

// Where the curve has a rise or a fall of a transition, wherever the music took it to and at whatever level it was
// built. `shape` goes from beat 0 to beat 1.
Curve::const_iterator find(const Curve &curve, const Curve &shape)
{
    // The points were rounded to the grid of the project.
    constexpr double close = 1e-6;
    const bool rises = shape.front().value < shape.back().value;
    const double lowest = std::min(shape.front().value, shape.back().value);
    for (auto first = curve.begin(); curve.end() - first >= std::ssize(shape); ++first)
    {
        const auto &last = first[std::ssize(shape) - 1];
        const double start = first->beat, length = last.beat - start, level = rises ? last.value : first->value;
        if (std::ranges::equal(shape, std::span(first, shape.size()), [&](const auto &expected, const auto &point) {
                const double value = expected.value <= lowest ? lowest : std::max(lowest, expected.value + level);
                return std::abs(point.beat - start - expected.beat * length) < close &&
                       std::abs(point.value - value) < close;
            }))
            return first;
    }
    return curve.end();
}

Curve without(Curve curve, const Curve &shape)
{
    auto first = find(curve, shape);
    if (first == curve.end())
        return curve;
    auto last = first + std::ssize(shape) - 1;
    const bool rises = shape.front().value < shape.back().value;
    const auto whole = rises ? *last : *first;
    // A bass is held from the start of the clip, or until its end.
    if (rises && first != curve.begin() && std::prev(first)->value == first->value)
        --first;
    if (!rises && std::next(last) != curve.end() && std::next(last)->value == last->value)
        ++last;
    const auto after = curve.erase(first, std::next(last));
    // The end where the song is whole was on the curve of the person. It stays if the curve is another without it.
    if (std::abs(levelAt(curve, whole.beat) - whole.value) > 1e-6)
        curve.insert(after, whole);
    return curve;
}
} // namespace

double levelAt(const Curve &curve, double beat)
{
    if (curve.empty())
        return 0;
    const auto next = std::ranges::upper_bound(curve, beat, {}, &AutomationPoint::beat);
    if (next == curve.begin())
        return next->value;
    const auto &last = *std::prev(next);
    if (next == curve.end())
        return last.value;
    return std::lerp(last.value, next->value, (beat - last.beat) / (next->beat - last.beat));
}

Curve bassCurve(Curve shape)
{
    static const double held = findEffectParam(*findEffectType("eq3"), "lowGainDb")->minValue;
    for (auto &point : shape)
        point.value = std::max(held, point.value);
    return shape;
}

MixSong withoutEntryCurves(MixSong song)
{
    song.volume = without(std::move(song.volume), shapes().rise);
    song.bass = without(std::move(song.bass), shapes().bassRise);
    return song;
}

double entryEnd(const MixSong &song)
{
    const auto &volumeShape = shapes().rise, &bassShape = shapes().bassRise;
    const auto volume = find(song.volume, volumeShape), bass = find(song.bass, bassShape);
    const bool held = bass != song.bass.end();
    // In a bass swap the clip rises during half of the passage, and the other song plays for the whole of it.
    double end = song.clip.startBeat + song.clip.fadeInBeats * (held ? 2 : 1);
    if (volume != song.volume.end())
        end = std::max(end, volume[std::ssize(volumeShape) - 1].beat);
    if (held)
        end = std::max(end, bass[std::ssize(bassShape) - 1].beat);
    return end;
}

std::optional<double> fallStart(const MixSong &song)
{
    const auto fall = find(song.volume, shapes().fall);
    return fall == song.volume.end() ? std::nullopt : std::optional(fall->beat);
}

MixSong withoutExitCurves(MixSong song)
{
    song.volume = without(std::move(song.volume), shapes().fall);
    song.bass = without(std::move(song.bass), shapes().bassFall);
    return song;
}
} // namespace deejai::mix
