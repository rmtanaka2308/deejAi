#include "AnalysisCache.h"
#include "CacheText.h"
#include "LogMel.h"
#include "PlatformFile.h"
#include "Sha256.h"

#include <algorithm>
#include <cmath>
#include <functional>
#include <limits>
#include <string_view>
#include <system_error>
#include <vector>

namespace deejai::media::detail
{
namespace
{
// Raise this when a change in the rules for beats, tempo, grid, key, energy or loudness changes any result, or when a
// new version of a library does. The test "Changing a result requires a new cache version" fails until you do.
#define DEEJAI_ANALYSIS_RULES "3"

// Includes twelve floating-point weights per bar.
constexpr std::uint64_t maxFileBytes = 64U << 20;

template <class File, class Analysis, class Version> void describe(File &file, Analysis &analysis, Version &version)
{
    const auto number = [&](auto &value) { file.number(value); };
    const auto pair = [&](auto &first, auto &second) {
        file.text("[");
        file.number(first);
        file.text(", ");
        file.number(second);
        file.text("]");
    };
    const auto block = [&](auto &value) { pair(value.startSample, value.endSample); };
    auto &[sha256, sampleRate, durationSamples, beats, grid, keyEnergy, loudness, harmony] = analysis;

    file.text("{\n  \"formatVersion\": ");
    file.number(version.format);
    file.text(",\n  \"algorithm\": \"");
    file.text(version.algorithm);
    file.text("\",\n  \"audioSha256\": \"");
    file.text(sha256);
    file.text("\",\n  \"sampleRate\": ");
    file.number(sampleRate);
    file.text(",\n  \"durationSamples\": ");
    file.number(durationSamples);
    file.text(",\n  \"bpm\": ");
    file.number(beats.bpm);
    file.text(",\n  \"beats\": ");
    file.list(beats.beats, number);
    file.text(",\n  \"downbeats\": ");
    file.list(beats.downbeats, number);
    file.text(",\n  \"pattern\": ");
    file.enumerator(grid.confidence.pattern);
    file.text(",\n  \"steadyShare\": ");
    file.number(grid.confidence.steadyShare);
    file.text(",\n  \"beatsPerBar\": ");
    file.optional(grid.beatsPerBar, number);
    file.text(",\n  \"blocks8\": ");
    file.list(grid.blocks8, block);
    file.text(",\n  \"blocks16\": ");
    file.list(grid.blocks16, block);
    file.text(",\n  \"blocks32\": ");
    file.list(grid.blocks32, block);
    file.text(",\n  \"key\": ");
    file.optional(keyEnergy.key, [&](auto &key) {
        file.text("{\"tonic\": ");
        file.enumerator(key.tonic);
        file.text(", \"mode\": ");
        file.enumerator(key.mode);
        file.text("}");
    });
    file.text(",\n  \"sectionAgreement\": ");
    file.optional(keyEnergy.sectionAgreement, number);
    file.text(",\n  \"energy\": ");
    file.list(keyEnergy.energy, [&](auto &point) { pair(point.startSample, point.rmsDbfs); });
    file.text(",\n  \"integratedLufs\": ");
    file.optional(loudness.integratedLufs, number);
    file.text(",\n  \"peakDbfs\": ");
    file.number(loudness.peakDbfs);
    if (version.format == 2)
        return;
    file.text(",\n  \"harmony\": ");
    file.list(harmony, [&](auto &bar) {
        file.text("[");
        file.number(bar.startSample);
        for (auto &weight : bar.chroma)
        {
            file.text(", ");
            file.number(weight);
        }
        file.text(", ");
        file.optional(bar.chord, [&](auto &chord) {
            file.text("[");
            file.enumerator(chord.root);
            file.text(", ");
            file.enumerator(chord.mode);
            file.text("]");
        });
        file.text("]");
    });
}

// The last sample where the model can place a beat. Its frames are 20 ms apart and resampling can round the length
// up, so this may be a few samples past the end of the audio.
std::int64_t lastModelFrame(std::int64_t durationSamples, int sampleRate)
{
    const double resampled = static_cast<double>(durationSamples) * modelRate / sampleRate + 1;
    return std::llround(std::floor(resampled * framesPerSecond / modelRate) / framesPerSecond * sampleRate);
}

bool increasesWithin(const std::vector<std::int64_t> &samples, std::int64_t last)
{
    return samples.empty() || (samples.front() >= 0 && samples.back() <= last &&
                               std::ranges::adjacent_find(samples, std::greater_equal{}) == samples.end());
}

// The tempo comes from the intervals between most of the beats, so it lies about between the shortest and the longest.
bool tempoFitsBeats(const BeatAnalysis &analysis, int sampleRate)
{
    const auto &beats = analysis.beats;
    if (beats.size() < 2)
        return analysis.bpm == 0;
    auto shortest = std::numeric_limits<std::int64_t>::max();
    std::int64_t longest = 0;
    for (std::size_t i = 1; i < beats.size(); ++i)
    {
        shortest = std::min(shortest, beats[i] - beats[i - 1]);
        longest = std::max(longest, beats[i] - beats[i - 1]);
    }
    // Only about, because it can leave out the few beats that are off the others.
    const double interval = 60.0 * sampleRate / analysis.bpm;
    return interval >= 0.95 * static_cast<double>(shortest) && interval <= 1.05 * static_cast<double>(longest);
}

// One window every 500 ms from the start to the end of the audio.
bool energyCovers(const std::vector<EnergyPoint> &energy, std::int64_t durationSamples, int sampleRate)
{
    const auto windowStart = [&](std::size_t i) { return static_cast<std::int64_t>(i) * sampleRate / 2; };
    for (std::size_t i = 0; i < energy.size(); ++i)
        // The floor is -120 dBFS. The margin is for the rounding of the logarithm.
        if (energy[i].startSample != windowStart(i) || !std::isfinite(energy[i].rmsDbfs) ||
            energy[i].rmsDbfs < -120.001)
            return false;
    return !energy.empty() && energy.back().startSample < durationSamples &&
           windowStart(energy.size()) >= durationSamples;
}

// The checksum already catches a damaged file. This catches a whole one that no analysis could have written.
bool validHarmony(const AudioAnalysis &analysis)
{
    const auto &starts = analysis.beats.downbeats;
    std::size_t i = 0;
    for (const auto &bar : analysis.harmony)
    {
        if (i >= starts.size() || bar.startSample != starts[i++] || bar.startSample >= analysis.durationSamples)
            return false;
        double sum = 0;
        for (double weight : bar.chroma)
        {
            if (!(weight >= 0 && weight <= 1))
                return false;
            sum += weight;
        }
        if (sum != 0 && std::abs(sum - 1) > 1e-9)
            return false;
        if (const auto &chord = bar.chord; chord && (sum == 0 || chord->root < PitchClass::C ||
                                                    chord->root > PitchClass::B || chord->mode < Mode::Major ||
                                                    chord->mode > Mode::Minor))
            return false;
    }
    return i == starts.size() || starts[i] >= analysis.durationSamples;
}

bool isPossible(const AudioAnalysis &analysis, bool legacy)
{
    const auto &[sha256, sampleRate, durationSamples, beats, grid, keyEnergy, loudness, harmony] = analysis;
    if (!legacy && !validHarmony(analysis))
        return false;
    // A corrected hit can follow the last frame, and an unchanged frame can round past the end.
    const auto last = std::max(durationSamples - 1, lastModelFrame(durationSamples, sampleRate));
    if (!increasesWithin(beats.beats, last) || !increasesWithin(beats.downbeats, last) ||
        !tempoFitsBeats(beats, sampleRate) || !energyCovers(keyEnergy.energy, durationSamples, sampleRate))
        return false;
    // Without beats there is nothing to align the bar starts to.
    if (!beats.beats.empty() && !std::ranges::includes(beats.beats, beats.downbeats))
        return false;
    if (const auto &key = keyEnergy.key; key && (key->tonic < PitchClass::C || key->tonic > PitchClass::B ||
                                                 key->mode < Mode::Major || key->mode > Mode::Minor))
        return false;
    if (const auto &agreement = keyEnergy.sectionAgreement;
        agreement && !(keyEnergy.key && *agreement >= 0 && *agreement <= 1))
        return false;
    // The gate of the loudness and the floor of the peak, with a margin for rounding.
    if (const auto &lufs = loudness.integratedLufs; lufs && !(std::isfinite(*lufs) && *lufs >= -70.001))
        return false;
    if (!std::isfinite(loudness.peakDbfs) || loudness.peakDbfs < -120.001)
        return false;
    // Also refuses a grid made by older rules, even if someone forgot to raise the version.
    return grid == buildBeatGrid(beats, keyEnergy.energy, durationSamples, sampleRate);
}

std::filesystem::path entryPath(const std::filesystem::path &directory, const std::string &audioSha256)
{
    return directory / (audioSha256 + ".json");
}

std::optional<std::string> readEntry(const std::filesystem::path &path)
{
    return readSmallFile(path, maxFileBytes);
}

// The cache may fail in any way without losing an analysis.
template <class Action> bool succeeds(Action action) noexcept
{
    try
    {
        return action();
    }
    catch (...)
    {
        return false;
    }
}
} // namespace

CacheVersion currentCacheVersion()
{
    return {3, "beat model " DEEJAI_BEAT_MODEL_SHA256 ", rules " DEEJAI_ANALYSIS_RULES};
}

CacheVersion preHarmonyVersion()
{
    return {2, "beat model " DEEJAI_BEAT_MODEL_SHA256 ", rules 2"};
}

std::string encodeAnalysis(const AudioAnalysis &analysis, const CacheVersion &version)
{
    CacheTextWriter file;
    describe(file, analysis, version);
    Sha256 checksum;
    checksum.update(file.out.data(), file.out.size());
    file.text(",\n  \"checksum\": \"");
    file.text(checksum.hexDigest());
    file.text("\"\n}\n");
    return std::move(file.out);
}

std::optional<AudioAnalysis> loadAnalysis(const std::filesystem::path &directory, const std::string &audioSha256,
                                          int sampleRate, std::int64_t durationSamples, bool *needsHarmony)
{
    std::optional<AudioAnalysis> result;
    const bool found = succeeds([&] {
        const auto text = readEntry(entryPath(directory, audioSha256));
        if (!text)
            return false;
        CacheTextReader file{*text};
        CacheVersion version;
        describe(file, result.emplace(), version);
        // Writing it again must give the same bytes, which checks the versions, the checksum and the end of the file.
        // Only rules 3 added harmony without changing any other field.
        const bool legacy = needsHarmony && version.format == 2 && currentCacheVersion().algorithm.ends_with(", rules 3");
        if (needsHarmony)
            *needsHarmony = legacy;
        const auto expected = legacy ? preHarmonyVersion() : currentCacheVersion();
        return file.ok && encodeAnalysis(*result, expected) == *text &&
               result->audioSha256 == audioSha256 && result->sampleRate == sampleRate &&
               result->durationSamples == durationSamples && isPossible(*result, legacy);
    });
    if (!found)
        result.reset();
    return result;
}

bool saveAnalysis(const std::filesystem::path &directory, const AudioAnalysis &analysis, const AnalysisControl &control)
{
    // Deletes the temporary file on every way out except a successful publish.
    AtomicTempFile file(Durability::Rebuildable);
    std::filesystem::path path;
    std::string text;
    std::string error;
    const bool written = succeeds([&] {
        path = entryPath(directory, analysis.audioSha256);
        text = encodeAnalysis(analysis, currentCacheVersion());
        std::error_code ignored; // Creating the file fails too, when the folder is not there.
        std::filesystem::create_directories(toNativeLongPath(directory), ignored);
        return file.createForTarget(path, {}, error) && file.writeAll(text.data(), text.size(), error) &&
               file.flushAndClose(error);
    });
    control.throwIfCancelled();
    return written && succeeds([&] {
               // On Windows, another call that reads or replaces the same entry can block this one. Its file is as
               // good.
               return file.publishReplacing(path, error) == PublishStatus::Ok || readEntry(path) == text;
           });
}
} // namespace deejai::media::detail
