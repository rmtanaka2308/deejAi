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
constexpr double kWindowSeconds = 0.5;
constexpr int kPauseWindows = 4;

// Of a bridge, all to be tuned by listening. An excerpt this much quieter than the loudest one is an introduction, a
// break or an ending that fades.
constexpr double kMaxQuieterDb = 6;
// A voice this far below its song is what the separation left of the instruments.
constexpr double kVoiceBelowSongDb = 20;
// The pause between two phrases. The first phrase must come sooner, because the voice is what goes on from one song to
// the other.
constexpr double kMaxRestSeconds = 4, kMaxFirstRestSeconds = 1;
constexpr double kMinSungShare = 0.25;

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

int maxBeatsAt(double bpm)
{
    return static_cast<int>(kMaxSeconds * bpm / 60);
}

// Calls found(beats, excerpt) for each place where an excerpt can be, from the start of the song on.
template <class Found> void forEachPlace(const media::AudioAnalysis &analysis, double bpm, Found found)
{
    const auto &blocks = analysis.grid.blocks8;
    const auto &energy = analysis.keyEnergy.energy;
    const auto rate = analysis.sampleRate;
    const int maxBeats = maxBeatsAt(bpm);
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
                found(beats, Excerpt{start, end, levelOf({windows, energy.end()}, end)});
            }
        }
    }
}

// Only after choosing, so that the choice of excerpts and pairs does not depend on it.
void moveToBeat(Excerpt &excerpt, const media::AudioAnalysis &analysis)
{
    const auto shift = shiftToBeat(excerpt, analysis);
    excerpt.start += shift;
    excerpt.end += shift;
}

// Find the best location once per length, independently of the other songs.
void chooseExcerpts(PreparedSong &song, const media::AudioAnalysis &analysis)
{
    const double bpm = *song.traits.bpm;
    const int maxBeats = maxBeatsAt(bpm);
    song.excerpts.resize(maxBeats + 1);
    forEachPlace(analysis, bpm, [&](int beats, const Excerpt &place) {
        auto &best = song.excerpts[beats];
        if (place.level > best.level)
            best = place;
    });
    for (auto &excerpt : song.excerpts)
        if (excerpt.end)
            moveToBeat(excerpt, analysis);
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

// Both, or what keeps one of them out of every mashup.
std::variant<std::vector<PreparedSong>, MashupRefusal> prepare(const MashupSong &voice, const MashupSong &backing)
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
    return songs;
}

