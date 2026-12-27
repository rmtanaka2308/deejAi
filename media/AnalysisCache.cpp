#include "AnalysisCache.h"
#include "LogMel.h"
#include "PlatformFile.h"
#include "Sha256.h"

#include <algorithm>
#include <charconv>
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
#define DEEJAI_ANALYSIS_RULES "1"

// Ten hours of music take about 4 MB.
constexpr std::uint64_t maxFileBytes = 64U << 20;

// Writer and Reader walk the same describe(), so the layout of the file exists in one place only.
class Writer
{
  public:
    std::string out;

    void text(std::string_view text)
    {
        out += text;
    }

    template <class T> void number(T value)
    {
        // The shortest digits that read back as the same value. The longest double takes 24.
        char buffer[32];
        out.append(buffer, std::to_chars(buffer, buffer + sizeof(buffer), value).ptr);
    }

    template <class T> void enumerator(T value)
    {
        number(static_cast<int>(value));
    }

    template <class T, class Each> void list(const std::vector<T> &items, Each each)
    {
        text("[");
        for (const auto &item : items)
        {
            if (&item != items.data())
                text(", ");
            each(item);
        }
        text("]");
    }

    template <class T, class Each> void optional(const std::optional<T> &item, Each each)
    {
        if (item)
            each(*item);
        else
            text("null");
    }
};

// Not a JSON parser: it only follows text written by Writer, and stops at the first difference.
class Reader
{
  public:
    std::string_view rest;
    bool ok = true;

    void text(std::string_view expected)
    {
        ok = ok && rest.starts_with(expected);
        if (ok)
            rest.remove_prefix(expected.size());
    }

    // The writer has no string with a quote inside.
    void text(std::string &value)
    {
        value = rest.substr(0, rest.find('"'));
        text(std::string_view(value));
    }

    template <class T> void number(T &value)
    {
        const auto [end, error] = std::from_chars(rest.data(), rest.data() + rest.size(), value);
        ok = ok && error == std::errc{};
        if (ok)
            rest.remove_prefix(static_cast<std::size_t>(end - rest.data()));
    }

    template <class T> void enumerator(T &value)
    {
        int index = 0;
        number(index);
        value = static_cast<T>(index);
    }

    template <class T, class Each> void list(std::vector<T> &items, Each each)
    {
        text("[");
        while (ok && !rest.starts_with(']'))
        {
            if (!items.empty())
                text(", ");
            each(items.emplace_back());
        }
        text("]");
    }

    template <class T, class Each> void optional(std::optional<T> &item, Each each)
    {
        if (rest.starts_with("null"))
            text("null");
        else
            each(item.emplace());
    }
};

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
    auto &[sha256, sampleRate, durationSamples, beats, grid, keyEnergy, loudness] = analysis;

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

// The tempo averages some of the intervals between beats, so it lies between the shortest and the longest.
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
    // Each beat was rounded to a sample.
    const double interval = 60.0 * sampleRate / analysis.bpm;
    return interval >= static_cast<double>(shortest - 1) && interval <= static_cast<double>(longest + 1);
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
bool isPossible(const AudioAnalysis &analysis)
{
    const auto &[sha256, sampleRate, durationSamples, beats, grid, keyEnergy, loudness] = analysis;
    const auto last = lastModelFrame(durationSamples, sampleRate);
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
    SourceFile file;
    std::string error;
    if (!file.open(path, error) || file.size() > maxFileBytes)
        return {};
    std::string text(static_cast<std::size_t>(file.size()), '\0');
    for (std::size_t position = 0; position < text.size();)
    {
        std::size_t got = 0;
        if (!file.read(text.data() + position, text.size() - position, got, error) || got == 0)
            return {};
        position += got;
    }
    return text;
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
    return {2, "beat model " DEEJAI_BEAT_MODEL_SHA256 ", rules " DEEJAI_ANALYSIS_RULES};
}

std::string encodeAnalysis(const AudioAnalysis &analysis, const CacheVersion &version)
{
    Writer file;
    describe(file, analysis, version);
    Sha256 checksum;
    checksum.update(file.out.data(), file.out.size());
    file.text(",\n  \"checksum\": \"");
    file.text(checksum.hexDigest());
    file.text("\"\n}\n");
    return std::move(file.out);
}

std::optional<AudioAnalysis> loadAnalysis(const std::filesystem::path &directory, const std::string &audioSha256,
                                          int sampleRate, std::int64_t durationSamples)
{
    std::optional<AudioAnalysis> result;
    const bool found = succeeds([&] {
        const auto text = readEntry(entryPath(directory, audioSha256));
        if (!text)
            return false;
        Reader file{*text};
        CacheVersion version;
        describe(file, result.emplace(), version);
        // Writing it again must give the same bytes, which checks the versions, the checksum and the end of the file.
        return file.ok && encodeAnalysis(*result, currentCacheVersion()) == *text &&
               result->audioSha256 == audioSha256 && result->sampleRate == sampleRate &&
               result->durationSamples == durationSamples && isPossible(*result);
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
