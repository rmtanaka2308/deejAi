#include "Timeline.h"
#include "ClipTime.h"

#include <algorithm>
#include <cmath>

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

std::int64_t samples(double seconds, int sampleRate)
{
    return std::llround(seconds * sampleRate);
}

double beats(const Timeline &timeline, std::int64_t count)
{
    return quantizeDouble(samplesToBeats(count, timeline.sampleRate, timeline.bpm).value_or(0));
}

void setStart(const Timeline &timeline, PlacedSong &song, std::int64_t start)
{
    song.clip.startBeat = beats(timeline, start);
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
    return std::min(
        {samples(kCrossfadeSeconds, timeline.sampleRate), from.clip.lengthSamples / 2, to.clip.lengthSamples / 2});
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
            timeline.songs.push_back(std::move(song));
        }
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
}

void skipToNext(Timeline &timeline, std::size_t settled, const Moment &moment, const MusicEnd &musicEnd)
{
    auto &song = timeline.songs.at(settled - 1);
    const auto length = moment.entry - song.start + sharedSamples(timeline, song, timeline.songs.at(settled));
    setLength(song, std::min(song.clip.lengthSamples, length));
    arrange(timeline, settled, moment, musicEnd);
}

std::vector<Command> commandsBetween(const Timeline &before, const Timeline &after)
{
    std::vector<Command> commands;
    const auto find = [](const Timeline &timeline, const Id &id) {
        return std::ranges::find(timeline.songs, id, [](const PlacedSong &song) { return song.clip.id; });
    };
    for (const auto &song : before.songs)
        if (find(after, song.clip.id) == after.songs.end())
            commands.push_back(RemoveTrackCommand{song.trackId});
    for (const auto &song : after.songs)
    {
        const auto &clip = song.clip;
        const auto old = find(before, clip.id);
        if (old == before.songs.end())
        {
            commands.push_back(AddTrackCommand{song.trackId, song.name});
            commands.push_back(CreateClipCommand{clip.id, song.trackId, clip.mediaId, clip.startBeat,
                                                 clip.sourceOffsetSamples, clip.lengthSamples, clip.fadeInBeats,
                                                 clip.fadeOutBeats, clip.speed});
            if (song.volumeDb != 0)
                commands.push_back(SetVolumeCommand{song.trackId, song.volumeDb});
            continue;
        }
        const auto &was = old->clip;
        if (clip.startBeat != was.startBeat || clip.sourceOffsetSamples != was.sourceOffsetSamples ||
            clip.lengthSamples != was.lengthSamples)
            commands.push_back(TrimClipCommand{clip.id, clip.startBeat, clip.sourceOffsetSamples, clip.lengthSamples});
        // After the length, which limits them.
        if (clip.fadeInBeats != was.fadeInBeats || clip.fadeOutBeats != was.fadeOutBeats)
            commands.push_back(SetClipFadesCommand{clip.id, clip.fadeInBeats, clip.fadeOutBeats});
    }
    return commands;
}
} // namespace deejai::room
