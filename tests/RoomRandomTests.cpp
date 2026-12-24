// The Sala under long random sequences of what a person can do, with a simulated clock and files that take any time to
// read. It checks the project, not the sound: RoomTests.cpp covers that.
#include "ClipFades.h"
#include "Room.h"
#include <algorithm>
#include <array>
#include <atomic>
#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>
#include <chrono>
#include <cmath>
#include <juce_core/juce_core.h>
#include <map>
#include <random>
#include <semaphore>
#include <set>
#include <thread>

namespace
{
using namespace deejai;

constexpr int rate = 48000;
constexpr double bpm = 120;

struct Clock final : Transport
{
    Status now{State::stopped, 0, rate, true};

    std::optional<CommandError> play() override
    {
        now.state = State::playing;
        return {};
    }
    std::optional<CommandError> pause() override
    {
        if (now.state == State::playing)
            now.state = State::paused;
        return {};
    }
    std::optional<CommandError> stop() override
    {
        now.state = State::stopped;
        now.sample = 0;
        return {};
    }
    std::optional<CommandError> seek(std::int64_t sample) override
    {
        now.sample = sample;
        return {};
    }
    Status status() const override
    {
        return now;
    }
};

struct NoAnalyses final : SongAnalyses
{
    Status read(const Id &, const std::optional<Range> &) const override
    {
        return {};
    }
};

// Loudness of each song at one sample.
std::map<Id, double> levels(const ProjectSnapshot &project, std::int64_t sample)
{
    std::map<Id, double> result;
    for (const auto &track : project.tracks)
        for (const auto &clip : track.clips)
        {
            const auto start = std::int64_t(startSample(clip.startBeat, rate, bpm));
            const auto length = heardRange(clip).length(), at = sample - start;
            if (at < 0 || at >= length)
                continue;
            const auto fades = effectiveFades(clip, rate, bpm);
            double level = 1;
            if (at < fades.inSamples)
                level *= double(at) / double(fades.inSamples);
            if (length - at < fades.outSamples)
                level *= double(length - at) / double(fades.outSamples);
            result[clip.id] = level;
        }
    return result;
}

// Any number that tells the songs apart, and that a track accepts.
double gainOf(std::int64_t seconds)
{
    return -double(seconds);
}

struct Session
{
    using Order = std::vector<Id>;

    std::mt19937 random;
    CommandBus bus;
    Clock clock;
    NoAnalyses analyses;
    std::counting_semaphore<> allowed{0};
    int read = 0;
    // Files read to the end, and how many of them the app knows about.
    std::atomic<int> ended{0};
    int told = 0;
    std::unique_ptr<JobManager> jobs;
    std::unique_ptr<room::Room> room;
    // The queue of the project after each thing that the person did, and where the history is in that list.
    std::vector<Order> steps{Order{}};
    std::size_t step = 0;
    // The songs that were in the mix when this action started.
    Order mixedBefore;
    // The first one was not read when the turn of the second one came, so the app let the second one pass.
    std::set<std::pair<Id, Id>> passed;
    int files = 0;
    std::map<Id, std::string> reading;
    std::set<std::string> opened;
    // Where Next was pressed in each song, counted from its start.
    std::map<Id, std::int64_t> skipped;
    int undone = 0, refused = 0, jumps = 0;

