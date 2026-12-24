// The Sala under long random sequences of what a person can do, with a simulated clock and files that take any time to
// read. It checks the project, not the sound: RoomTests.cpp covers that.
#include "ClipFades.h"
#include "Room.h"
#include <algorithm>
#include <array>
#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>
#include <chrono>
#include <cmath>
#include <juce_core/juce_core.h>
#include <map>
#include <random>
#include <semaphore>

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
    std::unique_ptr<JobManager> jobs;
    std::unique_ptr<room::Room> room;
    // The order of the songs after each thing that the person did, and where the history is in that list. Absent when
    // the test could not see it.
    std::vector<std::optional<Order>> steps{Order{}};
    std::size_t step = 0;
    int undone = 0, refused = 0;

    explicit Session(unsigned seed) : random(seed)
    {
        JobManager::Options options;
        options.prepare = [this](const JobRequest &request, const CommandBus &) -> JobManager::Preparation {
            const auto seconds = std::stoi(std::get<ImportJob>(request).path);
            JobDefinition job;
            job.kind = JobKind::ImportMedia;
            job.editsProject = true;
            job.run = [this, seconds](JobContext &context) -> JobOutcome {
                while (!allowed.try_acquire_for(std::chrono::milliseconds(1)))
                    if (context.cancelRequested())
                        return JobCancelled{};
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
            room->jobChanged(status);
            read += status.finished();
            if (status.state != JobState::Done)
                return;
            // Taken out too late to stop the reading: the song came in and left, which are two things to undo.
            if (order() == steps[step])
                did(std::nullopt);
            did(order());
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

    Order order() const
    {
        std::vector<std::pair<double, Id>> songs;
        const auto project = bus.snapshot();
        for (const auto &track : project.tracks)
            songs.emplace_back(track.clips.at(0).startBeat, track.clips.at(0).id);
        std::ranges::sort(songs);
        Order ids;
        for (const auto &[beat, id] : songs)
            ids.push_back(id);
        return ids;
    }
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
    void did(std::optional<Order> after)
    {
        steps.resize(++step);
        steps.push_back(std::move(after));
    }

    void finishReading()
    {
        const int target = read + 1;
        allowed.release();
        while (read < target)
            jobs->pump();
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
        if (song.ready)
            did(order());
    }

    void travel(bool back)
    {
        const auto blocked = back ? room->state().blocked.undo : room->state().blocked.redo;
        const auto before = bus.snapshot();
        const auto review = [&](const auto &current, const auto &proposed) { return room->review(current, proposed); };
        const auto result = back ? bus.undo(review) : bus.redo(review);
        INFO((back ? "undo, " : "redo, ") << blocked.value_or("free"));
        REQUIRE(result.ok == !blocked);
        if (!result.ok)
        {
            REQUIRE(bus.snapshot() == before);
            ++refused;
            return;
        }
        step += back ? std::size_t(-1) : 1;
        if (!steps.at(step))
            steps[step] = order();
        REQUIRE(order() == steps[step]);
        ++undone;
    }

    void act()
    {
        switch (pick(12))
        {
        case 0:
        case 1: {
            std::vector<std::string> files;
            for (int i = pick(4); i >= 0; --i)
                // Now and then a file that does not open, or one shorter than the change between songs.
                files.push_back(std::to_string(std::array{0, 1, 2, 5, 9, 20, 40, 60}[std::size_t(pick(8))]));
            room->add(files);
            break;
        }
        case 2:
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
            const auto error = room->next();
            REQUIRE(error.has_value() == blocked.has_value());
            REQUIRE(order() == before);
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
            act();
            const auto after = bus.snapshot();
            // While it plays, no edit touches what is heard or about to be heard. A song that arrives when the last one
            // is ending may only fill the silence after it.
            if (wasPlaying && now.sample == clock.now.sample && after != before)
                for (int k = 0; k < 20; ++k)
                {
                    const auto sample = std::uniform_int_distribution<std::int64_t>(0, safe - 1)(random);
                    INFO("action " << i << ", sample " << sample << ", now " << now.sample);
                    const auto heard = levels(before, sample);
                    if (!heard.empty() || sample < now.sample)
                        REQUIRE(heard == levels(after, sample));
                }
            checkFuture();
            if (playing())
                clock.now.sample += std::uniform_int_distribution<std::int64_t>(0, pace)(random);
            room->update();
            checkFuture();
            const auto songs = order();
            REQUIRE((songs.empty() || room->state().playback));
            REQUIRE(songs == steps.at(step));
        }
    }
};

TEST_CASE("Nothing that a person does cuts the sound, and each undo takes back one thing", "[random]")
{
    int undone = 0, refused = 0;
    // To look for rarer cases by hand, start from another number.
    const auto first = juce::SystemStats::getEnvironmentVariable("DEEJAI_ROOM_SEED", "1").getIntValue();
    for (auto seed = unsigned(first); seed < unsigned(first) + 40; ++seed)
    {
        INFO("seed " << seed);
        Session session(seed);
        session.run(80);
        undone += session.undone;
        refused += session.refused;
    }
    // The sequences really go through the history.
    REQUIRE(undone > 100);
    REQUIRE(refused > 20);
}
} // namespace
