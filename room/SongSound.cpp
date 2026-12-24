#include "SongSound.h"
#include "ClipFades.h"
#include "Curves.h"

#include <algorithm>
#include <cmath>
#include <limits>

namespace deejai::room
{
namespace
{
// Going down a fade, each point has half the gain of the last one. The line in dB from one to the next stays within
// 0.5 dB of the fade, and ten of them reach -60 dB, where nothing is drawn any more.
constexpr int kFadePoints = 10;

// No gain at all is minus infinity, so that no volume brings it back.
double inDb(double gain)
{
    return gain > 0 ? 20 * std::log10(gain) : -std::numeric_limits<double>::infinity();
}

// Finer than anybody hears, and short to write.
SongSound::Point pointAt(std::int64_t sample, double db)
{
    return {sample, std::round(std::max(db, kMinVolumeDb) * 100) / 100};
}
} // namespace

SongSound soundOf(const PlacedSong &song, const Timeline &timeline)
{
    const auto &clip = song.clip;
    SongSound sound{clip.mediaId, song.start, clip.sourceOffsetSamples, clip.speed, {}, {}};
    const double samplesPerBeat = timeline.sampleRate * 60.0 / timeline.bpm;
    const auto sampleOf = [&](const AutomationPoint &point) { return std::llround(point.beat * samplesPerBeat); };
    const auto fades = effectiveFades(clip, timeline.sampleRate, timeline.bpm);

    // Without a fade the song goes at once from its volume to silence, where it ends.
    std::vector<std::int64_t> places{song.start, song.end - 1};
    for (int i = 0; i <= kFadePoints; ++i)
    {
        places.push_back(song.start + (fades.inSamples >> i));
        places.push_back(song.end - (fades.outSamples >> i));
    }
    for (const auto &point : song.volume)
        places.push_back(sampleOf(point));
    std::ranges::sort(places);
    const auto repeated = std::ranges::unique(places);
    places.erase(repeated.begin(), repeated.end());

    for (const auto place : places)
    {
        if (place < song.start || place >= song.end)
            continue;
        const auto curve = mix::levelAt(song.volume, double(place) / samplesPerBeat);
        double db = curve + song.volumeDb;
        // The lowest volume is silence, whatever the other one adds.
        if (std::min(curve, song.volumeDb) <= kMinVolumeDb)
            db = kMinVolumeDb;
        // The fades are straight lines in gain.
        if (const auto entered = place - song.start; entered < fades.inSamples)
            db += inDb(double(entered) / double(fades.inSamples));
        if (const auto left = song.end - place; left < fades.outSamples)
            db += inDb(double(left) / double(fades.outSamples));
        sound.volume.push_back(pointAt(place, db));
    }
    sound.volume.push_back(pointAt(song.end, kMinVolumeDb));

    if (song.bass)
    {
        const auto &eq = song.bass->eq;
        const auto param = [&](const char *name) {
            const auto found = eq.params.find(name);
            return found != eq.params.end() ? found->second
                                            : findEffectParam(*findEffectType(eq.type), name)->defaultValue;
        };
        auto &bass = sound.bass.emplace(SongSound::Bass{param("lowFreqHz"), {}});
        for (const auto &point : song.bass->points)
            bass.points.push_back(pointAt(sampleOf(point), param("lowGainDb") + point.value));
    }
    return sound;
}
} // namespace deejai::room
