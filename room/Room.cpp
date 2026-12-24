#include "Room.h"
#include "Timeline.h"
#include "Utf8.h"

#include <algorithm>
#include <filesystem>
#include <iterator>
#include <limits>
#include <map>
#include <utility>

namespace deejai::room
{
namespace
{
constexpr auto kChangeIsNear = "A troca para esta música já vai começar.";
constexpr auto kAlreadyPlayed = "Esta música já começou a tocar.";
constexpr auto kNotInQueue = "Esta música não está mais na fila.";
constexpr auto kNextIsBeingRead = "A próxima música ainda está sendo lida.";
constexpr auto kStillReading = "Espere terminar de ler as músicas para desfazer.";

// The windows of the analysis have half a second, so the real end is up to that much earlier. By then the next song
// already covers it. mix/QueueOrder.cpp uses the same level for silence.
constexpr double kSilenceDbfs = -60;

std::filesystem::path toPath(const std::string &utf8)
{
    return std::u8string(utf8.begin(), utf8.end());
}
std::string toUtf8(const std::filesystem::path &path)
{
    const auto text = path.u8string();
    return {text.begin(), text.end()};
}

CommandError refused(std::string reason)
{
    return {ErrorCode::InvalidTarget, std::move(reason)};
}
} // namespace

struct Room::Impl
{
    // A file on its way into the project. Only one is being read at a time.
    struct File
    {
        // Already the one that its place in the queue will have.
        Id id;
        std::string path;
        // While it is being read.
        Id jobId{};
        // The song of the project that it goes before. Without one, it goes to the end.
        Id before{};
        // The person took it out while it was being read.
        bool unwanted = false;

        std::string fileName() const
        {
            return toUtf8(toPath(path).filename());
        }
        std::string name() const
        {
            return toUtf8(toPath(path).stem());
        }
    };
    struct Shown
    {
        Notice notice;
        // Of the file to try again.
        std::string path;
    };
    struct Facts
    {
        std::optional<double> bpm;
        std::optional<std::int64_t> musicEnd;
    };
    struct Place
    {
        Id id;
        bool ready;
    };
    // Where one undo or one redo would lead.
    struct Destination
    {
        Timeline timeline;
        std::size_t mediaCount = 0;
    };

    CommandBus &bus;
    JobManager &jobs;
    Transport &transport;
    const SongAnalyses &analyses;
    const std::function<void()> changed;

    // In the order of the queue, which is also the order in which they are read.
    std::vector<File> files;
    std::vector<Shown> notices;
    // The sound stopped only because the next file is still being read, so it comes back by itself.
    bool waiting = false;
    Id waitingNotice;
    // An analysis ended, and the end of some song may be known now.
    bool analysesChanged = false;
    // The songs that had started at the last update, to notice when an undo takes one of them out.
    Timeline started;
    State published;

    // Read again only when they change.
    mutable std::map<Id, Facts> facts;
    mutable std::optional<std::uint64_t> projectRevision, historyRevision;
    mutable Timeline project;
    mutable std::size_t mediaCount = 0;
    mutable std::optional<Destination> undoTo, redoTo;

    Impl(CommandBus &b, JobManager &j, Transport &t, const SongAnalyses &a, std::function<void()> c)
        : bus(b), jobs(j), transport(t), analyses(a), changed(std::move(c))
    {
    }

    // What there is now.

    const Timeline &timeline() const
    {
        if (projectRevision != bus.revision())
        {
            const auto snapshot = bus.snapshot();
            project = readTimeline(snapshot);
            mediaCount = snapshot.media.size();
            projectRevision = bus.revision();
        }
        return project;
    }

    bool playing() const
    {
        return transport.status().state == Transport::State::playing;
    }
    Moment moment() const
    {
        const auto status = transport.status();
        return momentAt(status.sample, status.state == Transport::State::playing, timeline().sampleRate);
    }

    const Facts &factsOf(const Id &mediaId) const
    {
        if (const auto known = facts.find(mediaId); known != facts.end())
            return known->second;
        static const Facts none;
        if (analyses.read(mediaId, std::nullopt).state != SongAnalyses::State::Ready)
            return none;
        const auto status = analyses.read(mediaId, SongAnalyses::Range{0, std::numeric_limits<std::int64_t>::max()});
        Facts found;
        if (status.summary)
            found.bpm = status.summary->bpm;
        if (status.detail)
        {
            const auto &energy = status.detail->energy;
            // Backwards, so the window after the last music is the one before in this order.
            const auto last = std::find_if(energy.rbegin(), energy.rend(),
                                           [](const auto &window) { return window.second > kSilenceDbfs; });
            if (last != energy.rend() && last != energy.rbegin())
                found.musicEnd = std::prev(last)->first;
        }
        return facts.emplace(mediaId, found).first->second;
    }
    MusicEnd musicEnd() const
    {
        return [this](const PlacedSong &song) { return factsOf(song.clip.mediaId).musicEnd; };
    }

