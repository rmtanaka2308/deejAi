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
#include <array>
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
// How much each second counts that the voice ends before the point that the person chose, in seconds where nobody
// sings. Less than 1, so that it ends with the singing and not some silent bars later.
constexpr double kEarlyCost = 0.5;

// Of the likeness of the notes, to be tuned by listening. Two chords of three notes that share all of them give 1, two
// of them 0.56, one of them 0.11, and none -0.33.
constexpr double kAlikeChords = 0.5, kClashingChords = 0;
// What notes that are the same add to the score, and what opposite ones take. A semitone of shift costs 20.
constexpr double kChordPoints = 10;

struct Excerpt
{
    std::int64_t start = 0, end = 0;
    double level = -std::numeric_limits<double>::infinity();
};

// The notes of one bar, ready to be compared with many others: the sum of the products of two is their likeness.
struct Bar
{
    std::int64_t start = 0, end = 0;
    bool hasNotes = false;
    std::array<float, 12> notes{};
};

struct EnergyIndex
{
    std::vector<std::int64_t> starts;
    std::vector<double> prefixSum;
    // Smallest index p >= i such that energy[p .. p + kPauseWindows - 1] are all <= kSilenceDbfs, or size if none.
    std::vector<std::size_t> nextPause;

    explicit EnergyIndex(const std::vector<media::EnergyPoint> &energy)
        : starts(energy.size()), prefixSum(energy.size() + 1, 0.0), nextPause(energy.size() + 1, energy.size())
    {
        for (std::size_t i = 0; i < energy.size(); ++i)
        {
            starts[i] = energy[i].startSample;
            prefixSum[i + 1] = prefixSum[i] + energy[i].rmsDbfs;
        }
        std::size_t pauseAt = energy.size();
        int quietRun = 0;
        for (std::size_t i = energy.size(); i-- > 0;)
        {
            quietRun = energy[i].rmsDbfs <= kSilenceDbfs ? quietRun + 1 : 0;
            if (quietRun >= kPauseWindows)
                pauseAt = i;
            nextPause[i] = pauseAt;
        }
    }

    double levelOf(std::size_t begin, std::size_t end) const
    {
        if (end <= begin || nextPause[begin] + kPauseWindows <= end)
            return -std::numeric_limits<double>::infinity();
        return (prefixSum[end] - prefixSum[begin]) / static_cast<double>(end - begin);
    }
};

struct PreparedSong
{
    const Id &id;
    SongTraits traits;
    // Indexed by beat count. One backing bar can take two, four or eight voice beats.
    std::vector<Excerpt> excerpts;
    std::vector<int> backingChoices;
    std::vector<Bar> bars{};
    EnergyIndex energy;
};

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
template <class Found>
void forEachPlace(const media::AudioAnalysis &analysis, double bpm, const EnergyIndex &energy, Found found)
{
    const auto &blocks = analysis.grid.blocks8;
    const auto rate = analysis.sampleRate;
    const int maxBeats = maxBeatsAt(bpm);
    const auto energyCount = energy.starts.size();
    std::size_t winBegin = 0;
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
            while (winBegin < energyCount && energy.starts[winBegin] < start)
                ++winBegin;
            std::size_t winEnd = winBegin;
            for (int beats = 2; beats <= maxBeats; beats += 2)
            {
                const double seconds = beats * 60 / bpm;
                if (seconds < kMinMashupSeconds)
                    continue;
                const auto end = start + std::llround(seconds * rate);
                // Beat marks have 20 ms resolution. The excerpt itself follows the exact tempo.
                if (end > analysis.durationSamples || end > until + rate / 50)
                    break;
                while (winEnd < energyCount && energy.starts[winEnd] < end)
                    ++winEnd;
                found(beats, Excerpt{start, end, energy.levelOf(winBegin, winEnd)});
            }
        }
    }
}

