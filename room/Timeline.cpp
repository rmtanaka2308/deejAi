#include "Timeline.h"
#include "ClipTime.h"

#include <algorithm>
#include <cmath>
#include <iterator>

namespace deejai::room
{
namespace
{
// ADR 0009: the slowest edit measured while playing took 0.8 s to be heard.
constexpr double kEditSeconds = 2;
// Late enough to lose at most the first instant of a song, which is better than two more seconds of silence.
constexpr double kUrgentSeconds = 0.5;
// ADR 0009, for songs without a reliable beat.
constexpr double kCrossfadeSeconds = 3;

constexpr auto kVolume = "volumeDb";
std::string bassOf(const Id &eq)
{
    return eq + ".lowGainDb";
}

auto findClip(auto &timeline, const Id &id)
{
    return std::ranges::find(timeline.songs, id, [](const PlacedSong &song) { return song.clip.id; });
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

std::int64_t musicLength(const PlacedSong &song, const MusicEnd &musicEnd)
{
    const auto end = std::min(musicEnd(song).value_or(song.fileSamples), song.fileSamples);
    return std::max<std::int64_t>(1, end - song.clip.sourceOffsetSamples);
}

// How long two songs in a row sound together. This is the one place that decides how a song leads into the next, so
// the aligned transitions of mix/ come in here (#70). Half of each song at most, so that a short one is also heard
// alone and never overlaps two others at once.
std::int64_t sharedSamples(const Timeline &timeline, const PlacedSong &from, const PlacedSong &to)
{
    return std::min({samples(kCrossfadeSeconds, timeline.sampleRate), heardRange(from.clip).length() / 2,
                     heardRange(to.clip).length() / 2});
}
} // namespace

Timeline readTimeline(const ProjectSnapshot &project)
{
    Timeline timeline{project.sampleRate, project.tempo.bpm, {}};
    for (const auto &track : project.tracks)
        for (const auto &clip : track.clips)
        {
            const auto entry = std::ranges::find(project.queue, clip.id, &QueueEntry::clipId);
            if (entry == project.queue.end())
                continue;
            PlacedSong song{entry->id, clip, track.id, track.name, {}, track.mixer.volumeDb, 0, 0, 0};
            if (const auto media = std::ranges::find(project.media, clip.mediaId, &MediaItem::id);
                media != project.media.end())
            {
                song.artist = media->artist;
                song.fileSamples = media->durationSamples;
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

std::size_t settledSongs(const Timeline &timeline, const Moment &moment)
{
    const auto next = std::ranges::upper_bound(timeline.songs, moment.editable, {}, &PlacedSong::start);
    return static_cast<std::size_t>(next - timeline.songs.begin());
}

std::size_t sameStart(const Timeline &a, const Timeline &b, std::size_t limit)
{
    const auto end = std::min({limit, a.songs.size(), b.songs.size()});
    std::size_t count = 0;
    while (count < end && a.songs[count].clip.id == b.songs[count].clip.id)
        ++count;
    return count;
}

void arrange(Timeline &timeline, std::size_t settled, const Moment &moment, const MusicEnd &musicEnd)
{
    auto &songs = timeline.songs;
    for (auto i = settled; i < songs.size(); ++i)
        setLength(songs[i], musicLength(songs[i], musicEnd));
    if (settled == 0 && !songs.empty())
    {
        setStart(timeline, songs.front(), 0);
        songs.front().clip.fadeInBeats = 0;
    }
    else if (settled > 0 && songs[settled - 1].end > moment.now)
    {
        auto &song = songs[settled - 1];
        const auto whole = musicLength(song, musicEnd);
        // A song that was cut short for the next one stays like that, unless there is no next one any more.
        const auto length = settled == songs.size() ? whole : std::min(whole, song.clip.lengthSamples);
        // In the middle of the silence at its end, there is nothing left to cut.
        if (song.start + heardRange(song.clip.sourceOffsetSamples, length, song.clip.speed).length() > moment.editable)
            setLength(song, length);
    }

    for (auto i = std::max<std::size_t>(settled, 1); i < songs.size(); ++i)
    {
        auto &from = songs[i - 1];
        auto &to = songs[i];
        auto start = from.end - sharedSamples(timeline, from, to);
        if (i == settled)
        {
            start = std::max(start, moment.entry);
            if (start > from.end)
                start = std::max(from.end, moment.urgent);
        }
        const auto shared = std::max<std::int64_t>(0, from.end - start);
        setStart(timeline, to, start);
        from.clip.fadeOutBeats = to.clip.fadeInBeats = beats(timeline, shared);
    }
    if (!songs.empty() && (settled < songs.size() || songs.back().end > moment.editable))
        songs.back().clip.fadeOutBeats = 0;
    // The record of two songs that no longer follow each other is about a change that nobody will hear.
    for (std::size_t i = 0; i < songs.size(); ++i)
        if (auto &record = songs[i].transition;
            record && (i + 1 == songs.size() || songs[i + 1].clip.id != record->toClipId))
            record.reset();
}

void skipToNext(Timeline &timeline, std::size_t settled, const Moment &moment, const MusicEnd &musicEnd)
{
    auto &song = timeline.songs.at(settled - 1);
    const auto heard = moment.entry - song.start + sharedSamples(timeline, song, timeline.songs.at(settled));
    setLength(song, std::min(song.clip.lengthSamples, sourceSample(heard, song.clip.speed)));
    arrange(timeline, settled, moment, musicEnd);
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