    // The song that is heard, or the one coming in during a change. Only for a timeline with songs.
    static std::size_t currentIndex(const Timeline &timeline, std::int64_t now)
    {
        const auto next = std::ranges::upper_bound(timeline.songs, now, {}, &PlacedSong::start);
        return next == timeline.songs.begin() ? 0 : static_cast<std::size_t>(next - timeline.songs.begin()) - 1;
    }
    // The end of the change that brought this song in, or nothing if it is over. In the last thirtieth, the song that
    // leaves is 30 dB below its level, and for the person the next one already plays alone.
    static std::optional<std::int64_t> changeEnd(const Timeline &timeline, std::size_t index, std::int64_t now)
    {
        if (index == 0)
            return {};
        const auto start = timeline.songs[index].start, end = timeline.songs[index - 1].end;
        const auto shown = end - (end - start) / 30;
        return now < shown ? std::optional(shown) : std::nullopt;
    }

    bool reading() const
    {
        return !std::ranges::all_of(files, &File::unwanted);
    }

    // Where a file would enter in the timeline. Never before a song that can no longer move.
    static std::size_t placeOf(const File &file, const Timeline &timeline, std::size_t settled)
    {
        const auto &songs = timeline.songs;
        if (file.before.empty())
            return songs.size();
        const auto next = std::ranges::find(songs, file.before, [](const PlacedSong &song) { return song.clip.id; });
        return std::max(settled, static_cast<std::size_t>(next - songs.begin()));
    }

    // Everything after the song that is heard, in the order in which it will play.
    std::vector<Place> queue(const Moment &when) const
    {
        const auto &mix = timeline();
        const auto settled = settledSongs(mix, when);
        std::vector<Place> places;
        for (auto i = mix.songs.empty() ? 0 : currentIndex(mix, when.now) + 1; i <= mix.songs.size(); ++i)
        {
            for (const auto &file : files)
                if (!file.unwanted && placeOf(file, mix, settled) == i)
                    places.push_back({file.id, false});
            if (i < mix.songs.size())
                places.push_back({mix.songs[i].clip.id, true});
        }
        return places;
    }

    // Edits. Each one works out the new timeline and sends only the difference.

    std::optional<CommandError> edit(std::string_view label, const Timeline &after)
    {
        const auto commands = commandsBetween(timeline(), after);
        if (commands.empty())
            return {};
        const auto result = bus.executeGroup(label, commands);
        if (result.ok)
            return {};
        return CommandError{result.error->code, "Não foi possível mudar a fila agora. Tente de novo."};
    }
    bool editByItself(std::string_view label, const Timeline &after)
    {
        const auto commands = commandsBetween(timeline(), after);
        return commands.empty() || bus.executeAutomaticGroup(label, commands).ok;
    }

    // Why a song cannot be moved or removed. Nothing for the ones that can.
    std::optional<CommandError> cannotChange(const Id &id, const Moment &when) const
    {
        if (std::ranges::any_of(files, [&](const File &file) { return file.id == id && !file.unwanted; }))
            return {};
        const auto &songs = timeline().songs;
        const auto song = std::ranges::find(songs, id, [](const PlacedSong &placed) { return placed.clip.id; });
        if (song == songs.end())
            return CommandError{ErrorCode::NotFound, kNotInQueue};
        const auto index = static_cast<std::size_t>(song - songs.begin()), current = currentIndex(timeline(), when.now);
        if (index > current)
            return index < settledSongs(timeline(), when) ? std::optional(refused(kChangeIsNear)) : std::nullopt;
        return refused(index == current && changeEnd(timeline(), index, when.now) ? kChangeIsNear : kAlreadyPlayed);
    }