    explicit Session(unsigned seed) : random(seed)
    {
        JobManager::Options options;
        options.prepare = [this](const JobRequest &request, const CommandBus &) -> JobManager::Preparation {
            const auto path = std::get<ImportJob>(request).path;
            // Undo and redo never read a file again.
            CHECK_FALSE(opened.contains(path));
            const auto seconds = std::stoi(path);
            JobDefinition job;
            job.kind = JobKind::ImportMedia;
            job.editsProject = true;
            job.id = generateId();
            reading[job.id] = path;
            job.run = [this, seconds](JobContext &context) -> JobOutcome {
                while (!allowed.try_acquire_for(std::chrono::milliseconds(1)))
                    if (context.cancelRequested())
                        return JobCancelled{};
                if (!context.enterFinalStage())
                    return JobCancelled{};
                ++ended;
                if (seconds == 0)
                    return JobError{ErrorCode::MediaUnreadable, "job.path", "No"};
                const auto id = generateId();
                return JobSuccess{
                    ImportResult{id, {}, gainOf(seconds)}, "Import", {ImportMediaCommand{id, id, {}, seconds * rate}}};
            };
            return job;
        };
        options.onChange = [this](const JobStatus &status) {
            if (!room)
                return;
            const auto before = order();
            room->jobChanged(status);
            read += status.finished();
            told += status.state == JobState::Done || status.state == JobState::Failed;
            if (status.state == JobState::Done)
                opened.insert(reading.at(status.id));
            if (status.state != JobState::Failed)
                return;
            // A file that does not open leaves the history too, or some undo would do nothing.
            const auto after = order();
            for (const auto &id : before)
                if (std::ranges::find(after, id) == after.end())
                    for (auto &songs : steps)
                        std::erase(songs, id);
        };
        jobs = std::make_unique<JobManager>(bus, std::move(options));
        room = std::make_unique<room::Room>(bus, *jobs, clock, analyses, [] {});
    }

    int pick(int count)
    {
        return std::uniform_int_distribution(0, count - 1)(random);
    }
    bool playing() const
    {
        return clock.now.state == Transport::State::playing;
    }
    std::int64_t editable() const
    {
        return clock.now.sample + (playing() ? 2 * rate : 0);
    }

    // The queue of the project, with the songs already heard.
    Order order() const
    {
        Order ids;
        for (const auto &entry : bus.snapshot().queue)
            ids.push_back(entry.id);
        return ids;
    }
    // Where each song starts in the mix, in the order in which they play.
    std::vector<std::pair<std::int64_t, Id>> starts() const
    {
        std::vector<std::pair<std::int64_t, Id>> songs;
        const auto project = bus.snapshot();
        for (const auto &track : project.tracks)
        {
            const auto &clip = track.clips.at(0);
            const auto entry = std::ranges::find(project.queue, clip.id, &QueueEntry::clipId);
            REQUIRE(entry != project.queue.end());
            songs.emplace_back(std::int64_t(startSample(clip.startBeat, rate, bpm)), entry->id);
        }
        std::ranges::sort(songs);
        return songs;
    }
    Order mixed() const
    {
        Order ids;
        for (const auto &[start, id] : starts())
            ids.push_back(id);
        return ids;
    }
    // What the screen shows after the song that plays.
    Order queue() const
    {
        Order ids;
        for (const auto &queued : room->state().queue)
            ids.push_back(queued.song.id);
        return ids;
    }
    bool isReading() const
    {
        return std::ranges::any_of(room->state().queue, [](const auto &queued) { return !queued.ready; });
    }

    // The person did something that undo takes back.
    void did(Order after)
    {
        steps.resize(++step);
        steps.push_back(std::move(after));
    }

    using Starts = std::vector<std::pair<std::int64_t, Id>>;

    // The same songs in the same order, except for the ones that were not read in time. `songs` is the mix that has the
    // order `now`.
    bool agrees(const Order &now, const Order &expected, const Starts &songs)
    {
        if (!std::ranges::is_permutation(now, expected))
            return false;
        std::vector<std::pair<Id, Id>> late;
        const auto inMix = [&](const Id &id) { return std::ranges::find(songs, id, &Starts::value_type::second); };
        for (std::size_t j = 1; j < expected.size(); ++j)
            for (std::size_t i = 0; i < j; ++i)
            {
                const std::pair pair{expected[i], expected[j]};
                if (std::ranges::find(now, pair.first) < std::ranges::find(now, pair.second) || passed.contains(pair))
                    continue;
                const bool wasRead =
                    inMix(pair.first) != songs.end() && std::ranges::find(mixedBefore, pair.first) != mixedBefore.end();
                const auto place = inMix(pair.second);
                if (wasRead || place == songs.end() || place->first > editable())
                    return false;
                late.push_back(pair);
            }
        passed.insert(late.begin(), late.end());
        return true;
    }

