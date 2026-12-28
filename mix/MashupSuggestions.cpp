// Optimized in Debug too, as media/TimeStretch.cpp and in the same way, because the AI waits for the pairs of a whole
// queue and a tool has to answer in much less than 100 ms (RNF-05). Other compilers get -O2 from CMakeLists.txt.
#if defined(_MSC_VER) && defined(_DEBUG)
#pragma runtime_checks("", off)
#pragma optimize("gt", on)
#endif

#include "MashupSuggestions.h"

#include "KeyShift.h"
#include "QueueOrder.h"
#include "Transition.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <functional>
#include <iterator>
#include <limits>
#include <numeric>
#include <string_view>
#include <utility>

namespace deejai::mix
{
namespace
{
constexpr int kPreferredSeconds = 24, kMaxSeconds = 30;
constexpr int kBar = 4;
// The same silence floor as the queue. Four half-second windows are a full bar at 120 BPM.
constexpr double kSilenceDbfs = -60;
constexpr int kPauseWindows = 4;

struct Excerpt
{
    std::int64_t start = 0, end = 0;
    double level = -std::numeric_limits<double>::infinity();
};

struct PreparedSong
{
    const Id &id;
    SongTraits traits;
    // Indexed by beat count. One backing bar can take two, four or eight voice beats.
    std::vector<Excerpt> excerpts;
    std::vector<int> backingChoices;
};

// Average in dB to give quiet passages more weight. A full pause rules out
// the excerpt even if the rest is loud enough to carry the average.
double levelOf(std::span<const media::EnergyPoint> energy, std::int64_t end)
{
    double sum = 0;
    int count = 0, quiet = 0;
    for (const auto &window : energy)
    {
        if (window.startSample >= end)
            break;
        quiet = window.rmsDbfs <= kSilenceDbfs ? quiet + 1 : 0;
        if (quiet >= kPauseWindows)
            return -std::numeric_limits<double>::infinity();
        sum += window.rmsDbfs;
        ++count;
    }
    return count ? sum / count : -std::numeric_limits<double>::infinity();
}

// The grid stores whole blocks of eight. A final partial block can still complete
// an excerpt if its marked beats follow the same clock, without crossing a gap.
std::int64_t runEnd(const media::AudioAnalysis &analysis, std::int64_t end)
{
    if (!std::ranges::binary_search(analysis.beats.downbeats, end))
        return end;
    const auto &marks = analysis.beats.beats;
    auto mark = std::ranges::lower_bound(marks, end);
    const double period = 60.0 * analysis.sampleRate / analysis.beats.bpm;
    const double tolerance = kMaxBeatErrorMs * analysis.sampleRate / 1000;
    int count = 0;
    while (mark != marks.end() && count < 7 && std::abs((*mark - end) - count * period) <= tolerance)
    {
        ++mark;
        ++count;
    }
    return end + std::llround(count * period);
}

// How far to move an excerpt that starts on a mark so that it starts on the beat. The marks have 20 ms steps, but the
// mean of many is much closer. Like fitBeats, with two differences: the slope is the tempo of the whole song, which
// already gives the length and the speed, and marks far from the line do not count, because one that is late, extra or
// missing would pull every beat.
std::int64_t shiftToBeat(const Excerpt &excerpt, const media::AudioAnalysis &analysis)
{
    const double period = 60.0 * analysis.sampleRate / analysis.beats.bpm;
    const double tolerance = kMaxBeatErrorMs * analysis.sampleRate / 1000;
    const auto &marks = analysis.beats.beats;
    double sum = 0;
    int count = 0;
    // Half a beat before the end, because the beat at the end belongs to what comes next.
    const double last = static_cast<double>(excerpt.end) - period / 2;
    for (auto mark = std::ranges::lower_bound(marks, excerpt.start);
         mark != marks.end() && static_cast<double>(*mark) < last; ++mark)
    {
        const auto distance = static_cast<double>(*mark - excerpt.start);
        const double error = distance - std::round(distance / period) * period;
        if (std::abs(error) > tolerance)
            continue;
        sum += error;
        ++count;
    }
    const std::int64_t shift = count ? std::llround(sum / count) : 0;
    // The whole excerpt must stay inside the file.
    return std::clamp<std::int64_t>(shift, -excerpt.start, analysis.durationSamples - excerpt.end);
}

// Find the best location once per length, independently of the other songs.
void chooseExcerpts(PreparedSong &song, const media::AudioAnalysis &analysis)
{
    const auto &blocks = analysis.grid.blocks8;
    const auto &energy = analysis.keyEnergy.energy;
    const double bpm = *song.traits.bpm;
    const auto rate = analysis.sampleRate;
    const int maxBeats = static_cast<int>(kMaxSeconds * bpm / 60);
    song.excerpts.resize(maxBeats + 1);
    for (std::size_t first = 0; first < blocks.size();)
    {
        // A LongGap song is usable only within one continuous run of its main tempo.
        auto last = first;
        while (last + 1 < blocks.size() && blocks[last].endSample == blocks[last + 1].startSample)
            ++last;
        const auto until = runEnd(analysis, blocks[last].endSample);
        for (; first <= last; ++first)
        {
            const auto start = blocks[first].startSample;
            if (!std::ranges::binary_search(analysis.beats.downbeats, start))
                continue;
            const auto windows = std::ranges::lower_bound(energy, start, {}, &media::EnergyPoint::startSample);
            for (int beats = 2; beats <= maxBeats; beats += 2)
            {
                const double seconds = beats * 60 / bpm;
                if (seconds < kMinMashupSeconds)
                    continue;
                const auto end = start + std::llround(seconds * rate);
                // Beat marks have 20 ms resolution. The excerpt itself follows the exact tempo.
                if (end > analysis.durationSamples || end > until + rate / 50)
                    break;
                const double level = levelOf({windows, energy.end()}, end);
                auto &best = song.excerpts[beats];
                if (level > best.level)
                    best = {start, end, level};
            }
        }
    }
    // Only after choosing, so that the choice of excerpts and pairs does not depend on it.
    for (auto &excerpt : song.excerpts)
        if (excerpt.end)
        {
            const auto shift = shiftToBeat(excerpt, analysis);
            excerpt.start += shift;
            excerpt.end += shift;
        }
    for (int beats = kBar; beats <= maxBeats; beats += kBar)
        if (song.excerpts[beats].end)
            song.backingChoices.push_back(beats);
    std::ranges::sort(song.backingChoices, {}, [bpm](int beats) {
        return std::pair{beats % (4 * kBar) != 0, std::abs(beats * 60 / bpm - kPreferredSeconds)};
    });
}

// Two imports have different media IDs even when they decoded to the same WAV.
bool isSameSong(const Id &id, const std::string &audioSha256, const Id &otherId, const std::string &otherSha256)
{
    return id == otherId || (!audioSha256.empty() && audioSha256 == otherSha256);
}

// What an analyzed song has to give, or what keeps it out of every mashup.
std::variant<PreparedSong, MashupObstacle> prepare(const MashupSong &input)
{
    const auto &analysis = *input.analysis;
    if (analysis.sampleRate <= 0 || analysis.beats.beats.empty())
        return MashupObstacle::NoSteadyBeat;
    auto traits = describeSong(analysis);
    if (!traits.bpm || !(*traits.bpm >= kMinBpm && *traits.bpm <= kMaxBpm))
        return MashupObstacle::NoSteadyBeat;
    if (!traits.key)
        return MashupObstacle::NoKey;
    PreparedSong song{input.mediaId, std::move(traits), {}, {}};
    chooseExcerpts(song, analysis);
    // At half tempo the voice may need only half of its last bar.
    if (std::ranges::none_of(song.excerpts, [](const Excerpt &excerpt) { return excerpt.end != 0; }))
        return MashupObstacle::TooShort;
    return song;
}

std::vector<PreparedSong> prepare(std::span<const MashupSong> input)
{
    std::vector<PreparedSong> songs;
    for (const auto &song : input)
    {
        if (!song.analysis || std::ranges::any_of(songs, [&](const PreparedSong &other) {
                return isSameSong(song.mediaId, song.analysis->audioSha256, other.id, other.traits.audioSha256);
            }))
            continue;
        auto prepared = prepare(song);
        if (auto *ready = std::get_if<PreparedSong>(&prepared))
            songs.push_back(std::move(*ready));
    }
    return songs;
}

std::string_view explanation(double speed, int shift, bool sameKey)
{
    if (shift > 0)
        return "O tom combina se a voz subir um pouco.";
    if (shift < 0)
        return "O tom combina se a voz descer um pouco.";
    if (speed != 1)
        return "Ritmos parecidos e tons que combinam.";
    return sameKey ? "Mesmo ritmo e tom." : "Mesmo ritmo e tons que combinam.";
}

double scoreOf(double speed, int shift, double differenceDb)
{
    // Speed and pitch are actual edits. Whole-song energy is only a weak clue before separation.
    const double speedCost = std::abs(speed - 1) / (kMaxSpeed - 1);
    return 50 * (1 - speedCost) + 40 * (1 - std::abs(shift) / 2.0) +
           10 * (1 - std::min(1.0, std::abs(differenceDb) / 12));
}

struct Pair
{
    std::size_t voice, backing;
    int voiceBeats, backingBeats;
    double speed;
    int shift;
    double score;
};

// The voice of song `v` over the base of song `b`, or what keeps these two apart.
std::variant<Pair, MashupObstacle> match(const std::vector<PreparedSong> &songs, std::size_t v, std::size_t b)
{
    const auto &voice = songs[v].traits, &backing = songs[b].traits;
    const double speed = speedToFollow(*backing.bpm, *voice.bpm);
    if (speed < kMinSpeed || speed > kMaxSpeed)
        return MashupObstacle::SpeedsTooFar;
    const auto shift = semitonesToMatch(*voice.key, *backing.key);
    if (!shift)
        return MashupObstacle::KeysClash;
    for (const int beats : songs[b].backingChoices)
    {
        const auto needed = static_cast<int>(std::lround(beats * speed * *voice.bpm / *backing.bpm));
        if (needed < std::ssize(songs[v].excerpts) && songs[v].excerpts[needed].end)
            return Pair{
                v, b, needed, beats, speed, *shift, scoreOf(speed, *shift, voice.energyDbfs - backing.energyDbfs)};
    }
    return MashupObstacle::LengthsDiffer;
}

std::vector<Pair> match(const std::vector<PreparedSong> &songs)
{
    std::vector<Pair> pairs;
    for (std::size_t v = 0; v < songs.size(); ++v)
        for (std::size_t b = 0; b < songs.size(); ++b)
            if (v != b)
                if (const auto found = match(songs, v, b); const auto *pair = std::get_if<Pair>(&found))
                    pairs.push_back(*pair);
    std::ranges::stable_sort(pairs, std::greater{}, &Pair::score);
    return pairs;
}

MashupSuggestion suggestion(const std::vector<PreparedSong> &songs, const Pair &pair)
{
    const auto excerpt = [&](std::size_t index, int beats) {
        const auto &song = songs[index];
        const auto &part = song.excerpts[beats];
        return MashupExcerpt{song.id, part.start, part.end};
    };
    const bool same = songs[pair.voice].traits.key == songs[pair.backing].traits.key;
    return {excerpt(pair.voice, pair.voiceBeats),
            excerpt(pair.backing, pair.backingBeats),
            {pair.speed, pair.shift, same, std::string(explanation(pair.speed, pair.shift, same))},
            pair.score};
}
} // namespace

std::vector<MashupSuggestion> suggestMashups(std::span<const MashupSong> input, std::size_t limit)
{
    const auto songs = prepare(input);
    const auto pairs = match(songs);
    std::vector<MashupSuggestion> result;
    limit = std::min(limit, pairs.size());
    result.reserve(limit);
    // Move only indices between rounds. The IDs and the sentence are copied once, in final order.
    std::vector<std::size_t> remaining(pairs.size());
    std::iota(remaining.begin(), remaining.end(), 0);
    std::vector<std::size_t> used(songs.size());
    for (std::size_t round = 1; result.size() < limit; ++round)
    {
        std::size_t deferred = 0;
        for (const auto index : remaining)
        {
            if (result.size() == limit)
                break;
            const auto &pair = pairs[index];
            if (used[pair.voice] == round || used[pair.backing] == round)
            {
                remaining[deferred++] = index;
                continue;
            }
            used[pair.voice] = used[pair.backing] = round;
            result.push_back(suggestion(songs, pair));
        }
        remaining.resize(deferred);
    }
    return result;
}

std::variant<MashupSuggestion, MashupRefusal> matchMashup(const MashupSong &voice, const MashupSong &backing)
{
    if (isSameSong(voice.mediaId, voice.analysis->audioSha256, backing.mediaId, backing.analysis->audioSha256))
        return MashupRefusal{MashupObstacle::SameSong};
    std::vector<PreparedSong> songs;
    for (const auto *song : {&voice, &backing})
    {
        auto prepared = prepare(*song);
        if (const auto *obstacle = std::get_if<MashupObstacle>(&prepared))
            return MashupRefusal{*obstacle, song->mediaId};
        songs.push_back(std::get<PreparedSong>(std::move(prepared)));
    }
    const auto found = match(songs, 0, 1);
    if (const auto *obstacle = std::get_if<MashupObstacle>(&found))
        return MashupRefusal{*obstacle};
    return suggestion(songs, std::get<Pair>(found));
}
} // namespace deejai::mix