    // Puts the files in this order, each one right before the song that follows it.
    void follow(const std::vector<Place> &order)
    {
        std::vector<File> sorted;
        Id next;
        for (auto place = order.rbegin(); place != order.rend(); ++place)
        {
            if (place->ready)
            {
                next = place->id;
                continue;
            }
            const auto file = std::ranges::find(files, place->id, &File::id);
            file->before = next;
            sorted.push_back(std::move(*file));
            files.erase(file);
        }
        // What is left was taken out while it was being read.
        std::ranges::move(files, std::back_inserter(sorted));
        std::ranges::reverse(sorted);
        files = std::move(sorted);
    }

    std::optional<CommandError> move(const Id &song, const std::optional<Id> &after)
    {
        const auto when = moment();
        if (auto error = cannotChange(song, when))
            return error;
        auto order = queue(when);
        const auto same = [](const Id &id) { return [&id](const Place &place) { return place.id == id; }; };
        const auto from = std::ranges::find_if(order, same(song));
        const auto moved = *from;
        order.erase(from);
        auto to = order.begin();
        if (after)
        {
            const auto before = std::ranges::find_if(order, same(*after));
            if (before != order.end())
                to = before + 1;
            // It may have started to play since the person chose the place, which is then the first one.
            else if (!std::ranges::any_of(timeline().songs,
                                          [&](const auto &placed) { return placed.clip.id == *after; }))
                return CommandError{ErrorCode::NotFound, kNotInQueue};
        }
        const auto settled = settledSongs(timeline(), when);
        const auto fixed = timeline().songs.empty() ? 0 : settled - currentIndex(timeline(), when.now) - 1;
        if (static_cast<std::size_t>(to - order.begin()) < fixed)
            return refused(kChangeIsNear);
        order.insert(to, moved);

        auto next = timeline();
        auto slot = next.songs.end() - std::ranges::count_if(order, &Place::ready);
        for (const auto &place : order)
            if (place.ready)
                *slot++ = *std::ranges::find(timeline().songs, place.id, [](const auto &s) { return s.clip.id; });
        arrange(next, settled, when, musicEnd());
        if (auto error = edit("Mudar a ordem da fila", next))
            return error;
        follow(order);
        return {};
    }

    std::optional<CommandError> remove(const Id &song)
    {
        const auto when = moment();
        if (auto error = cannotChange(song, when))
            return error;
        if (const auto file = std::ranges::find(files, song, &File::id); file != files.end())
        {
            if (file->jobId.empty())
                files.erase(file);
            else
            {
                file->unwanted = true;
                // The job may end during this call, which takes the file out of the list.
                jobs.cancel(Id(file->jobId));
            }
            return {};
        }
        auto order = queue(when);
        std::erase_if(order, [&](const Place &place) { return place.id == song; });
        auto next = timeline();
        std::erase_if(next.songs, [&](const PlacedSong &placed) { return placed.clip.id == song; });
        arrange(next, settledSongs(timeline(), when), when, musicEnd());
        if (auto error = edit("Tirar da fila", next))
            return error;
        follow(order);
        return {};
    }

    // Files.

    void show(Notice::Tone tone, std::string text, std::string path = {})
    {
        const bool canRetry = !path.empty();
        notices.push_back({{generateId(), tone, std::move(text), canRetry}, std::move(path)});
    }
    void hide(const Id &notice)
    {
        std::erase_if(notices, [&](const Shown &shown) { return shown.notice.id == notice; });
    }

    void leaveOut(const File &file, const JobError &error)
    {
        auto text = "Retiramos " + file.fileName() + " da fila";
        if (error.code == ErrorCode::MediaUnreadable)
            text += " porque o arquivo não abriu.";
        else
            // The other errors may come from inside the app, with words that are not for the person.
            text +=
                ". " + (error.code == ErrorCode::MediaWriteFailed ? error.message : "Algo deu errado. Tente de novo.");
        if (playing() && !timeline().songs.empty())
            text += " " + timeline().songs[currentIndex(timeline(), moment().now)].name + " continua tocando.";
        show(Notice::Tone::Error, std::move(text), file.path);
    }

    void readNext()
    {
        while (!files.empty() && std::ranges::all_of(files, &Id::empty, &File::jobId))
        {
            const auto started = jobs.start(ImportJob{files.front().path});
            if (const auto *id = std::get_if<Id>(&started))
            {
                files.front().jobId = *id;
                return;
            }
            leaveOut(files.front(), std::get<JobError>(started));
            files.erase(files.begin());
        }
    }