    void finishReading()
    {
        const int target = read + 1;
        if (ended == told)
            allowed.release();
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
        while (read < target)
        {
            REQUIRE(std::chrono::steady_clock::now() < deadline);
            jobs->pump();
            room->update();
        }
    }

    // From here on it is too late to stop reading, although the app does not know it yet.
    void finishReadingUntold()
    {
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
        while (ended == told && std::ranges::none_of(jobs->list(), &JobStatus::cancellable))
        {
            REQUIRE(std::chrono::steady_clock::now() < deadline);
            jobs->pump();
            room->update();
        }
        if (ended == told)
            allowed.release();
        while (ended == told)
        {
            REQUIRE(std::chrono::steady_clock::now() < deadline);
            std::this_thread::yield();
        }
    }

    void add(int count)
    {
        std::vector<std::string> paths;
        for (int i = 0; i < count; ++i)
            // Now and then a file that does not open, or one shorter than the change between songs.
            paths.push_back(std::to_string(std::array{0, 1, 2, 5, 9, 20, 40, 60}[std::size_t(pick(8))]) + "-" +
                            std::to_string(++files));
        auto expected = order();
        room->add(paths);
        const auto after = order();
        REQUIRE(after.size() == expected.size() + paths.size());
        // One step for each song, in the project before it is read.
        for (std::size_t i = expected.size(); i < after.size(); ++i)
        {
            expected.push_back(after[i]);
            did(expected);
        }
        REQUIRE(after == expected);
    }

    void move()
    {
        const auto state = room->state();
        if (state.queue.empty())
            return;
        const auto &song = state.queue[std::size_t(pick(int(state.queue.size())))];
        auto expected = queue();
        std::erase(expected, song.song.id);
        const auto place = std::size_t(pick(int(expected.size()) + 1));
        const auto after = place == 0 ? std::nullopt : std::optional(expected[place - 1]);
        expected.insert(expected.begin() + std::ptrdiff_t(place), song.song.id);
        const auto before = order();
        const auto error = room->move(song.song.id, after);
        if (error)
        {
            REQUIRE((song.blocked || state.queue[place].blocked));
            REQUIRE(order() == before);
            return;
        }
        REQUIRE_FALSE(song.blocked);
        REQUIRE(queue() == expected);
        if (order() != before)
            did(order());
    }

    void remove()
    {
        const auto state = room->state();
        if (state.queue.empty())
            return;
        const auto &song = state.queue[std::size_t(pick(int(state.queue.size())))];
        auto expected = queue();
        const auto error = room->remove(song.song.id);
        REQUIRE(error.has_value() == song.blocked.has_value());
        if (error)
            return;
        std::erase(expected, song.song.id);
        REQUIRE(queue() == expected);
        did(order());
    }

    void travel(bool back)
    {
        const auto blocked = back ? room->state().blocked.undo : room->state().blocked.redo;
        const auto project = bus.snapshot();
        const auto before = order();
        const auto songs = starts();
        const auto review = [&](const auto &current, const auto &proposed) { return room->review(current, proposed); };
        const auto result = back ? bus.undo(review) : bus.redo(review);
        INFO((back ? "undo, " : "redo, ") << blocked.value_or("free"));
        REQUIRE(result.ok == !blocked);
        if (!result.ok)
        {
            REQUIRE(bus.snapshot() == project);
            // With the sound paused, the only reason is that there is nothing left to take back or to bring back.
            if (!playing())
                for (std::size_t i = 0; i < steps.size(); ++i)
                    if (back ? i < step : i > step)
                        REQUIRE(agrees(before, steps[i], songs));
            ++refused;
            return;
        }
        const auto after = order();
        // The person always sees something change. What was only about a file that did not open is skipped.
        REQUIRE(after != before);
        for (;;)
        {
            REQUIRE(step != (back ? 0 : steps.size() - 1));
            step += back ? std::size_t(-1) : 1;
            if (agrees(after, steps[step], starts()))
                break;
            REQUIRE(agrees(before, steps[step], songs));
        }
        ++undone;
    }