// Same as forEachPlace, but only for a single beat length.
template <class Found>
void forEachPlaceOfLength(const media::AudioAnalysis &analysis, double bpm, const EnergyIndex &energy, int beats,
                          Found found)
{
    const double seconds = beats * 60 / bpm;
    if (seconds < kMinMashupSeconds)
        return;
    const auto &blocks = analysis.grid.blocks8;
    const auto rate = analysis.sampleRate;
    const auto lengthSamples = std::llround(seconds * rate);
    const auto energyCount = energy.starts.size();
    std::size_t winBegin = 0, winEnd = 0;
    for (std::size_t first = 0; first < blocks.size();)
    {
        auto last = first;
        while (last + 1 < blocks.size() && blocks[last].endSample == blocks[last + 1].startSample)
            ++last;
        const auto until = runEnd(analysis, blocks[last].endSample);
        for (; first <= last; ++first)
        {
            const auto start = blocks[first].startSample;
            if (!std::ranges::binary_search(analysis.beats.downbeats, start))
                continue;
            const auto end = start + lengthSamples;
            if (end > analysis.durationSamples || end > until + rate / 50)
                continue;
            while (winBegin < energyCount && energy.starts[winBegin] < start)
                ++winBegin;
            if (winEnd < winBegin)
                winEnd = winBegin;
            while (winEnd < energyCount && energy.starts[winEnd] < end)
                ++winEnd;
            found(Excerpt{start, end, energy.levelOf(winBegin, winEnd)});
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
    forEachPlace(analysis, bpm, song.energy, [&](int beats, const Excerpt &place) {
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

std::vector<Bar> barsOf(const media::AudioAnalysis &analysis)
{
    const auto &harmony = analysis.harmony;
    std::vector<Bar> bars(harmony.size());
    for (std::size_t i = 0; i < bars.size(); ++i)
    {
        auto &bar = bars[i];
        bar.start = harmony[i].startSample;
        bar.end = i + 1 < bars.size() ? harmony[i + 1].startSample : analysis.durationSamples;
        // The chroma is of power, where the loudest note, often the bass, hides the others.
        std::array<double, 12> level{};
        std::ranges::transform(harmony[i].chroma, level.begin(), [](double power) { return std::sqrt(power); });
        const double mean = std::accumulate(level.begin(), level.end(), 0.0) / 12;
        double square = 0;
        for (auto &note : level)
        {
            note -= mean;
            square += note * note;
        }
        // All twelve notes alike, as in silence, say nothing.
        bar.hasNotes = square > 1e-6;
        if (bar.hasNotes)
            std::ranges::transform(level, bar.notes.begin(),
                                   [&](double note) { return static_cast<float>(note / std::sqrt(square)); });
    }
    return bars;
}

// As in MashupReason::chords. The two excerpts sound together from the first sample to the last.
std::optional<double> compareChords(const PreparedSong &voice, const Excerpt &sung, const PreparedSong &backing,
                                    const Excerpt &played, int shift)
{
    const double pace = static_cast<double>(sung.end - sung.start) / static_cast<double>(played.end - played.start);
    auto base = std::ranges::upper_bound(backing.bars, played.start, {}, &Bar::end);
    auto over = std::ranges::upper_bound(voice.bars, sung.start, {}, &Bar::end);
    double sum = 0;
    int places = 0, compared = 0;
    for (; base != backing.bars.end() && base->start < played.end; ++base)
        // In each half of the bar, because at half or double tempo a bar of one song has two of the other.
        for (const double part : {0.25, 0.75})
        {
            const auto at = base->start + std::llround(part * static_cast<double>(base->end - base->start));
            if (at < played.start || at >= played.end)
                continue;
            ++places;
            const auto sungAt = sung.start + std::llround(pace * static_cast<double>(at - played.start));
            while (over != voice.bars.end() && over->end <= sungAt)
                ++over;
            if (over == voice.bars.end() || over->start > sungAt || !over->hasNotes || !base->hasNotes)
                continue;
            ++compared;
            float likeness = 0;
            for (int note = 0; note < 12; ++note)
                likeness += over->notes[note] * base->notes[(note + shift + 12) % 12];
            sum += likeness;
        }
    if (!compared || compared * 2 < places)
        return std::nullopt;
    return sum / compared;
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
    PreparedSong song{input.mediaId, std::move(traits), {}, {}, {}, EnergyIndex(analysis.keyEnergy.energy)};
    chooseExcerpts(song, analysis);
    song.bars = barsOf(analysis);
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

// The excerpts with this many beats that are not much quieter than the loudest one, from the start of the song on. One
// with a pause in it never counts.
std::vector<Excerpt> loudExcerpts(const PreparedSong &song, const media::AudioAnalysis &analysis, int beats,
                                  double quieterDb = kMaxQuieterDb)
{
    std::vector<Excerpt> excerpts;
    const double floor = song.excerpts[beats].level - quieterDb;
    forEachPlaceOfLength(analysis, *song.traits.bpm, song.energy, beats, [&](const Excerpt &place) {
        if (place.level >= floor && std::isfinite(place.level))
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

std::string explanation(double speed, int shift, bool sameKey, std::optional<double> chords)
{
    std::string text(explanation(speed, shift, sameKey));
    if (chords && *chords >= kAlikeChords)
        return text + " As notas dos dois trechos também combinam.";
    if (chords && *chords < kClashingChords)
    {
        text.pop_back(); // the full stop
        return text + ", mas as notas dos dois trechos podem se chocar.";
    }
    return text;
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
    // Of the loudest excerpts.
    std::optional<double> chords;
    // Without the chords.
    double fit;

    double score() const
    {
        return scoreWith(chords);
    }
    double scoreWith(std::optional<double> likeness) const
    {
        return fit + kChordPoints * likeness.value_or(0);
    }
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
            return Pair{v,
                        b,
                        *needed,
                        beats,
                        speed,
                        *shift,
                        compareChords(songs[v], songs[v].excerpts[*needed], songs[b], songs[b].excerpts[beats], *shift),
                        scoreOf(speed, *shift, voice.energyDbfs - backing.energyDbfs)};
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
                            const Excerpt &played, std::optional<double> chords)
{
    const auto &voice = songs[pair.voice], &backing = songs[pair.backing];
    const bool same = voice.traits.key == backing.traits.key;
    return {{voice.id, sung.start, sung.end},
            {backing.id, played.start, played.end},
            {pair.speed, pair.shift, same, explanation(pair.speed, pair.shift, same, chords), chords},
            pair.scoreWith(chords)};
}

// With the loudest excerpts.
MashupSuggestion suggestion(const std::vector<PreparedSong> &songs, const Pair &pair)
{
    return suggestion(songs, pair, songs[pair.voice].excerpts[pair.voiceBeats],
                      songs[pair.backing].excerpts[pair.backingBeats], pair.chords);
}
} // namespace

bool chordsClash(const MashupReason &reason)
{
    return reason.chords && *reason.chords < kClashingChords;
}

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
                                                          const VoiceCost &cost, const BridgeLimits &limits)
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
    const auto &until = limits.voiceUntil;
    // From the start of the song on, the ones where the voice may be.
    const auto voicesOf = [&](int beats) {
        auto places = loudExcerpts(songs[0], *voice.analysis, beats,
                                   until ? std::numeric_limits<double>::infinity() : kMaxQuieterDb);
        std::erase_if(places, [&](const Excerpt &place) {
            return static_cast<double>(place.start) < firstStart || (until && place.end > *until);
        });
        return places;
    };
    auto lengths = songs[1].backingChoices;
    if (limits.isShort)
        std::ranges::sort(lengths);
    std::optional<MashupSuggestion> best;
    double lowest = std::numeric_limits<double>::infinity();
    // Whether there is a place in the base, and one of the same length in the voice too.
    bool baseFits = false, bothFit = false;
    for (const int beats : lengths)
    {
        // More than the usual length is only for when nothing shorter will do.
        if (limits.isShort && best && beats * 60 / *songs[1].traits.bpm > kPreferredSeconds)
            break;
        const auto bases = loudExcerpts(songs[1], *backing.analysis, beats);
        if (bases.empty() || static_cast<double>(bases.front().end) > lastEnd)
            continue;
        baseFits = true;
        const auto needed = voiceBeats(songs[0], songs[1], pair.speed, beats);
        if (!needed)
            continue;
        const auto voices = voicesOf(*needed);
        for (auto sung = voices.rbegin(); sung != voices.rend(); ++sung)
        {
            bothFit = true;
            const double early =
                until ? kEarlyCost * static_cast<double>(*until - sung->end) / voice.analysis->sampleRate : 0;
            const auto wrong = cost({voice.mediaId, sung->start, sung->end});
            if (!wrong || !(*wrong + early < lowest))
                continue;
            lowest = *wrong + early;
            best = suggestion(songs, pair, *sung, bases.front(),
                              compareChords(songs[0], *sung, songs[1], bases.front(), pair.shift));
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
        if (!voicesOf(beats).empty())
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
