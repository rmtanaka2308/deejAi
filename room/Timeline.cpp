#include "Timeline.h"
#include "Changes.h"
#include "ClipFades.h"
#include "ClipTime.h"
#include "Curves.h"
#include "QueueChanges.h"
#include "Transition.h"

#include <algorithm>
#include <cmath>
#include <iterator>

namespace deejai::room
{
namespace
{
// ADR 0009: the slowest edit measured while playing took 0.8 s to be heard.
constexpr double kEditSeconds = 2;
// Whether the next song enters on the beat is decided a little before that, because the Sala only looks at the time
// about ten times per second.
constexpr double kDecideSeconds = kEditSeconds + 0.5;
// Late enough to lose at most the first instant of a song, which is better than two more seconds of silence.
constexpr double kUrgentSeconds = 0.5;
// ADR 0009, for songs without a reliable beat.
constexpr double kCrossfadeSeconds = 3;
// For a song that is cut while it plays. The edit takes less than this to reach the sound, together with the jump, so
// until then the song goes on.
constexpr double kCutSeconds = 0.4;
// So that a cut is no crack when the project is heard again.
constexpr double kCutFadeSeconds = 0.005;
// Of a song that is cut before anybody heard it. A clip cannot be empty.
constexpr double kShortestSeconds = 0.01;
// What must be left of a mashup that comes in when the voice is already past its start. With less, it would only be
// heard as a change of songs. To be tuned by listening.
constexpr double kShortestMashupSeconds = 8;

constexpr auto kVolume = "volumeDb";
std::string bassOf(const Id &eq)
{
    return eq + ".lowGainDb";
}

auto findClip(auto &timeline, const Id &id)
{
    return std::ranges::find(timeline.songs, id, [](const PlacedSong &song) -> const Id & { return song.clip.id; });
}

std::int64_t samples(double seconds, int sampleRate)
{
    return std::llround(seconds * sampleRate);
}

double beats(const Timeline &timeline, std::int64_t count)
{
    return quantizeDouble(samplesToBeats(count, timeline.sampleRate, timeline.bpm).value_or(0));
}

void moveCurve(std::vector<AutomationPoint> &points, double byBeats)
{
    for (auto &point : points)
        point.beat = quantizeDouble(point.beat + byBeats);
    // Only a curve that somebody drew starts before its song. Nothing exists before the project, so what is left of
    // the line starts there.
    const auto inside = std::ranges::upper_bound(points, 0.0, {}, &AutomationPoint::beat);
    if (inside == points.begin())
        return;
    auto &first = *std::prev(inside);
    if (inside != points.end())
        first.value = quantizeDouble(std::lerp(first.value, inside->value, -first.beat / (inside->beat - first.beat)));
    first.beat = 0;
    points.erase(points.begin(), std::prev(inside));
}

void moveCurves(PlacedSong &song, double byBeats)
{
    moveCurve(song.volume, byBeats);
    if (song.bass)
        moveCurve(song.bass->points, byBeats);
}

void setStart(const Timeline &timeline, PlacedSong &song, std::int64_t start)
{
    const auto beat = beats(timeline, start);
    moveCurves(song, beat - song.clip.startBeat);
    song.clip.startBeat = beat;
    song.end += start - song.start;
    song.start = start;
}

void setLength(PlacedSong &song, std::int64_t length)
{
    song.clip.lengthSamples = length;
    song.end = song.start + heardRange(song.clip).length();
}

// The first sample after the music.
std::int64_t musicStop(const PlacedSong &song, const MusicEnd &musicEnd)
{
    const auto end = std::min(musicEnd(song).value_or(song.fileSamples), song.fileSamples);
    return std::max(song.clip.sourceOffsetSamples + 1, end);
}
std::int64_t musicLength(const PlacedSong &song, const MusicEnd &musicEnd)
{
    return musicStop(song, musicEnd) - song.clip.sourceOffsetSamples;
}

// What two songs in a row have in common when one of them is the mashup that plays between its two songs (ADR 0016).
struct Common
{
    // The voice, which goes on in the mashup from where it starts there, or the base, which goes on in the second song
    // from where the mashup ends.
    bool isVoice = false;
    // In the file of the first of the two. The end is exclusive.
    std::int64_t start = 0, end = 0;
    // The sample of the other file that sounds the same as `start`, and how many it has for each one of the first.
    std::int64_t entry = 0;
    double ratio = 1;
};
// What a song is made of. The recipe is only of a mashup that plays between its two songs.
struct Sound
{
    const Id &mediaId;
    const std::optional<MashupRecipe> &bridge;
    std::int64_t samples = 0;
};
std::optional<Common> commonOf(const Sound &from, const Sound &to)
{
    if (const auto &mashup = to.bridge; mashup && mashup->voice.mediaId == from.mediaId)
        return Common{true, mashup->voice.startSample, mashup->voice.endSample, 0, 1 / mashup->voiceSpeed};
    if (const auto &mashup = from.bridge; mashup && mashup->base.mediaId == to.mediaId)
        return Common{false, 0, from.samples, mashup->base.startSample, 1};
    return {};
}
std::optional<Common> commonOf(const PlacedSong &from, const PlacedSong &to)
{
    return commonOf(Sound{from.clip.mediaId, from.bridge, from.fileSamples},
                    Sound{to.clip.mediaId, to.bridge, to.fileSamples});
}
// The first sample after what this song plays before the one after it, when the sound goes on there.
std::int64_t commonStop(const Timeline &timeline, const PlacedSong &from, const Common &common)
{
    const auto fade = samples(kCutFadeSeconds, timeline.sampleRate);
    return std::max(from.clip.sourceOffsetSamples + 1,
                    std::min(common.isVoice ? common.start + fade : common.end, from.fileSamples));
}
// The first sample after the music in this mix, where a song may have to give way before the end of its own.
std::int64_t musicStop(const Timeline &timeline, const PlacedSong &song, const MusicEnd &musicEnd)
{
    if (const auto place = findClip(timeline, song.clip.id);
        place != timeline.songs.end() && std::next(place) != timeline.songs.end())
        if (const auto common = commonOf(song, *std::next(place)))
            return commonStop(timeline, song, *common);
    return musicStop(song, musicEnd);
}

// How long two songs in a row sound together when they do not change on the beat. Half of each song at most, so that a
// short one is also heard alone and never overlaps two others at once.
std::int64_t sharedSamples(const Timeline &timeline, const PlacedSong &from, const PlacedSong &to)
{
    return std::min({samples(kCrossfadeSeconds, timeline.sampleRate), heardRange(from.clip).length() / 2,
                     heardRange(to.clip).length() / 2});
}

void shift(std::vector<AutomationPoint> &points, double byBeats)
{
    for (auto &point : points)
        point.beat = quantizeDouble(point.beat + byBeats);
}
// For mix/ every song starts at beat 0, so the same question is always the same, wherever the songs are.
mix::MixSong fromItsStart(const PlacedSong &song)
{
    mix::MixSong own{song.clip, song.volume, song.bass ? song.bass->points : std::vector<AutomationPoint>{}};
    shift(own.volume, -song.clip.startBeat);
    shift(own.bass, -song.clip.startBeat);
    own.clip.startBeat = 0;
    return own;
}
// The other way round. The song stays in its place.
void giveSound(PlacedSong &song, mix::MixSong own)
{
    own.clip.startBeat = song.clip.startBeat;
    shift(own.volume, own.clip.startBeat);
    shift(own.bass, own.clip.startBeat);
    song.clip = std::move(own.clip);
    song.volume = std::move(own.volume);
    // The EQ waits for the next curve even when this one is empty.
    if (song.bass)
        song.bass->points = std::move(own.bass);
    song.end = song.start + heardRange(song.clip).length();
}

// The whole music at its own speed, at the start of the project, without what the changes wrote.
void playAlone(const Timeline &timeline, PlacedSong &song, std::int64_t musicEnd)
{
    auto own =
        mix::withoutEntry(mix::withoutExit(fromItsStart(song), musicEnd), 0, 0, timeline.sampleRate, timeline.bpm);
    song.start = 0;
    song.clip.startBeat = 0;
    giveSound(song, std::move(own));
}

// The same music at another speed, from the same place on. What somebody drew on it goes along.
void playAt(PlacedSong &song, double speed)
{
    const auto scale = [start = song.clip.startBeat,
                        by = song.clip.speed / speed](std::vector<AutomationPoint> &points) {
        for (auto &point : points)
            point.beat = quantizeDouble(start + (point.beat - start) * by);
    };
    scale(song.volume);
    if (song.bass)
        scale(song.bass->points);
    song.clip.speed = speed;
    song.end = song.start + heardRange(song.clip).length();
}

// The speed at which the second song sounds like the first one. The limits are the ones of a song in a group (ADR
// 0009), so the music may change its pace a little when the first one was already far from its own.
double speedAfter(const PlacedSong &from, const Common &common)
{
    const auto speed = std::clamp(from.clip.speed * common.ratio, mix::kMinSpeed, mix::kMaxSpeed);
    // So that nobody waits for a copy of the file that sounds the same.
    return std::abs(speed - 1) < 1e-6 ? 1 : quantizeDouble(speed);
}

// Where the sound of the first song goes on in the second one when nobody asks for it sooner, in samples of the
// project.
std::int64_t goesOnAt(const Timeline &timeline, const PlacedSong &from, const Common &common)
{
    const auto at = [&](std::int64_t sample) {
        return from.start + heardSample(sample, from.clip.speed) - heardRange(from.clip).start;
    };
    return common.isVoice ? at(common.start) : at(common.end) - samples(kCutFadeSeconds, timeline.sampleRate);
}
// How far from the start of what they have in common the first song is at this sample of the project, in its file.
std::int64_t sinceStart(const PlacedSong &from, const Common &common, std::int64_t sample)
{
    const auto since = std::min(playedAt(from, sample), common.end) - common.start;
    // The place in the project may round it by a sample.
    return since <= 1 ? 0 : since;
}

// Whether the voice of the first song can go on in the mashup from this sample of the project on: it is not before the
// start of the mashup, and enough of it is left.
bool canGoOn(const Timeline &timeline, const PlacedSong &from, const Common &common, std::int64_t sample)
{
    const auto left = common.end - common.start - sinceStart(from, common, sample);
    return sample >= goesOnAt(timeline, from, common) &&
           heardSample(left, from.clip.speed) >= samples(kShortestMashupSeconds, timeline.sampleRate);
}

// Makes `to`, which comes alone from the start of its music, enter at the sample `start` of the project with what
// `from` plays there, and `from` go on under it for `shared` samples. The sound of the two is the same, so it neither
// repeats nor skips anything, wherever that is.
void goOn(const Timeline &timeline, PlacedSong &from, PlacedSong &to, const Common &common, double speed,
          std::int64_t start, std::int64_t shared, const MusicEnd &musicEnd)
{
    const auto since = sinceStart(from, common, start);
    const std::int64_t entry = common.entry + std::llround(static_cast<double>(since) * common.ratio);
    // It may already be past where it would itself go on in another mashup. Then it plays all of its music.
    if (entry >= to.clip.lengthSamples)
        playAlone(timeline, to, musicStop(to, musicEnd));
    playAt(to, speed);
    setStart(timeline, to, start);
    enterFrom(timeline, to, std::min(entry, to.clip.lengthSamples - 1));

    const auto left = common.isVoice ? from.fileSamples - from.clip.sourceOffsetSamples : from.clip.lengthSamples;
    setLength(from, std::clamp<std::int64_t>(sourceSample(start + shared - from.start, from.clip.speed), 1, left));
    const auto heard = heardRange(from.clip).length();
    const auto fade = samples(kCutFadeSeconds, timeline.sampleRate);
    // The file of a mashup already has the same short fades at its two ends.
    const bool endsByItself =
        !common.isVoice && shared <= fade && from.clip.sourceOffsetSamples + from.clip.lengthSamples >= common.end;
    const auto fall = endsByItself ? 0 : std::min(shared, heard / 2);
    from.clip.fadeInBeats = std::min(from.clip.fadeInBeats, beats(timeline, heard - fall));
    from.clip.fadeOutBeats = beats(timeline, fall);
    to.clip.fadeInBeats = common.isVoice && since == 0 ? 0 : beats(timeline, std::max(shared, fade));
}

// Two songs in a row that change on the beat, each in its place.
struct Pair
{
    PlacedSong from, to;
    std::int64_t changeStart = 0;
};
// One right after the other. The song that is cut ends with a short fade, and the other one starts at `start`.
void meetInCut(const Timeline &timeline, PlacedSong &from, PlacedSong &to, std::int64_t start)
{
    const auto heard = heardRange(from.clip).length();
    const auto fade = std::min(samples(kCutFadeSeconds, timeline.sampleRate), heard / 2);
    from.clip.fadeInBeats = std::min(from.clip.fadeInBeats, beats(timeline, heard - fade));
    from.clip.fadeOutBeats = beats(timeline, fade);
    setStart(timeline, to, start);
}
// The cut of `pair` without the file of the song that enters, which then plays at its own speed from the same place on.
// When it is too late for that point, the song that leaves goes on for a little longer.
void cutAtOwnSpeed(const Timeline &timeline, Pair &pair, const PlacedSong &from, const PlacedSong &to,
                   const Moment &moment)
{
    auto &leaving = pair.from;
    const auto offset = pair.to.clip.sourceOffsetSamples;
    pair.to = to;
    enterFrom(timeline, pair.to, offset);
    if (leaving.end < moment.entry)
        setLength(leaving, std::clamp<std::int64_t>(sourceSample(moment.entry - leaving.start, leaving.clip.speed), 1,
                                                    from.clip.lengthSamples));
    meetInCut(timeline, leaving, pair.to,
              leaving.end < moment.entry ? std::max(leaving.end, moment.urgent) : leaving.end);
}
// `from` is where it stays, whole until the end of its music, and `to` is alone.
std::optional<Pair> onBeat(const Timeline &timeline, const PlacedSong &from, const PlacedSong &to,
                           const Changes::Change &change, Changes &changes)
{
    if (!change.onBeat && change.type != TransitionType::Cut)
        return {};
    const Transition record{changes.recordOf(from.clip.id, to.clip.id), change.type, from.clip.id, to.clip.id,
                            change.lengthBeats};
    Pair pair{from, to, from.start + change.start};
    const auto give = [&](PlacedSong &song, const mix::MixSong &own) {
        if (!own.bass.empty() && !song.bass)
            song.bass = {mix::bassEq(changes.eqOf(song.clip.id)), {}};
        giveSound(song, own);
    };
    give(pair.from, change.from);
    give(pair.to, change.to);
    pair.from.transition = record;
    // The music may stop before its last beat is over, and a cut leaves no silence there.
    if (change.type == TransitionType::Cut)
    {
        meetInCut(timeline, pair.from, pair.to, pair.from.end);
        pair.changeStart = pair.to.start;
    }
    else
        setStart(timeline, pair.to, from.start + change.entry);
    return pair;
}
// The change that the project already had between them, for when nobody knows a better one.
std::optional<Pair> asBefore(const Timeline &timeline, const PlacedSong &from, const PlacedSong &to,
                             const Timeline &before)
{
    const auto wasFrom = findClip(before, from.clip.id), wasTo = findClip(before, to.clip.id);
    if (wasFrom == before.songs.end() || wasTo == before.songs.end() || !wasFrom->transition ||
        wasFrom->transition->toClipId != to.clip.id)
        return {};
    // The cut into a mashup was where the voice went on, and it is already past that.
    if (wasFrom->transition->type == TransitionType::Cut && commonOf(from, to))
        return {};
    // It only fits a song that enters in the same way.
    const auto was = fromItsStart(*wasFrom);
    if (mix::withoutExit(was, from.clip.sourceOffsetSamples + from.clip.lengthSamples) != fromItsStart(from))
        return {};
    const auto moved = from.start - wasFrom->start;
    Pair pair{from, to, moved + changeStart(before, std::size_t(wasTo - before.songs.begin()))};
    const auto give = [](PlacedSong &song, const PlacedSong &other, const mix::MixSong &own) {
        song.bass = other.bass;
        giveSound(song, own);
    };
    give(pair.from, *wasFrom, was);
    give(pair.to, *wasTo, mix::withoutExit(fromItsStart(*wasTo), to.clip.lengthSamples));
    pair.from.transition = wasFrom->transition;
    setStart(timeline, pair.to, wasTo->start + moved);
    return pair;
}
// Whether the project before this had the change into this song on the beat.
bool wasOnBeat(const Timeline *before, const PlacedSong &to)
{
    if (!before)
        return false;
    const auto was = findClip(*before, to.clip.id);
    return was != before->songs.end() && isOnBeat(*before, std::size_t(was - before->songs.begin()));
}
} // namespace

std::optional<MashupRecipe> bridgeOf(const MediaItem &media)
{
    return media.mashup && media.mashup->bridge ? media.mashup : std::nullopt;
}

Timeline readTimeline(const ProjectSnapshot &project)
{
    Timeline timeline{project.sampleRate, project.tempo.bpm, {}};
    for (const auto &track : project.tracks)
        for (const auto &clip : track.clips)
        {
            const auto entry = std::ranges::find(project.queue, clip.id, &QueueEntry::clipId);
            if (entry == project.queue.end())
                continue;
            PlacedSong song{entry->id, clip, track.id, {}, {}, track.mixer.volumeDb, 0, 0, 0};
            if (const auto media = std::ranges::find(project.media, clip.mediaId, &MediaItem::id);
                media != project.media.end())
            {
                // The track keeps its own name when the person edits the media.
                song.name = shownName(&*media, entry->fileName);
                song.artist = media->artist;
                song.fileSamples = media->durationSamples;
                song.bridge = bridgeOf(*media);
            }
            song.start = static_cast<std::int64_t>(startSample(clip.startBeat, project.sampleRate, project.tempo.bpm));
            song.end = song.start + heardRange(clip).length();
            for (const auto &[param, points] : track.automation)
            {
                const auto eq = std::ranges::find(track.effects, param, [](const Effect &fx) { return bassOf(fx.id); });
                if (param == kVolume)
                    song.volume = points;
                else if (eq != track.effects.end() && !song.bass)
                    song.bass = {*eq, points};
            }
            timeline.songs.push_back(std::move(song));
        }
    for (const auto &transition : project.transitions)
        if (const auto from = findClip(timeline, transition.fromClipId);
            from != timeline.songs.end() && findClip(timeline, transition.toClipId) != timeline.songs.end())
            from->transition = transition;
    std::ranges::stable_sort(timeline.songs, {}, &PlacedSong::start);
    return timeline;
}

Moment momentAt(std::int64_t now, bool playing, int sampleRate)
{
    if (!playing)
        return {now, now, now + 1, now};
    const auto editable = now + samples(kEditSeconds, sampleRate);
    return {now, editable, editable, now + samples(kUrgentSeconds, sampleRate)};
}

bool isOnBeat(const std::optional<Transition> &record)
{
    return record && (record->type == TransitionType::BassSwap || record->type == TransitionType::Fade);
}

bool isOnBeat(const Timeline &timeline, std::size_t index)
{
    if (index == 0 || index >= timeline.songs.size())
        return false;
    const auto &from = timeline.songs[index - 1], &to = timeline.songs[index];
    if (!from.transition || from.transition->toClipId != to.clip.id)
        return false;
    // Without the beats a song plays at its own speed, and for no more than 3 s with the other. A chosen crossfade
    // between songs of the same speed may be that short too, but it needs no file, so nothing depends on the answer.
    return isOnBeat(from.transition) || to.clip.speed != 1 ||
           (from.transition->type == TransitionType::Crossfade &&
            from.end - to.start > samples(kCrossfadeSeconds, timeline.sampleRate) + 1);
}

std::int64_t changeStart(const Timeline &timeline, std::size_t index)
{
    const auto &to = timeline.songs.at(index);
    if (index == 0)
        return to.start;
    const auto &from = timeline.songs[index - 1];
    if (!from.transition || from.transition->type != TransitionType::Fade)
        return to.start;
    const auto fall = mix::fallStart({from.clip, from.volume});
    return fall ? std::min(to.start, static_cast<std::int64_t>(startSample(*fall, timeline.sampleRate, timeline.bpm)))
                : to.start;
}

double changeSeconds(const Timeline &timeline, std::size_t index)
{
    const auto &from = timeline.songs.at(index - 1), &to = timeline.songs.at(index);
    auto end = from.end;
    if (from.transition && from.transition->type == TransitionType::Fade && to.bass)
        end = std::max(end, static_cast<std::int64_t>(startSample(mix::entryEnd({to.clip, to.volume, to.bass->points}),
                                                                  timeline.sampleRate, timeline.bpm)));
    return static_cast<double>(end - changeStart(timeline, index)) / timeline.sampleRate;
}

std::size_t songsUntil(const Timeline &timeline, std::int64_t sample)
{
    const auto &songs = timeline.songs;
    const auto next = std::ranges::upper_bound(songs, sample, {}, &PlacedSong::start);
    const auto count = static_cast<std::size_t>(next - songs.begin());
    return next != songs.end() && changeStart(timeline, count) <= sample ? count + 1 : count;
}

std::size_t settledSongs(const Timeline &timeline, const Moment &moment)
{
    return songsUntil(timeline, moment.editable);
}

std::int64_t fadeOutStart(const Timeline &timeline, const PlacedSong &song)
{
    return song.end - effectiveFades(song.clip, timeline.sampleRate, timeline.bpm).outSamples;
}

bool isFalling(const Timeline &timeline, std::size_t settled, const Moment &moment)
{
    if (settled == 0 || settled > timeline.songs.size())
        return false;
    const auto &song = timeline.songs[settled - 1];
    // The place in beats may round the fade of a cut by a sample.
    if (effectiveFades(song.clip, timeline.sampleRate, timeline.bpm).outSamples <=
        samples(kCutFadeSeconds, timeline.sampleRate) + 1)
        return false;
    const auto start = fadeOutStart(timeline, song);
    if (start > moment.editable)
        return false;
    // In a change of songs, the other one enters where this one starts to fall. The rounding may move it by a sample.
    return settled == timeline.songs.size() || timeline.songs[settled].start > start + 1;
}

std::size_t sameStart(const Timeline &a, const Timeline &b, std::size_t limit)
{
    const auto end = std::min({limit, a.songs.size(), b.songs.size()});
    std::size_t count = 0;
    while (count < end && a.songs[count].clip.id == b.songs[count].clip.id)
        ++count;
    return count;
}

bool goesOn(const PlacedSong &from, const PlacedSong &to)
{
    return commonOf(from, to).has_value();
}

bool goesOn(const MediaItem &from, const MediaItem &to)
{
    const auto left = bridgeOf(from), entered = bridgeOf(to);
    return commonOf(Sound{from.id, left}, Sound{to.id, entered}).has_value();
}

std::int64_t playedAt(const PlacedSong &song, std::int64_t sample)
{
    return sourceSample(heardRange(song.clip).start + sample - song.start, song.clip.speed);
}

bool NextChange::canBeOnBeat(const Changes &changes, const Moment &moment, int sampleRate) const
{
    return start >= moment.entry &&
           (changes.canPlay(mediaId, speed) || sooner > moment.now + samples(kDecideSeconds, sampleRate));
}

std::optional<NextChange> arrange(Timeline &timeline, std::size_t settled, const Moment &moment,
                                  const MusicEnd &musicEnd, const Guide &guide)
{
    auto &songs = timeline.songs;
    auto *const changes = guide.changes;
    std::optional<NextChange> next;
    const auto leaves = settled > 0 && settled < songs.size() && !guide.isFalling ? guide.leaves : std::nullopt;
    // There is no time for a file at another speed, so the ones that are ready come first.
    const auto speed = leaves && changes && changes->canPlay(songs[settled].clip.mediaId, songs[settled].clip.speed)
                           ? songs[settled].clip.speed
                           : 1;
    const auto prepare = [&](PlacedSong &song) {
        if (changes)
            playAlone(timeline, song, musicStop(timeline, song, musicEnd));
        else
            setLength(song, musicLength(song, musicEnd));
    };
    if (settled == 0 && !songs.empty())
    {
        prepare(songs.front());
        setStart(timeline, songs.front(), 0);
        songs.front().clip.fadeInBeats = 0;
    }
    else if (settled > 0 && !guide.isFalling && songs[settled - 1].end > moment.now)
    {
        auto &song = songs[settled - 1];
        auto length = musicLength(song, musicEnd);
        // The base goes on until the end of the file. A voice may already be past where it would go on, and then the
        // song plays all of its music.
        if (const auto common = changes && settled < songs.size() ? commonOf(song, songs[settled]) : std::nullopt;
            common && !common->isVoice)
            length = commonStop(timeline, song, *common) - song.clip.sourceOffsetSamples;
        // In the middle of the silence at its end, there is nothing left to cut.
        if (song.start + heardRange(song.clip.sourceOffsetSamples, length, song.clip.speed).length() > moment.editable)
        {
            if (changes)
                giveSound(song, mix::withoutExit(fromItsStart(song), song.clip.sourceOffsetSamples + length));
            else
                setLength(song, length);
        }
    }

    // Makes the song at `i` go on with the sound of the one before it. False when they meet like any other two.
    const auto meet = [&](std::size_t i, const Common &common, const std::optional<std::int64_t> &exit, bool falls) {
        auto &from = songs[i - 1];
        auto &to = songs[i];
        auto start = goesOnAt(timeline, from, common);
        auto shared = samples(kCutFadeSeconds, timeline.sampleRate);
        if (common.isVoice)
        {
            // It may have just come in itself, from where the base of another mashup ended. Or it plays, and is past
            // that place because the mashup was not there: the voice never goes back.
            start = std::max(start, from.start + samples(kShortestSeconds, timeline.sampleRate));
            if (i == settled)
                start = std::max(start, moment.entry);
            // Not from a song that leaves sooner or that already falls.
            if (exit || falls || !canGoOn(timeline, from, common, start))
                return false;
            // The same whether the clip still goes on after that or not.
            shared = std::min(shared, heardRange(common.start, shared, from.clip.speed).length());
        }
        else if (exit || falls)
        {
            shared = sharedSamples(timeline, from, to);
            start = std::min(from.end - shared, exit.value_or(from.end));
        }
        auto speed = speedAfter(from, common);
        if (i == settled)
        {
            start = std::max(start, moment.entry);
            if (start > from.end)
                start = std::max(from.end, moment.urgent);
            NextChange change{to.clip.mediaId, speed, start, start};
            change.onBeat = change.canBeOnBeat(*changes, moment, timeline.sampleRate);
            // Without the file it goes on from the same place, at its own speed.
            if (falls ? !changes->canPlay(to.clip.mediaId, speed) : !change.onBeat)
                speed = 1;
            if (!falls)
                next = std::move(change);
        }
        const auto fall = from.clip.fadeOutBeats;
        goOn(timeline, from, to, common, speed, start, std::clamp<std::int64_t>(from.end - start, 0, shared), musicEnd);
        if (falls)
            from.clip.fadeOutBeats = fall;
        from.transition.reset();
        if (!exit && !falls)
            from.transition = {changes->recordOf(from.clip.id, to.clip.id), TransitionType::Cut, from.clip.id,
                               to.clip.id, 0};
        return true;
    };

    for (auto i = std::max<std::size_t>(settled, 1); i < songs.size(); ++i)
    {
        auto &from = songs[i - 1];
        auto &to = songs[i];
        prepare(to);
        const auto exit = i == settled ? leaves : std::nullopt;
        const bool falls = i == settled && guide.isFalling;
        const auto common = changes ? commonOf(from, to) : std::nullopt;
        if (common && meet(i, *common, exit, falls))
            continue;
        const auto shortest = sharedSamples(timeline, from, to);
        auto start = exit ? std::min(*exit, from.end - shortest) : from.end - shortest;
        const Changes::Change *change = nullptr;
        if (changes)
        {
            std::optional<mix::TransitionWish> wish;
            if (exit)
                wish = guide.exitWish;
            else if (const auto chosen = guide.choice ? guide.choice(from, to) : std::nullopt)
                wish = {chosen->type, chosen->beats};
            auto entering = fromItsStart(to);
            // What somebody drew on the song belongs to its own speed.
            if (exit && entering.volume.empty() && entering.bass.empty())
                entering.clip.speed = speed;
            change = changes->find(fromItsStart(from), entering, timeline.sampleRate, timeline.bpm,
                                   exit ? std::optional(*exit - from.start) : std::nullopt, wish);
            // This pair and every speed after it may change on the next pass. Even a record from asBefore()
            // could describe a different choice. Do not spend the rest of a preview building provisional songs.
            if (guide.knownOnly && changes->unfinished())
            {
                songs.resize(i);
                break;
            }
        }
        auto pair = change                             ? onBeat(timeline, from, to, *change, *changes)
                    : changes && guide.before && !exit ? asBefore(timeline, from, to, *guide.before)
                                                       : std::nullopt;
        if (pair && i == settled)
        {
            const bool isCut = pair->from.transition && pair->from.transition->type == TransitionType::Cut;
            // A cut stays where it is without the file.
            next = {to.clip.mediaId, pair->to.clip.speed, pair->changeStart,
                    isCut ? pair->changeStart : std::min(pair->changeStart, start)};
            next->onBeat = !falls && next->canBeOnBeat(*changes, moment, timeline.sampleRate);
            if (!next->onBeat && isCut && !falls)
                cutAtOwnSpeed(timeline, *pair, from, to, moment);
            else if (!next->onBeat)
                pair.reset();
        }
        // Asked for so late that the first song would still sing at the place of the mashup, it comes in at that place.
        if (exit && common && (pair ? pair->from.end : start + shortest) > goesOnAt(timeline, from, *common) &&
            meet(i, *common, {}, falls))
            continue;
        if (pair)
        {
            from = std::move(pair->from);
            to = std::move(pair->to);
            continue;
        }
        if (exit)
        {
            setLength(from, std::clamp<std::int64_t>(sourceSample(start + shortest - from.start, from.clip.speed), 1,
                                                     from.clip.lengthSamples));
            start = from.end - sharedSamples(timeline, from, to);
        }
        if (i == settled)
        {
            start = std::max(start, moment.entry);
            if (start > from.end)
                start = std::max(from.end, moment.urgent);
        }
        const auto shared = std::max<std::int64_t>(0, from.end - start);
        setStart(timeline, to, start);
        to.clip.fadeInBeats = beats(timeline, shared);
        if (!falls)
            from.clip.fadeOutBeats = to.clip.fadeInBeats;
        if (change)
            from.transition = {changes->recordOf(from.clip.id, to.clip.id),
                               shared > 0 ? TransitionType::Crossfade : TransitionType::Cut, from.clip.id, to.clip.id,
                               quantizeDouble(double(shared) / change->beatSamples)};
        else if (changes && from.transition &&
                 (from.transition->type != TransitionType::Crossfade || wasOnBeat(guide.before, to)))
            from.transition.reset();
    }
    if (const bool isLastSettled = settled >= songs.size();
        !songs.empty() && (!isLastSettled || (!guide.isFalling && songs.back().end > moment.editable)))
    {
        auto &last = songs.back();
        std::int64_t fall = 0;
        if (guide.isMoreComing)
            fall = std::min(samples(kCrossfadeSeconds, timeline.sampleRate), heardRange(last.clip).length() / 2);
        if (isLastSettled)
            fall = std::min(fall, last.end - moment.editable);
        last.clip.fadeOutBeats = beats(timeline, fall);
    }
    // The record of two songs that no longer follow each other is about a change that nobody will hear.
    for (std::size_t i = 0; i < songs.size(); ++i)
        if (auto &record = songs[i].transition;
            record && (i + 1 == songs.size() || songs[i + 1].clip.id != record->toClipId))
            record.reset();
    for (auto &song : songs)
        if (song.bass && song.bass->points.empty())
            song.bass.reset();
    return next;
}

std::pair<mix::MixSong, mix::MixSong> forChange(const Timeline &timeline, const PlacedSong &from, PlacedSong to,
                                                const MusicEnd &musicEnd)
{
    playAlone(timeline, to, musicStop(timeline, to, musicEnd));
    return {mix::withoutExit(fromItsStart(from), musicStop(from, musicEnd)), fromItsStart(to)};
}

Cut cutTo(Timeline &timeline, std::size_t index, std::int64_t now, bool playing, std::int64_t firstSound,
          const MusicEnd &musicEnd, const Changes *changes)
{
    auto &song = timeline.songs.at(index);
    const auto stop = musicStop(timeline, song, musicEnd);
    playAlone(timeline, song, stop);

    auto start = playing ? now + samples(kCutSeconds, timeline.sampleRate) : now;
    if (index > 0)
    {
        auto &before = timeline.songs[index - 1];
        start = std::max(start, before.start + samples(kShortestSeconds, timeline.sampleRate));
        // With the sound paused at the very end of a change, there is still a little of the song before that one.
        if (index > 1)
            start = std::max(start, timeline.songs[index - 2].end);
        // Its base goes on in this song from right there, and so does a voice that is past the start of the mashup.
        if (const auto common = changes ? commonOf(before, song) : std::nullopt;
            common && start < before.end && (!common->isVoice || canGoOn(timeline, before, *common, start)))
        {
            giveSound(before, mix::withoutExit(fromItsStart(before), common->end));
            const auto speed = speedAfter(before, *common);
            const auto shared = std::min(samples(kCutFadeSeconds, timeline.sampleRate), before.end - start);
            goOn(timeline, before, song, *common, changes->canPlay(song.clip.mediaId, speed) ? speed : 1, start, shared,
                 musicEnd);
            before.transition.reset();
            return {start, false};
        }
    }
    enterFrom(timeline, song, std::clamp<std::int64_t>(firstSound, 0, stop - 1));
    setLength(song, stop - song.clip.sourceOffsetSamples);
    if (index > 0)
    {
        auto &before = timeline.songs[index - 1];
        if (before.end > start)
        {
            giveSound(before, mix::withoutExit(fromItsStart(before), musicStop(before, musicEnd)));
            setLength(before, std::clamp<std::int64_t>(sourceSample(start - before.start, before.clip.speed), 1,
                                                       before.clip.lengthSamples));
            start = before.end;
            const auto heard = start - before.start;
            const auto fade = std::min(samples(kCutFadeSeconds, timeline.sampleRate), heard / 2);
            before.clip.fadeInBeats = std::min(before.clip.fadeInBeats, beats(timeline, heard - fade));
            before.clip.fadeOutBeats = beats(timeline, fade);
        }
        before.transition.reset();
    }
    setStart(timeline, song, start);
    return {start};
}

void enterFrom(const Timeline &timeline, PlacedSong &song, std::int64_t offset)
{
    const auto later = offset - song.clip.sourceOffsetSamples;
    moveCurves(song, -beats(timeline, std::llround(double(later) / song.clip.speed)));
    song.clip.sourceOffsetSamples = offset;
    setLength(song, song.clip.lengthSamples - later);
}

void soundLike(PlacedSong &song, const PlacedSong &other)
{
    auto source = other;
    moveCurves(source, song.clip.startBeat - other.clip.startBeat);
    song.volume = std::move(source.volume);
    song.bass = std::move(source.bass);
    song.transition = std::move(source.transition);
    song.clip.speed = other.clip.speed;
    setLength(song, song.clip.lengthSamples);
}

bool sameBesidesChanges(const PlacedSong &a, const PlacedSong &b, const Timeline &timeline)
{
    if (a.bass && b.bass && (a.bass->eq.type != b.bass->eq.type || a.bass->eq.params != b.bass->eq.params))
        return false;
    // A curve that went to another speed and back is on the grid of the project, but not always on the same place.
    const auto close = [](const AutomationPoint &x, const AutomationPoint &y) {
        return std::abs(x.beat - y.beat) < 1e-6 && std::abs(x.value - y.value) < 1e-6;
    };
    const auto alone = [&](PlacedSong song) {
        playAlone(timeline, song, song.fileSamples);
        return fromItsStart(song);
    };
    const auto first = alone(a), second = alone(b);
    return std::ranges::equal(first.volume, second.volume, close) && std::ranges::equal(first.bass, second.bass, close);
}

namespace
{
void changeCurves(std::vector<Command> &commands, const PlacedSong &before, const PlacedSong &after)
{
    const auto &track = after.trackId;
    const auto change = [&](const std::string &param, const auto &old, const auto &points) {
        if (old == points)
            return;
        // Adding keeps the points that are already there.
        if (!old.empty())
            commands.push_back(ClearAutomationCommand{track, param});
        if (!points.empty())
            commands.push_back(AddAutomationPointsCommand{track, param, points});
    };
    change(kVolume, before.volume, after.volume);

    const auto &old = before.bass, &bass = after.bass;
    const bool sameEq = old && bass && old->eq == bass->eq;
    // Its curve leaves with it.
    if (old && !sameEq)
        commands.push_back(RemoveEffectCommand{track, old->eq.id});
    if (bass && !sameEq)
        commands.push_back(AddEffectCommand{bass->eq.id, track, bass->eq.type, bass->eq.params});
    if (bass)
        change(bassOf(bass->eq.id), sameEq ? old->points : std::vector<AutomationPoint>{}, bass->points);
}
} // namespace

std::vector<Command> commandsBetween(const Timeline &before, const Timeline &after)
{
    std::vector<Command> commands;
    // A clip has one record on each side, so the old ones leave before anything else. Removing a song would take its
    // records too, and then there would be nothing left to remove.
    for (const auto &song : before.songs)
        if (song.transition && !std::ranges::count(after.songs, song.transition, &PlacedSong::transition))
            commands.push_back(RemoveTransitionInfoCommand{song.transition->id});
    for (const auto &song : before.songs)
        if (findClip(after, song.clip.id) == after.songs.end())
            commands.push_back(RemoveTrackCommand{song.trackId});
    for (const auto &song : after.songs)
    {
        const auto &clip = song.clip;
        const auto old = findClip(before, clip.id);
        if (old == before.songs.end())
        {
            commands.push_back(AddTrackCommand{song.trackId, song.name});
            commands.push_back(CreateClipCommand{clip.id, song.trackId, clip.mediaId, clip.startBeat,
                                                 clip.sourceOffsetSamples, clip.lengthSamples, clip.fadeInBeats,
                                                 clip.fadeOutBeats, clip.speed});
            if (song.volumeDb != 0)
                commands.push_back(SetVolumeCommand{song.trackId, song.volumeDb});
            changeCurves(commands, {}, song);
            continue;
        }
        const auto &was = old->clip;
        if (clip.startBeat != was.startBeat || clip.sourceOffsetSamples != was.sourceOffsetSamples ||
            clip.lengthSamples != was.lengthSamples)
            commands.push_back(TrimClipCommand{clip.id, clip.startBeat, clip.sourceOffsetSamples, clip.lengthSamples});
        if (clip.speed != was.speed)
            commands.push_back(SetClipSpeedCommand{clip.id, clip.speed});
        // After the length and the speed, which limit them.
        if (clip.fadeInBeats != was.fadeInBeats || clip.fadeOutBeats != was.fadeOutBeats)
            commands.push_back(SetClipFadesCommand{clip.id, clip.fadeInBeats, clip.fadeOutBeats});
        changeCurves(commands, *old, song);
    }
    for (const auto &song : after.songs)
        if (const auto &record = song.transition;
            record && !std::ranges::count(before.songs, record, &PlacedSong::transition))
            commands.push_back(SetTransitionInfoCommand{record->id, record->type, record->fromClipId, record->toClipId,
                                                        record->lengthBeats});
    return commands;
}

ProjectSnapshot withSongs(ProjectSnapshot project, const Timeline &timeline)
{
    const auto before = readTimeline(project);
    for (const auto &song : before.songs)
        if (song.transition)
            std::erase(project.transitions, *song.transition);
    for (const auto &song : before.songs)
        if (findClip(timeline, song.clip.id) == timeline.songs.end())
            std::erase_if(project.tracks, [&](const Track &track) { return track.id == song.trackId; });
    for (const auto &song : timeline.songs)
    {
        auto track = std::ranges::find(project.tracks, song.trackId, &Track::id);
        if (track == project.tracks.end())
        {
            project.tracks.push_back({song.trackId, song.name, {song.volumeDb}, {}, {song.clip}});
            track = std::prev(project.tracks.end());
        }
        std::ranges::replace_if(track->clips, [&](const Clip &clip) { return clip.id == song.clip.id; }, song.clip);
        const auto curve = [&](const std::string &param, const std::vector<AutomationPoint> &points) {
            std::erase_if(track->automation, [&](const AutomationCurve &old) { return old.param == param; });
            if (!points.empty())
                track->automation.push_back({param, points});
        };
        curve(kVolume, song.volume);
        if (const auto old = findClip(before, song.clip.id); old != before.songs.end() && old->bass)
            if (const auto &eq = old->bass->eq; !song.bass || song.bass->eq != eq)
            {
                std::erase(track->effects, eq);
                curve(bassOf(eq.id), {});
            }
        if (const auto &bass = song.bass)
        {
            if (!std::ranges::count(track->effects, bass->eq))
                track->effects.push_back(bass->eq);
            curve(bassOf(bass->eq.id), bass->points);
        }
        if (song.transition)
            project.transitions.push_back(*song.transition);
    }
    return project;
}
} // namespace deejai::room