    // The import is the step of the person, and this one goes with it when it is undone.
    void place(const File &file, const ImportResult &imported)
    {
        const auto snapshot = bus.snapshot();
        const auto media = std::ranges::find(snapshot.media, imported.mediaId, &MediaItem::id);
        if (media == snapshot.media.end())
            return;
        const auto when = moment();
        const auto settled = settledSongs(timeline(), when);
        auto next = timeline();
        PlacedSong song;
        song.clip.id = file.id;
        song.clip.mediaId = media->id;
        song.trackId = generateId();
        song.name = media->title.empty() ? file.name() : media->title;
        song.volumeDb = imported.gainDb;
        song.fileSamples = media->durationSamples;
        const auto index = placeOf(file, next, settled);
        next.songs.insert(next.songs.begin() + static_cast<std::ptrdiff_t>(index), std::move(song));
        arrange(next, settled, when, musicEnd());
        if (!editByItself("Montar a mixagem", next))
            leaveOut(file, {ErrorCode::InternalError, "job", "Algo deu errado. Tente de novo."});
    }

    void jobChanged(const JobStatus &status)
    {
        if (!status.finished())
            return;
        if (status.kind == JobKind::AnalyzeMedia)
        {
            facts.clear();
            analysesChanged = true;
        }
        const auto read = std::ranges::find(files, status.id, &File::jobId);
        if (read == files.end())
            return;
        auto order = queue(moment());
        for (auto &place : order)
            place.ready |= place.id == read->id;
        const auto file = std::move(*read);
        files.erase(read);
        if (const auto *imported = status.result ? std::get_if<ImportResult>(&*status.result) : nullptr)
        {
            place(file, *imported);
            follow(order);
            // Too late to stop reading it. Taking it out now is the step that the person can undo.
            if (file.unwanted)
                remove(file.id);
            else if (!imported->warning.empty())
                show(Notice::Tone::Warning, file.fileName() + ": " + imported->warning);
        }
        else if (status.error && !file.unwanted)
            leaveOut(file, *status.error);
        readNext();
    }

    // Undo and redo.

    // Why the history cannot go there now. `verb` ends the sentence for the button that was pressed.
    std::optional<std::string> refusal(const Timeline &from, std::size_t fromMedia, const Timeline &to,
                                       std::size_t toMedia, const std::string &verb) const
    {
        // The last song that the person added is still on its way, so undo would take out another one.
        if (reading() && toMedia < fromMedia)
            return kStillReading;
        // Only the person changes which songs play and their order. The times that the app chose are put back by
        // review(), and what was heard stays as it was.
        const auto when = moment();
        const auto settled = settledSongs(from, when);
        const auto same = sameStart(from, to, settled);
        if (!playing() || same == settled)
            return {};
        if (same > currentIndex(from, when.now))
            return kChangeIsNear;
        return "Este trecho já tocou. Pause a música para " + verb;
    }

    // Asks the bus where undo and redo lead, and refuses to go.
    void lookAtHistory() const
    {
        if (historyRevision == bus.revision() || bus.isNotifying())
            return;
        const auto look = [](std::optional<Destination> &to) {
            return [&to](const ProjectSnapshot &, const ProjectSnapshot &proposed) {
                to = Destination{readTimeline(proposed), proposed.media.size()};
                HistoryDecision decision;
                decision.refusal = "Only looking";
                return decision;
            };
        };
        undoTo.reset();
        redoTo.reset();
        if (bus.canUndo())
            bus.undo(look(undoTo));
        if (bus.canRedo())
            bus.redo(look(redoTo));
        historyRevision = bus.revision();
    }

    HistoryDecision review(const ProjectSnapshot &current, const ProjectSnapshot &proposed) const
    {
        const auto from = readTimeline(current), to = readTimeline(proposed);
        HistoryDecision decision;
        decision.refusal = refusal(from, current.media.size(), to, proposed.media.size(), "desfazer.");
        if (decision.refusal)
            return decision;
        auto when = moment();
        const auto settled = settledSongs(from, when);
        const auto kept = sameStart(from, to, settled);
        auto after = to;
        std::copy_n(from.songs.begin(), kept, after.songs.begin());
        // With the sound paused, even a song that was heard can leave. The playback then goes back to that point.
        if (kept < settled)
            when = {};
        arrange(after, kept, when, musicEnd());
        decision.automaticCommands = commandsBetween(to, after);
        return decision;
    }

    // Playback.