    // What the bar of the song offers: nothing during a change or just before one, and then up to 5 s before the end.
    void jump()
    {
        const auto before = room->state();
        if (!before.playback || before.playback->mix || (!before.queue.empty() && before.queue.front().blocked))
            return;
        const auto [start, end] = std::pair{before.playback->startSample, before.playback->endSample};
        const auto last = std::max(start, end - 5 * rate);
        clock.now.sample = std::uniform_int_distribution(start, last)(random);
        ++jumps;
        // At the start of a song, the one before it is still leaving.
        const auto after = room->state().playback;
        REQUIRE((after->mix ? after->mix->to.id : after->song.id) == before.playback->song.id);
    }

    void act()
    {
        switch (pick(14))
        {
        case 0:
        case 1:
            add(pick(4) + 1);
            break;
        case 2:
            if (isReading() && pick(3) == 0)
            {
                finishReadingUntold();
                break;
            }
            [[fallthrough]];
        case 3:
            for (int i = pick(4); i >= 0 && isReading(); --i)
                finishReading();
            break;
        case 4:
            move();
            break;
        case 5:
            remove();
            break;
        case 6:
        case 7:
            travel(true);
            break;
        case 8:
            travel(false);
            break;
        case 9: {
            const auto blocked = room->state().blocked.next;
            const auto before = order();
            const auto playback = room->state().playback;
            const auto error = room->next();
            REQUIRE(error.has_value() == blocked.has_value());
            REQUIRE(order() == before);
            if (!error)
                skipped[playback->song.id] = clock.now.sample - playback->startSample;
            break;
        }
        case 10: {
            const auto blocked = room->state().blocked.play;
            REQUIRE(room->play().has_value() == blocked.has_value());
            break;
        }
        case 11:
            REQUIRE_FALSE(room->pause());
            break;
        case 12:
        case 13:
            jump();
            break;
        }
    }

    // The project and the screen say the same thing: what was heard, what plays, and then what the queue shows.
    void checkQueue() const
    {
        const auto songs = starts();
        const auto state = room->state();
        REQUIRE(state.playback.has_value() == !songs.empty());
        Order seen;
        for (const auto &song : state.played)
            seen.push_back(song.id);
        if (state.playback)
        {
            seen.push_back(state.playback->song.id);
            if (state.playback->mix)
                seen.push_back(state.playback->mix->to.id);
        }
        // The queue has the songs that did not start, except for the first one before Play.
        const auto started = std::ranges::count_if(
            songs, [&](const auto &song) { return song.first <= clock.now.sample || song == songs.front(); });
        REQUIRE(seen.size() == std::size_t(started));
        // What already played is not heard any more, but for the last instants of its change.
        const auto project = bus.snapshot();
        const auto heard = levels(project, clock.now.sample);
        for (std::size_t i = 0; i < state.played.size(); ++i)
            if (const auto level = heard.find(*project.queue.at(i).clipId); level != heard.end())
                REQUIRE(level->second < 0.04);

        // Only the song whose file is open is being read.
        const auto files = jobs->list();
        for (const auto &queued : state.queue)
            REQUIRE(queued.reading == std::ranges::any_of(files, [&](const JobStatus &job) {
                        return !job.finished() && reading.at(job.id) == queued.song.name;
                    }));
        for (const auto &queued : state.queue)
        {
            const auto place = std::ranges::find(songs, queued.song.id, &decltype(songs)::value_type::second);
            REQUIRE(queued.ready == (place != songs.end()));
            seen.push_back(queued.song.id);
        }
        REQUIRE(seen == order());
    }