// The excerpts with this many beats that are not much quieter than the loudest one, from the start of the song on.
std::vector<Excerpt> loudExcerpts(const PreparedSong &song, const media::AudioAnalysis &analysis, int beats)
{
    std::vector<Excerpt> excerpts;
    forEachPlace(analysis, *song.traits.bpm, [&](int length, const Excerpt &place) {
        if (length == beats && place.level >= song.excerpts[beats].level - kMaxQuieterDb)
            excerpts.push_back(place);
    });
    for (auto &excerpt : excerpts)
        moveToBeat(excerpt, analysis);
    return excerpts;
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

// How many beats the voice sings over these ones of the base. Absent when no excerpt of the voice is that long.
std::optional<int> voiceBeats(const PreparedSong &voice, const PreparedSong &backing, double speed, int beats)
{
    const auto needed = static_cast<int>(std::lround(beats * speed * *voice.traits.bpm / *backing.traits.bpm));
    if (needed < std::ssize(voice.excerpts) && voice.excerpts[needed].end)
        return needed;
    return std::nullopt;
}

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
        if (const auto needed = voiceBeats(songs[v], songs[b], speed, beats))
            return Pair{
                v, b, *needed, beats, speed, *shift, scoreOf(speed, *shift, voice.energyDbfs - backing.energyDbfs)};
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

MashupSuggestion suggestion(const std::vector<PreparedSong> &songs, const Pair &pair, const Excerpt &sung,
                            const Excerpt &played)
{
    const auto &voice = songs[pair.voice], &backing = songs[pair.backing];
    const bool same = voice.traits.key == backing.traits.key;
    return {{voice.id, sung.start, sung.end},
            {backing.id, played.start, played.end},
            {pair.speed, pair.shift, same, std::string(explanation(pair.speed, pair.shift, same))},
            pair.score};
}

// With the loudest excerpts.
MashupSuggestion suggestion(const std::vector<PreparedSong> &songs, const Pair &pair)
{
    return suggestion(songs, pair, songs[pair.voice].excerpts[pair.voiceBeats],
                      songs[pair.backing].excerpts[pair.backingBeats]);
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
    const auto prepared = prepare(voice, backing);
    if (const auto *refusal = std::get_if<MashupRefusal>(&prepared))
        return *refusal;
    const auto &songs = std::get<std::vector<PreparedSong>>(prepared);
    const auto found = match(songs, 0, 1);
    if (const auto *obstacle = std::get_if<MashupObstacle>(&found))
        return MashupRefusal{*obstacle};
    return suggestion(songs, std::get<Pair>(found));
}

std::optional<int> voiceShift(const media::AudioAnalysis &voice, const media::AudioAnalysis &backing)
{
    const auto voiceBpm = trustedBpm(voice), backingBpm = trustedBpm(backing);
    if (!voiceBpm || !backingBpm || !voice.keyEnergy.key || !backing.keyEnergy.key)
        return std::nullopt;
    const double speed = speedToFollow(*backingBpm, *voiceBpm);
    if (speed < kMinSpeed || speed > kMaxSpeed)
        return std::nullopt;
    return semitonesToMatch(*voice.keyEnergy.key, *backing.keyEnergy.key);
}

std::variant<MashupSuggestion, MashupRefusal> matchBridge(const MashupSong &voice, const MashupSong &backing,
                                                          const VoiceCost &cost)
{
    const auto prepared = prepare(voice, backing);
    if (const auto *refusal = std::get_if<MashupRefusal>(&prepared))
        return *refusal;
    const auto &songs = std::get<std::vector<PreparedSong>>(prepared);
    const auto found = match(songs, 0, 1);
    if (const auto *obstacle = std::get_if<MashupObstacle>(&found))
        return MashupRefusal{*obstacle};
    const auto &pair = std::get<Pair>(found);

    const double firstStart = kMinAloneSeconds * voice.analysis->sampleRate;
    const double lastEnd =
        static_cast<double>(backing.analysis->durationSamples) - kMinAloneSeconds * backing.analysis->sampleRate;
    std::optional<MashupSuggestion> best;
    double lowest = std::numeric_limits<double>::infinity();
    // Whether there is a place in the base, and one of the same length in the voice too.
    bool baseFits = false, bothFit = false;
    for (const int beats : songs[1].backingChoices)
    {
        const auto bases = loudExcerpts(songs[1], *backing.analysis, beats);
        if (bases.empty() || static_cast<double>(bases.front().end) > lastEnd)
            continue;
        baseFits = true;
        const auto needed = voiceBeats(songs[0], songs[1], pair.speed, beats);
        if (!needed)
            continue;
        const auto voices = loudExcerpts(songs[0], *voice.analysis, *needed);
        for (auto sung = voices.rbegin(); sung != voices.rend() && static_cast<double>(sung->start) >= firstStart;
             ++sung)
        {
            bothFit = true;
            const auto wrong = cost({voice.mediaId, sung->start, sung->end});
            if (!wrong || !(*wrong < lowest))
                continue;
            lowest = *wrong;
            best = suggestion(songs, pair, *sung, bases.front());
            if (lowest <= 0)
                return *best;
        }
    }
    if (best)
        return *best;
    if (!baseFits)
        return MashupRefusal{MashupObstacle::NoPlace, backing.mediaId};
    // Each song may have places of lengths that the other one does not have.
    for (int beats = 2; !bothFit && beats < std::ssize(songs[0].excerpts); beats += 2)
        if (const auto voices = loudExcerpts(songs[0], *voice.analysis, beats);
            !voices.empty() && static_cast<double>(voices.back().start) >= firstStart)
            return MashupRefusal{MashupObstacle::LengthsDiffer};
    return MashupRefusal{MashupObstacle::NoPlace, voice.mediaId};
}

std::optional<double> missingVoice(const MashupExcerpt &excerpt, std::span<const media::EnergyPoint> vocals,
                                   const media::AudioAnalysis &song)
{
    const auto &energy = song.keyEnergy.energy;
    const auto window = static_cast<std::int64_t>(kWindowSeconds * song.sampleRate);
    double missing = 0, rest = 0;
    int windows = 0, sung = 0;
    const auto endRest = [&] {
        missing += std::max(0.0, rest - (sung ? kMaxRestSeconds : kMaxFirstRestSeconds));
        rest = 0;
    };
    // Only the windows that are all inside.
    for (auto whole = std::ranges::lower_bound(energy, excerpt.startSample, {}, &media::EnergyPoint::startSample);
         whole != energy.end() && whole->startSample + window <= excerpt.endSample; ++whole)
    {
        const auto alone = std::ranges::lower_bound(vocals, whole->startSample, {}, &media::EnergyPoint::startSample);
        if (alone == vocals.end() || alone->startSample != whole->startSample)
            return std::nullopt;
        ++windows;
        if (alone->rmsDbfs <= std::max(kSilenceDbfs, whole->rmsDbfs - kVoiceBelowSongDb))
        {
            rest += kWindowSeconds;
            continue;
        }
        endRest();
        ++sung;
    }
    endRest();
    if (!windows || sung < kMinSungShare * windows)
        return std::nullopt;
    return missing;
}
} // namespace deejai::mix