    std::optional<std::string> cannotSkip(const Moment &when) const
    {
        const auto &mix = timeline();
        const auto current = mix.songs.empty() ? 0 : currentIndex(mix, when.now);
        if (!mix.songs.empty() && changeEnd(mix, current, when.now))
            return "A troca já começou.";
        if (current + 1 >= mix.songs.size())
            return reading() ? kNextIsBeingRead : "Não há outra música na fila.";
        if (!playing())
            return "Toque a música para poder ir para a próxima.";
        if (settledSongs(mix, when) > current + 1)
            return "A troca começa em instantes.";
        return {};
    }

    std::optional<std::string> cannotPlay() const
    {
        if (!timeline().songs.empty())
            return {};
        return reading() ? "A primeira música ainda está sendo lida." : "Coloque uma música na fila para tocar.";
    }

    void wait()
    {
        if (waiting)
            return;
        waiting = true;
        show(Notice::Tone::Info, std::string(kNextIsBeingRead) + " O som volta sozinho.");
        waitingNotice = notices.back().notice.id;
    }
    void stopWaiting()
    {
        waiting = false;
        hide(waitingNotice);
    }

    std::optional<CommandError> play()
    {
        if (waiting)
            return {};
        if (const auto reason = cannotPlay())
            return refused(*reason);
        followHistory();
        if (!playing() && moment().now >= timeline().songs.back().end)
        {
            if (reading())
            {
                wait();
                return {};
            }
            if (auto error = transport.seek(0))
                return error;
        }
        return transport.play();
    }

    // With the sound paused, an undo may take out what was heard. The playback goes back to the first song that is
    // different, and never forward.
    void followHistory()
    {
        const auto &mix = timeline();
        const auto status = transport.status();
        if (status.state == Transport::State::playing)
            return;
        if (mix.songs.empty())
        {
            if (status.sample != 0 || status.state != Transport::State::stopped)
                transport.stop();
            return;
        }
        const auto same = sameStart(started, mix, started.songs.size());
        auto place = std::min(status.sample, mix.songs.back().end);
        if (same < started.songs.size() && same < mix.songs.size())
            place = std::min(place, mix.songs[same].start);
        if (place != status.sample)
            transport.seek(place);
    }

    void update()
    {
        followHistory();
        if (analysesChanged)
        {
            const auto when = moment();
            auto next = timeline();
            arrange(next, settledSongs(next, when), when, musicEnd());
            // It fails during a drag, and then the next update tries again.
            analysesChanged = !editByItself("Montar a mixagem", next);
        }
        const auto &songs = timeline().songs;
        const auto end = songs.empty() ? 0 : songs.back().end;
        if (playing() && moment().now >= end)
        {
            transport.pause();
            transport.seek(end);
            if (reading())
                wait();
        }
        if (waiting && moment().now < end)
        {
            stopWaiting();
            if (const auto error = transport.play())
                show(Notice::Tone::Warning, error->message);
        }
        else if (waiting && !reading())
            stopWaiting();

        started = timeline();
        std::erase_if(started.songs, [now = moment().now](const PlacedSong &song) { return song.start > now; });
        if (auto now = state(); now != published)
        {
            published = std::move(now);
            if (changed)
                changed();
        }
    }

    Song describe(const PlacedSong &song) const
    {
        return {song.clip.id, song.name, song.artist, double(song.fileSamples) / timeline().sampleRate,
                factsOf(song.clip.mediaId).bpm};
    }