    // A song only ends before its file because of Next, and only after the point where it was pressed.
    void checkEnds() const
    {
        const auto project = bus.snapshot();
        for (const auto &[start, id] : starts())
        {
            const auto entry = std::ranges::find(project.queue, id, &QueueEntry::id);
            const auto media = std::ranges::find(project.media, *entry->mediaId, &MediaItem::id);
            for (const auto &track : project.tracks)
                if (const auto &clip = track.clips[0];
                    clip.id == entry->clipId && clip.lengthSamples != media->durationSamples)
                    REQUIRE((skipped.contains(id) && clock.now.sample >= start + skipped.at(id)));
        }
    }

    // What will be heard has no hole and no cut: the songs always add up to one.
    void checkFuture()
    {
        const auto project = bus.snapshot();
        std::int64_t end = 0, from = editable();
        std::int64_t before = 0;
        std::vector<std::pair<std::int64_t, std::int64_t>> places;
        for (const auto &track : project.tracks)
        {
            const auto start = std::int64_t(startSample(track.clips[0].startBeat, rate, bpm));
            places.emplace_back(start, start + heardRange(track.clips[0]).length());
            // The volume comes and goes with the song.
            const auto media = std::ranges::find(project.media, track.clips[0].mediaId, &MediaItem::id);
            REQUIRE(track.mixer.volumeDb == gainOf(media->durationSamples / rate));
        }
        std::ranges::sort(places);
        for (const auto &[start, stop] : places)
        {
            // Only a song that arrived too late leaves a hole, right after now, and it can no longer change.
            if (start > before && start <= clock.now.sample + 2 * rate)
                from = std::max(from, start);
            before = end = std::max(end, stop);
        }
        for (int i = 0; i < 30 && from < end; ++i)
        {
            const auto sample = std::uniform_int_distribution(from, end - 1)(random);
            double sum = 0;
            for (const auto &[id, level] : levels(project, sample))
                sum += level;
            INFO("sample " << sample << " of " << end);
            REQUIRE(std::abs(sum - 1) < 0.001);
        }
    }

    void run(int actions)
    {
        // In some sessions the person does many things during one song, and in others almost everything was heard.
        const auto pace = std::array<std::int64_t, 4>{rate / 5, rate, 3 * rate, 10 * rate}[std::size_t(pick(4))];
        for (int i = 0; i < actions; ++i)
        {
            const auto before = bus.snapshot();
            const auto now = clock.now;
            const auto safe = editable();
            const bool wasPlaying = playing();
            mixedBefore = mixed();
            INFO("action " << i);
            act();
            checkQueue();
            const auto after = bus.snapshot();
            // While it plays, no edit touches what is heard or about to be heard. A song that arrives when the last one
            // is ending may only fill the silence after it.
            if (wasPlaying && now.sample == clock.now.sample && after != before)
                for (int k = 0; k < 20; ++k)
                {
                    const auto sample = std::uniform_int_distribution<std::int64_t>(0, safe - 1)(random);
                    INFO("sample " << sample << ", now " << now.sample);
                    const auto heard = levels(before, sample);
                    if (!heard.empty() || sample < now.sample)
                        REQUIRE(heard == levels(after, sample));
                }
            checkFuture();
            if (playing())
                clock.now.sample += std::uniform_int_distribution<std::int64_t>(0, pace)(random);
            room->update();
            checkFuture();
            checkQueue();
            checkEnds();
            REQUIRE(agrees(order(), steps.at(step), starts()));
        }
    }
};

TEST_CASE("Nothing that a person does cuts the sound, and each undo takes back one thing", "[random]")
{
    int undone = 0, refused = 0, jumps = 0;
    // To look for rarer cases by hand, start from another number.
    const auto first = juce::SystemStats::getEnvironmentVariable("DEEJAI_ROOM_SEED", "1").getIntValue();
    for (auto seed = unsigned(first); seed < unsigned(first) + 40; ++seed)
    {
        INFO("seed " << seed);
        Session session(seed);
        session.run(80);
        undone += session.undone;
        refused += session.refused;
        jumps += session.jumps;
    }
    // The sequences really go through the history and along the songs.
    REQUIRE(undone > 100);
    REQUIRE(refused > 20);
    REQUIRE(jumps > 100);
}
} // namespace