    State state() const
    {
        const auto when = moment();
        const auto &mix = timeline();
        State now;
        now.blocked.play = cannotPlay();
        now.blocked.next = cannotSkip(when);
        lookAtHistory();
        now.blocked.undo = undoTo ? refusal(mix, mediaCount, undoTo->timeline, undoTo->mediaCount, "desfazer.")
                                  : std::optional<std::string>("Nada para desfazer.");
        now.blocked.redo = redoTo ? refusal(mix, mediaCount, redoTo->timeline, redoTo->mediaCount, "refazer.")
                                  : std::optional<std::string>("Nada para refazer.");
        if (!mix.songs.empty())
        {
            const auto current = currentIndex(mix, when.now);
            const auto &song = mix.songs[current];
            auto &playback = now.playback.emplace();
            playback.state = waiting ? Transport::State::playing : transport.status().state;
            playback.song = describe(song);
            playback.startSample = song.start;
            if (const auto end = changeEnd(mix, current, when.now))
            {
                playback.mix = {playback.song, song.start, *end};
                playback.song = describe(mix.songs[current - 1]);
                playback.startSample = mix.songs[current - 1].start;
            }
        }
        for (const auto &place : queue(when))
        {
            QueuedSong queued;
            queued.ready = place.ready;
            if (place.ready)
                queued.song = describe(
                    *std::ranges::find(mix.songs, place.id, [](const PlacedSong &song) { return song.clip.id; }));
            else
                queued.song = {place.id, std::ranges::find(files, place.id, &File::id)->name(), {}, {}, {}};
            if (const auto error = cannotChange(place.id, when))
                queued.blocked = error->message;
            now.queue.push_back(std::move(queued));
        }
        for (const auto &shown : notices)
            now.notices.push_back(shown.notice);
        return now;
    }
};

Room::Room(CommandBus &bus, JobManager &jobs, Transport &transport, const SongAnalyses &analyses,
           std::function<void()> changed)
    : impl_(std::make_unique<Impl>(bus, jobs, transport, analyses, std::move(changed)))
{
}
Room::~Room() = default;

void Room::add(const std::vector<std::string> &paths)
{
    const auto queued = impl_->queue(impl_->moment()).size();
    const auto fit = std::min(paths.size(), maxQueued - std::min(maxQueued, queued));
    std::vector<std::string> unreadable;
    for (std::size_t i = 0; i < fit; ++i)
        // Windows accepts names with half of an emoji, which no other part of the app can open or show.
        if (internal::isValidUtf8Text(paths[i]))
            impl_->files.push_back({generateId(), paths[i]});
        else
            unreadable.push_back(paths[i]);
    if (!unreadable.empty())
    {
        auto name = unreadable.front().substr(unreadable.front().find_last_of("/\\") + 1);
        // What comes before the symbol is enough to recognize the file.
        const bool cut = !internal::isValidUtf8Text(name);
        while (!internal::isValidUtf8Text(name))
            name.pop_back();
        const auto others = unreadable.size() - 1;
        impl_->show(Notice::Tone::Error,
                    "“" + name + (cut ? "…”" : "”") +
                        (others == 0 ? " ficou" : " e mais " + std::to_string(others) + " ficaram") +
                        " de fora porque o nome do arquivo ou da pasta tem um símbolo que não dá para ler. Mude o " +
                        "nome e adicione de novo.");
    }
    // Without how many: the search in a folder stops at the limit, so the number would be wrong.
    if (fit < paths.size())
        impl_->show(Notice::Tone::Warning, "Por enquanto, a fila aceita até " + std::to_string(maxQueued) +
                                               " músicas. As outras ficaram de fora.");
    impl_->readNext();
}

std::optional<CommandError> Room::play()
{
    return impl_->play();
}
std::optional<CommandError> Room::pause()
{
    if (!impl_->waiting)
        return impl_->transport.pause();
    impl_->stopWaiting();
    return std::nullopt;
}
std::optional<CommandError> Room::next()
{
    const auto when = impl_->moment();
    if (const auto reason = impl_->cannotSkip(when))
        return refused(*reason);
    auto next = impl_->timeline();
    skipToNext(next, settledSongs(next, when), when, impl_->musicEnd());
    // Not an edit: undo takes back the last thing that the person did to the queue, and this was already heard.
    if (!impl_->editByItself("Ir para a próxima", next))
        return CommandError{ErrorCode::InternalError, "Não foi possível trocar de música agora. Tente de novo."};
    return std::nullopt;
}
std::optional<CommandError> Room::move(const Id &song, const std::optional<Id> &after)
{
    return impl_->move(song, after);
}
std::optional<CommandError> Room::remove(const Id &song)
{
    return impl_->remove(song);
}

void Room::retryNotice(const Id &notice)
{
    const auto shown = std::ranges::find(impl_->notices, notice, [](const auto &item) { return item.notice.id; });
    if (shown == impl_->notices.end() || !shown->notice.canRetry)
        return;
    const auto path = shown->path;
    impl_->notices.erase(shown);
    add({path});
}
void Room::dismissNotice(const Id &notice)
{
    impl_->hide(notice);
}

HistoryDecision Room::review(const ProjectSnapshot &current, const ProjectSnapshot &proposed) const
{
    return impl_->review(current, proposed);
}
void Room::jobChanged(const JobStatus &status)
{
    impl_->jobChanged(status);
}
void Room::update()
{
    impl_->update();
}
State Room::state() const
{
    return impl_->state();
}
} // namespace deejai::room
