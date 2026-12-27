// The Sala under long random sequences of what a person can do, with a simulated clock and files that take any time to
// read. It checks the project, not the sound: RoomTests.cpp covers that.
#include "ClipFades.h"
#include "Room.h"
#include "ShuffleOrder.h"
#include "TestMusic.h"
#include "Timeline.h"
#include "Transition.h"
#include <algorithm>
#include <array>
#include <atomic>
#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <chrono>
#include <cmath>
#include <juce_core/juce_core.h>
#include <map>
#include <random>
#include <semaphore>
#include <set>
#include <thread>
#include <tuple>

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

struct Analyses final : SongAnalyses
{
    // Without it, nothing is known about any song.
    std::function<State(const Id &)> stateOf;

    Status read(const Id &mediaId, const std::optional<Range> &) const override
    {
        Status status;
        if (stateOf)
            status.state = stateOf(mediaId);
        return status;
    }
};

double valueAt(const std::vector<AutomationPoint> &points, double beat)
{
    const auto next = std::ranges::upper_bound(points, beat, {}, &AutomationPoint::beat);
    if (next == points.begin() || next == points.end())
        return next == points.begin() ? next->value : points.back().value;
    const auto &last = *std::prev(next);
    return std::lerp(last.value, next->value, (beat - last.beat) / (next->beat - last.beat));
}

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
            // Straight in dB between the points, like the engine.
            if (const auto curve = std::ranges::find(track.automation, "volumeDb", &AutomationCurve::param);
                curve != track.automation.end())
                level *= std::pow(10, valueAt(curve->points, double(sample) / rate * bpm / 60) / 20);
            result[clip.id] = level;
        }
    return result;
}

// Any number that tells the songs apart, and that a track accepts.
double gainOf(std::int64_t seconds)
{
    return -double(seconds) / 4;
}
// Some files start with silence.
std::int64_t firstSoundOf(std::int64_t seconds)
{
    return seconds % 20 == 0 ? rate / 2 : 0;
}

struct Session
{
    using Order = std::vector<Id>;

    std::mt19937 random;
    CommandBus bus;
    Clock clock;
    Analyses analyses;
    std::counting_semaphore<> allowed{0};
    int read = 0;
    // Files read to the end, and how many of them the app knows about.
    std::atomic<int> ended{0};
    int told = 0;
    std::unique_ptr<JobManager> jobs;
    std::unique_ptr<room::Room> room;
    // The queue of the project after each thing that the person did, and where the history is in that list.
    std::vector<Order> steps{Order{}};
    // The song that each of them moved, if any.
    std::vector<Id> movedBy{Id{}};
    std::size_t step = 0;
    // The songs whose file did not open.
    std::set<Id> broken;
    // The songs that were in the mix when this action started.
    Order mixedBefore;
    // The first one was not read when the turn of the second one came, so the app let the second one pass.
    std::set<std::pair<Id, Id>> passed;
    int files = 0;
    std::map<Id, std::string> reading;
    std::set<std::string> opened;
    // Where the person asked for another song during each one, counted from its start.
    std::map<Id, std::int64_t> skipped;
    int undone = 0, refused = 0, jumps = 0, cuts = 0, chosen = 0, requeued = 0, shuffled = 0, undoneShuffle = 0;
    bool everShuffled = false;
    // For changes on the beat. The analyses come in any order, long after the songs, and so do the files at another
    // speed. By media.
    struct Tune
    {
        double bpm = 0;
        std::shared_ptr<const media::AudioAnalysis> analysis;
        bool known = false;
    };
    const bool onBeat;
    bool knowsBeat = true;
    std::map<Id, Tune> tunes;
    std::set<std::pair<Id, double>> ready;
    int aligned = 0, faded = 0, entered = 0, fallen = 0;
    // The app also chooses the order of the queue. Each calculation ends after any time, and by then the queue may be
    // another one.
    const bool ordersQueue;
    const std::optional<std::size_t> mixedAhead;
    const bool withShuffle;
    const std::uint64_t shuffleSeed;
    std::vector<std::function<void()>> calculations;
    int arranged = 0;
    mutable int unmountedRead = 0;

    // Without a model there is no real analysis, so only the length of the file is right in both.
    Tune compose(std::int64_t seconds)
    {
        // About half of the pairs are close enough to play together.
        const double tempo = pick(4) ? mix::test::between(random, 118, 126) : mix::test::between(random, 90, 132);
        const auto kind = pick(5) == 0 ? mix::test::Beat::None : mix::test::Beat::Steady;
        auto analysis =
            mix::test::music("", tempo, mix::test::anyKey(random), kind, int((double(seconds) - 0.24) * tempo / 60));
        analysis.durationSamples = seconds * rate;
        return {tempo, std::make_shared<media::AudioAnalysis>(std::move(analysis)), pick(2) == 0};
    }
    room::Rhythm rhythm()
    {
        if (!onBeat)
            return {};
        return {[this](const Id &id) { return knowsBeat && tunes.at(id).known ? tunes.at(id).analysis : nullptr; },
                [this](const Id &id, double speed) { return ready.contains({id, speed}); }};
    }
    room::Ordering ordering()
    {
        room::Ordering result;
        if (ordersQueue)
            result.inBackground = [this](std::function<void()> work) { calculations.push_back(std::move(work)); };
        result.randomSeed = shuffleSeed;
        return result;
    }
    // The Sala looks at the playback. After a calculation ends, this may give the queue another order.
    void update()
    {
        if (calculations.empty() || pick(3) == 0)
        {
            room->update();
            return;
        }
        for (const auto &work : std::exchange(calculations, {}))
            work();
        const auto before = bus.snapshot();
        const auto mix = room::readTimeline(before);
        const bool allRead = !isReading();
        room->update();
        const auto after = bus.snapshot();
        if (allRead && before.queueShuffle)
            REQUIRE(std::ranges::equal(before.queue, after.queue, {}, &QueueEntry::id, &QueueEntry::id));
        if (std::ranges::equal(before.queue, after.queue, {}, &QueueEntry::id, &QueueEntry::id))
            return;
        REQUIRE(std::ranges::is_permutation(before.queue, after.queue, {}, &QueueEntry::id, &QueueEntry::id));
        // Only a song that was not read in time may still give its place to the next one.
        if (allRead)
        {
            for (std::size_t i = 0; i < before.queue.size(); ++i)
                if (before.queue[i].fixed)
                    REQUIRE(after.queue[i].id == before.queue[i].id);
            if (playing())
            {
                const auto now = clock.now.sample;
                auto kept = room::settledSongs(mix, room::momentAt(now, true, rate));
                // The next song stays in the last 30 s before its change, but for the time that a calculation takes.
                if (const auto next = room::songsUntil(mix, now);
                    next < mix.songs.size() && room::changeStart(mix, next) - now < 29 * rate)
                    kept = std::max(kept, next + 1);
                for (std::size_t i = 0; i < kept; ++i)
                    REQUIRE(after.queue[i].id == before.queue[i].id);
            }
        }
        // It is not a step of the person, but it is what they see now.
        steps[step] = order();
        ++arranged;
    }
    void analyzed()
    {
        JobStatus done;
        done.kind = JobKind::AnalyzeMedia;
        done.state = JobState::Done;
        room->jobChanged(done);
    }

    // The order needs the analyses, so it only comes with the changes on the beat.
    explicit Session(unsigned seed, bool rhythmic = false, bool automaticOrder = false,
                     std::optional<std::size_t> ahead = std::nullopt, bool allowShuffle = true)
        : random(seed), onBeat(rhythmic), ordersQueue(automaticOrder), mixedAhead(ahead), withShuffle(allowShuffle),
          shuffleSeed(seed)
    {
        if (ordersQueue)
            analyses.stateOf = [this](const Id &id) {
                const auto tune = tunes.find(id);
                return tune == tunes.end()  ? SongAnalyses::State::None
                       : tune->second.known ? SongAnalyses::State::Ready
                                            : SongAnalyses::State::Pending;
            };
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
                return JobSuccess{ImportResult{id, {}, gainOf(seconds), firstSoundOf(seconds)},
                                  "Import",
                                  {ImportMediaCommand{id, id, {}, seconds * rate}}};
            };
            return job;
        };
        options.onChange = [this](const JobStatus &status) {
            if (!room)
                return;
            const auto beforeProject = bus.snapshot();
            const auto beforeMix = room::readTimeline(beforeProject);
            const auto before = order();
            if (status.state == JobState::Done && onBeat)
                tunes[std::get<ImportResult>(*status.result).mediaId] = compose(std::stoi(reading.at(status.id)));
            room->jobChanged(status);
            read += status.finished();
            told += status.state == JobState::Done || status.state == JobState::Failed;
            if (status.state == JobState::Done)
                opened.insert(reading.at(status.id));
            if (status.state != JobState::Failed)
                return;
            // A file that does not open leaves the history too, or some undo would do nothing.
            const auto after = order();
            Order removed;
            for (const auto &id : before)
                if (std::ranges::find(after, id) == after.end())
                {
                    removed.push_back(id);
                    broken.insert(id);
                    for (auto &songs : steps)
                        std::erase(songs, id);
                }
            if (beforeProject.queueShuffle)
            {
                const auto keep = room::settledSongs(beforeMix, room::momentAt(clock.now.sample, playing(), rate));
                const auto last = keep > 0 ? beforeMix.songs[keep - 1].entryId : Id{};
                auto expectedQueue = beforeProject.queue;
                for (const auto &id : removed)
                {
                    const auto place = std::ranges::find(expectedQueue, last, &QueueEntry::id);
                    const auto front =
                        place == expectedQueue.end() ? 0 : std::size_t(place - expectedQueue.begin()) + 1;
                    expectedQueue = room::withoutInserted(std::move(expectedQueue), front, id);
                }
                Order expectedOrder;
                for (const auto &entry : expectedQueue)
                    expectedOrder.push_back(entry.id);
                REQUIRE(agrees(after, expectedOrder, changes()));
                steps[step] = after;
            }
        };
        jobs = std::make_unique<JobManager>(bus, std::move(options));
        room = std::make_unique<room::Room>(
            bus, *jobs, clock, analyses, [] {}, std::function<void()>{}, rhythm(), ordering(), mixedAhead);
    }
    void readAll(int count, const std::string &seconds)
    {
        std::vector<std::string> paths;
        while (count-- > 0)
            paths.push_back(seconds + "-" + std::to_string(++files));
        room->add(paths);
        while (isReading())
            finishReading();
    }
    // Every song gets this beat, and now the app knows it.
    void learn(mix::test::Beat kind)
    {
        for (int i = 0; auto &[id, tune] : tunes)
        {
            const double tempo = 120 + i++ % 3;
            const auto length = tune.analysis->durationSamples;
            auto analysis = mix::test::music("", tempo, "8A", kind, int((double(length) / rate - 0.24) * tempo / 60));
            analysis.durationSamples = length;
            tune = {tempo, std::make_shared<media::AudioAnalysis>(std::move(analysis)), true};
        }
        knowsBeat = true;
        analyzed();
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
    void did(Order after, const Id &moved = {})
    {
        steps.resize(++step);
        steps.push_back(std::move(after));
        movedBy.resize(step);
        movedBy.push_back(moved);
    }

    // Songs from the start of the queue that the app keeps in place when ordering or drawing.
    std::size_t keptByOrder(const ProjectSnapshot &project, const room::Timeline &mix) const
    {
        if (mix.songs.empty() || (clock.now.state == Transport::State::stopped && clock.now.sample == 0))
            return 0;
        const auto now = clock.now.sample;
        const auto current = std::max<std::size_t>(room::songsUntil(mix, now), 1) - 1;
        const auto settled = room::settledSongs(mix, room::momentAt(now, playing(), rate));
        const auto last = std::max(settled, current + 1) - 1;
        const auto place = std::ranges::find(project.queue, mix.songs[last].entryId, &QueueEntry::id);
        REQUIRE(place != project.queue.end());
        auto keep = std::size_t(place - project.queue.begin()) + 1;
        if (last == current && current + 1 < mix.songs.size() &&
            double(room::changeStart(mix, current + 1) - now) / rate < 30.0 && keep < project.queue.size())
            ++keep;
        return keep;
    }

    // Playing, held and fixed songs keep their places when the queue is drawn or a song enters a drawn place.
    void checkKeptAndFixed(const ProjectSnapshot &before, const room::Timeline &mixBefore, const ProjectSnapshot &after,
                           bool allRead) const
    {
        if (allRead)
        {
            const auto keep = keptByOrder(before, mixBefore);
            for (std::size_t i = 0; i < keep; ++i)
                REQUIRE(after.queue[i].id == before.queue[i].id);
            for (std::size_t i = 0; i < before.queue.size(); ++i)
                if (before.queue[i].fixed)
                {
                    REQUIRE(after.queue[i].id == before.queue[i].id);
                    REQUIRE(after.queue[i].fixed);
                }
            REQUIRE(std::ranges::count_if(after.queue, &QueueEntry::fixed) ==
                    std::ranges::count_if(before.queue, &QueueEntry::fixed));
            return;
        }
        if (mixBefore.songs.empty() || (clock.now.state == Transport::State::stopped && clock.now.sample == 0))
            return;
        const auto now = clock.now.sample;
        const auto current = std::max<std::size_t>(room::songsUntil(mixBefore, now), 1) - 1;
        const auto settled = room::settledSongs(mixBefore, room::momentAt(now, playing(), rate));
        const auto last = std::max(settled, current + 1) - 1;
        std::size_t prevAfter = 0;
        for (std::size_t k = 0; k <= last; ++k)
        {
            const auto &id = mixBefore.songs[k].entryId;
            const auto beforePos =
                std::size_t(std::ranges::find(before.queue, id, &QueueEntry::id) - before.queue.begin());
            const auto afterIt = std::ranges::find(after.queue, id, &QueueEntry::id);
            REQUIRE(afterIt != after.queue.end());
            const auto afterPos = std::size_t(afterIt - after.queue.begin());
            REQUIRE(afterPos <= beforePos);
            if (k > 0)
                REQUIRE(afterPos > prevAfter);
            prevAfter = afterPos;
        }
    }

    // Where the history leads when the person did `moved` on the way: these songs, the ones that come back and the ones
    // with a place of their own go to the place of the history, and all the others stay as they are on the screen.
    Order expectedAfter(const ProjectSnapshot &proposed, const Order &shown, const std::set<Id> &moved,
                        const Order &settled, bool isDrawn) const
    {
        auto history = proposed.queue;
        for (const auto &entry : proposed.queue)
            if (broken.contains(entry.id))
            {
                if (proposed.queueShuffle)
                {
                    const auto last = settled.empty() ? Id{} : settled.back();
                    const auto place = std::ranges::find(history, last, &QueueEntry::id);
                    const auto front = place == history.end() ? 0 : std::size_t(place - history.begin()) + 1;
                    history = room::withoutInserted(std::move(history), front, entry.id);
                }
                else
                    std::erase(history, entry);
            }
        const auto has = [](const Order &songs, const Id &id) { return std::ranges::find(songs, id) != songs.end(); };
        Order all, front;
        std::set<Id> placed;
        for (const auto &entry : history)
        {
            all.push_back(entry.id);
            if (isDrawn || entry.fixed || moved.contains(entry.id) || !has(shown, entry.id))
                placed.insert(entry.id);
        }
        // One that the person moved also stays where it is heard when only the ones that it passed, because they were
        // not read, are on its other side.
        const auto isElsewhere = [&](const Id &id) {
            const auto isBefore = [&](const Order &songs, const Id &other) {
                return std::ranges::find(songs, other) < std::ranges::find(songs, id);
            };
            return std::ranges::any_of(all, [&](const Id &other) {
                return has(shown, other) && !passed.contains({other, id}) &&
                       isBefore(all, other) != isBefore(shown, other);
            });
        };
        for (const auto &id : settled)
            if (has(all, id) && (!moved.contains(id) || !isElsewhere(id)))
                front.push_back(id);
        // Every place of the history has its song or is free, and the free ones are filled in the order of the screen.
        std::vector<Id> places(all.size());
        std::ranges::copy(front, places.begin());
        for (std::size_t i = 0; i < all.size(); ++i)
            if (placed.contains(all[i]) && !has(front, all[i]))
            {
                auto place = std::max(i, front.size());
                while (!places[place].empty())
                    ++place;
                places[place] = all[i];
            }
        auto place = places.begin();
        for (const auto &id : shown)
            if (has(all, id) && !has(places, id))
            {
                place = std::find(place, places.end(), Id{});
                *place = id;
            }
        return places;
    }

    using Starts = std::vector<std::pair<std::int64_t, Id>>;
    // Where the change into each song starts. In a Fade the one before it falls first.
    Starts changes() const
    {
        const auto mix = room::readTimeline(bus.snapshot());
        Starts songs;
        for (std::size_t i = 0; i < mix.songs.size(); ++i)
            songs.emplace_back(room::changeStart(mix, i), mix.songs[i].entryId);
        return songs;
    }

    // The same songs in the same order, except for the ones that were not read in time. `songs` is the mix that has the
    // order `now`.
    bool agrees(const Order &now, const Order &expected, const Starts &songs, bool recordPassed = true)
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
        if (recordPassed)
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
            update();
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
            update();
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
            paths.push_back(std::to_string((onBeat ? std::array{0, 1, 9, 30, 40, 40, 50, 60}
                                                   : std::array{0, 1, 2, 5, 9, 20, 40, 60})[std::size_t(pick(8))]) +
                            "-" + std::to_string(++files));
        const auto before = bus.snapshot();
        const auto mixBefore = room::readTimeline(before);
        const bool allRead = !isReading();
        std::vector<Order> addedSteps;
        const auto token = bus.addObserver([&](const ChangeEvent &) { addedSteps.push_back(order()); });
        room->add(paths);
        bus.removeObserver(token);
        const auto after = bus.snapshot();
        REQUIRE(after.queue.size() == before.queue.size() + paths.size());
        REQUIRE(addedSteps.size() == paths.size());
        if (!before.queueShuffle)
        {
            Order expected;
            for (const auto &entry : before.queue)
                expected.push_back(entry.id);
            for (std::size_t i = before.queue.size(); i < after.queue.size(); ++i)
            {
                expected.push_back(after.queue[i].id);
                REQUIRE(addedSteps[i - before.queue.size()] == expected);
            }
        }
        else
            checkKeptAndFixed(before, mixBefore, after, allRead);
        // One step for each song, in the project before it is read.
        for (auto &stepOrder : addedSteps)
            did(std::move(stepOrder));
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
        expected.insert(expected.begin(), before.begin(), before.end() - std::ptrdiff_t(expected.size()));
        const auto error = room->move(song.song.id, after);
        if (error)
        {
            REQUIRE((song.blocked || state.queue[place].blocked));
            REQUIRE(order() == before);
            return;
        }
        REQUIRE_FALSE(song.blocked);
        // A song in the new place may have to enter so soon that the ones that were not read let it pass.
        REQUIRE(agrees(order(), expected, changes()));
        if (order() != before)
            did(order(), song.song.id);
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

    // A song that played goes back to the queue, at the end or right after another one.
    void requeue()
    {
        const auto state = room->state();
        if (state.played.empty())
            return;
        const auto &song = state.played[std::size_t(pick(int(state.played.size())))];
        const auto project = bus.snapshot();
        const auto before = order();
        const auto place = std::size_t(pick(int(state.queue.size()) + 1));
        const bool atEnd = state.queue.empty() || pick(2);
        const auto after = atEnd        ? std::nullopt
                           : place == 0 ? std::optional((state.playback->mix ? state.playback->mix->to : //
                                                             state.playback->song)
                                                            .id)
                                        : std::optional(state.queue[place - 1].song.id);
        const bool isBlocked = !atEnd && place < state.queue.size() && state.queue[place].blocked;
        const auto error = room->requeueSong(song.id, after);
        INFO("requeue: " << (error ? error->message : "done"));
        REQUIRE(error.has_value() == isBlocked);
        if (error)
        {
            REQUIRE(bus.snapshot() == project);
            return;
        }
        const auto queue = bus.snapshot().queue;
        const auto added = std::ranges::find(queue, song.id, &QueueEntry::replacesEntryId);
        REQUIRE(added != queue.end());
        REQUIRE(std::ranges::find(before, added->id) == before.end());
        if (project.queueShuffle && atEnd)
        {
            auto expected = before;
            expected.push_back(added->id);
            REQUIRE(std::ranges::is_permutation(order(), expected));
            REQUIRE_FALSE(added->fixed);
            checkKeptAndFixed(project, room::readTimeline(project), bus.snapshot(), !isReading());
        }
        else
        {
            auto expected = before;
            expected.insert(expected.end() - std::ptrdiff_t(atEnd ? 0 : state.queue.size() - place), added->id);
            REQUIRE(agrees(order(), expected, changes()));
        }
        did(order());
        ++requeued;
    }

    void toggleShuffle()
    {
        const auto before = bus.snapshot();
        const auto mixBefore = room::readTimeline(before);
        const bool allRead = !isReading();
        const bool on = !before.queueShuffle;
        // Asking for the mode that is already there is no edit.
        if (pick(5) == 0)
        {
            const auto revision = bus.revision();
            REQUIRE_FALSE(room->setShuffle(before.queueShuffle));
            REQUIRE(bus.revision() == revision);
        }
        const auto revision = bus.revision();
        REQUIRE_FALSE(room->setShuffle(on));
        const auto after = bus.snapshot();
        REQUIRE(bus.revision() != revision);
        REQUIRE(bus.canUndo());
        REQUIRE(after.queueShuffle == on);
        REQUIRE(room->state().shuffle == on);
        if (on)
            REQUIRE_FALSE(room->state().automaticOrder);
        REQUIRE(after.queue.size() == before.queue.size());
        REQUIRE(std::ranges::is_permutation(before.queue, after.queue, {}, &QueueEntry::id, &QueueEntry::id));
        if (on)
            checkKeptAndFixed(before, mixBefore, after, allRead);
        else if (allRead)
            REQUIRE(std::ranges::equal(before.queue, after.queue, {}, &QueueEntry::id, &QueueEntry::id));
        Order mountedInQueue;
        for (const auto &entry : after.queue)
            if (entry.clipId)
                mountedInQueue.push_back(entry.id);
        REQUIRE(mixed() == mountedInQueue);
        did(order());
        if (on)
            everShuffled = true;
        ++shuffled;
    }

    void travel(bool back)
    {
        const auto blocked = back ? room->state().blocked.undo : room->state().blocked.redo;
        const auto project = bus.snapshot();
        const auto before = order();
        const auto mix = room::readTimeline(project);
        Order settled;
        for (std::size_t i = 0; i < room::settledSongs(mix, room::momentAt(clock.now.sample, playing(), rate)); ++i)
            // Paused at its start, nobody heard it yet.
            if (playing() || clock.now.sample > mix.songs[i].start)
                settled.push_back(mix.songs[i].entryId);
        // Where each step on the way leads.
        struct Expected
        {
            Order order;
            bool shuffle = false;
        };
        std::vector<Expected> expected;
        std::set<Id> moved;
        auto to = step;
        const auto review = [&](const auto &current, const auto &proposed) {
            REQUIRE(to != (back ? 0 : steps.size() - 1));
            if (const auto &song = movedBy[back ? to : to + 1]; !song.empty())
                moved.insert(song);
            to += back ? std::size_t(-1) : 1;
            const bool isDrawn = proposed.queueShuffle || current.queueShuffle;
            expected.push_back({expectedAfter(proposed, before, moved, settled, isDrawn), proposed.queueShuffle});
            REQUIRE(std::ranges::is_permutation(expected.back().order, steps[to]));
            return room->review(current, proposed);
        };
        const auto result = back ? bus.undo(review) : bus.redo(review);
        INFO((back ? "undo, " : "redo, ") << blocked.value_or("free"));
        REQUIRE(result.ok == !blocked);
        if (!result.ok)
        {
            REQUIRE(bus.snapshot() == project);
            // With the sound paused, the only reason is that there is nothing left to take back or to bring back.
            if (!playing())
            {
                REQUIRE(to == (back ? 0 : steps.size() - 1));
                const auto currentChanges = changes();
                for (const auto &item : expected)
                {
                    REQUIRE(item.shuffle == project.queueShuffle);
                    // After shuffle has run, an unread song drawn before a read one may already have been passed; a
                    // step that only puts that unread song back ahead changes nothing on screen and is skipped.
                    if (everShuffled)
                        REQUIRE(agrees(before, item.order, currentChanges, false));
                    else
                        REQUIRE(item.order == before);
                }
            }
            ++refused;
            return;
        }
        const auto after = order();
        const bool afterShuffle = bus.snapshot().queueShuffle;
        // The person always sees something change. What was only about a file that did not open is skipped.
        REQUIRE((after != before || afterShuffle != project.queueShuffle));
        const auto currentChanges = changes();
        for (std::size_t i = 0; i + 1 < expected.size(); ++i)
        {
            REQUIRE(expected[i].shuffle == project.queueShuffle);
            // After shuffle has run, unread songs may have been drawn ahead of a read song that then played and passed
            // them; undoing a move of that playing song leaves the screen unchanged (so the step is skipped).
            if (everShuffled)
                REQUIRE(agrees(before, expected[i].order, currentChanges, false));
            else
                REQUIRE(expected[i].order == before);
        }
        REQUIRE(afterShuffle == expected.back().shuffle);
        REQUIRE(agrees(after, expected.back().order, currentChanges));
        if (playing())
        {
            REQUIRE(after.size() >= settled.size());
            for (std::size_t i = 0; i < settled.size(); ++i)
                REQUIRE(after[i] == settled[i]);
        }
        step = to;
        steps[step] = after;
        ++undone;
        if (afterShuffle != project.queueShuffle)
            ++undoneShuffle;
    }

    // What the bar of the song offers: nothing during a change or just before one, and then up to 5 s before the end.
    void jump()
    {
        const auto before = room->state();
        if (!before.playback || before.playback->mix || (!before.queue.empty() && before.queue.front().blocked))
            return;
        const auto [start, end] = std::pair{before.playback->startSample, before.playback->endSample};
        const auto last = std::max(start, std::min(end - 5 * rate, before.playback->changeSample - 2 * rate));
        clock.now.sample = std::uniform_int_distribution(start, last)(random);
        ++jumps;
        // At the start of a song, the one before it is still leaving.
        const auto after = room->state().playback;
        REQUIRE((after->mix ? after->mix->to.id : after->song.id) == before.playback->song.id);
    }

    // Next, or any song of the queue, at once or on the next bar.
    void change()
    {
        update();
        const auto state = room->state();
        const bool byName = pick(2) && !state.queue.empty();
        const auto how = pick(2) ? room::SongChange::Cut : room::SongChange::Transition;
        const auto place = std::size_t(byName ? pick(int(state.queue.size())) : 0);
        const auto &blocked = byName ? state.queue[place].playBlocked : state.blocked.next;
        const auto project = bus.snapshot();
        const auto before = order();
        const auto mix = room::readTimeline(project).songs;
        const auto now = clock.now.sample;
        const bool wasPlaying = playing(), couldRedo = bus.canRedo();
        const auto id = byName ? state.queue[place].song.id : Id{};
        const auto error = byName ? room->playSong(id, how) : room->next(how);
        INFO((byName ? "by name" : "next")
             << (how == room::SongChange::Cut ? ", cut: " : ": ") << blocked.value_or("free"));
        REQUIRE(error.has_value() == blocked.has_value());
        if (error)
        {
            REQUIRE(bus.snapshot() == project);
            return;
        }
        REQUIRE(playing());
        const auto current = std::max<std::size_t>(room::songsUntil(room::readTimeline(project), now), 1) - 1;
        const auto &leaving = mix[current];
        // Nobody heard the one that would play first, so it stays in the queue.
        const bool isFirst = byName && !wasPlaying && now <= leaving.start;
        const auto wanted = byName ? id : mix[current + 1].entryId;
        const bool isStep = isFirst || wanted != mix[current + 1].entryId;
        auto expected = before;
        if (isStep)
        {
            std::erase(expected, wanted);
            expected.insert(std::ranges::find(expected, leaving.entryId) + (isFirst ? 0 : 1), wanted);
        }
        // The songs that were not read in time let the next ones pass.
        REQUIRE(agrees(order(), expected, changes()));
        // Next is not an edit, so what was undone can still come again.
        REQUIRE(bus.canRedo() == (couldRedo && !isStep));
        if (isStep)
        {
            did(order(), wanted);
            ++chosen;
        }
        if (!isFirst)
            skipped[leaving.entryId] = now - leaving.start;

        const auto songs = room::readTimeline(bus.snapshot()).songs;
        const auto &entering = songs[isFirst ? current : current + 1];
        REQUIRE(entering.entryId == wanted);
        if (how == room::SongChange::Transition && !isFirst)
        {
            // Not before the edit can be heard, nor later than the next bar of the slowest song.
            REQUIRE(clock.now.sample == now);
            REQUIRE(entering.start - now < 8 * rate);
            REQUIRE(room->state().blocked.next);
            return;
        }
        ++cuts;
        REQUIRE(clock.now.sample == entering.start);
        REQUIRE(room->state().playback->song.id == wanted);
        REQUIRE(entering.clip.speed == 1);
        REQUIRE(entering.clip.sourceOffsetSamples == firstSoundOf(entering.fileSamples / rate));
        REQUIRE(levels(bus.snapshot(), entering.start) == std::map<Id, double>{{entering.clip.id, 1}});
        // The song after it changes with it like with any other, however short it is.
        if (const auto next = songs.begin() + (&entering - songs.data()) + 1; next != songs.end() && !onBeat)
            REQUIRE(entering.end - next->start == std::min<std::int64_t>({3 * rate, (entering.end - entering.start) / 2,
                                                                          (next->end - next->start) / 2}));
        // Until the jump, the song that plays goes on as it was.
        REQUIRE(entering.start - now < rate / 2);
        for (int i = 0; i < 5 && wasPlaying; ++i)
        {
            const auto sample = now + pick(rate * 39 / 100);
            REQUIRE(levels(bus.snapshot(), sample) == levels(project, sample));
        }
    }

    void act()
    {
        switch (pick(withShuffle ? 18 : 17))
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
        case 9:
        case 14:
        case 15:
            change();
            break;
        case 10: {
            const auto blocked = room->state().blocked.play;
            const auto now = clock.now.sample;
            REQUIRE(room->play().has_value() == blocked.has_value());
            // From the start again, a song that had arrived too late has time to enter without a hole.
            if (clock.now.sample < now)
                update();
            break;
        }
        case 11:
            REQUIRE_FALSE(room->pause());
            break;
        case 12:
        case 13:
            jump();
            break;
        case 16:
            requeue();
            break;
        case 17:
            toggleShuffle();
            break;
        }
    }

    // The project and the screen say the same thing: what was heard, what plays, and then what the queue shows.
    void checkQueue(bool isUpdated) const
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
        const auto started = room::songsUntil(room::readTimeline(bus.snapshot()), clock.now.sample);
        // A song that is in the queue again is no longer among the ones that played (#285).
        auto shown = order();
        const auto playedBefore = started - (state.playback ? state.playback->mix ? 2 : 1 : 0);
        const std::set<Id> played(shown.begin(), shown.begin() + std::ptrdiff_t(playedBefore));
        std::size_t hidden = 0;
        for (const auto &entry : bus.snapshot().queue)
            if (entry.replacesEntryId && played.contains(*entry.replacesEntryId))
                hidden += std::erase(shown, *entry.replacesEntryId);
        REQUIRE(seen.size() + hidden == started);
        // What already played is not heard any more, but for the last instants of its change.
        const auto project = bus.snapshot();
        REQUIRE(state.shuffle == project.queueShuffle);
        if (project.queueShuffle)
            REQUIRE_FALSE(state.automaticOrder);
        std::set<Id> uniqueIds;
        Order mountedInQueue;
        for (const auto &entry : project.queue)
        {
            REQUIRE(uniqueIds.insert(entry.id).second);
            if (entry.clipId)
                mountedInQueue.push_back(entry.id);
        }
        if (isUpdated)
            REQUIRE(mixed() == mountedInQueue);
        const auto heard = levels(project, clock.now.sample);
        for (std::size_t i = 0; i < playedBefore; ++i)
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
            const auto entry = std::ranges::find(project.queue, queued.song.id, &QueueEntry::id);
            REQUIRE(entry != project.queue.end());
            const auto place = std::ranges::find(songs, queued.song.id, &decltype(songs)::value_type::second);
            const bool isRead = entry->mediaId.has_value();
            REQUIRE(queued.ready == (mixedAhead ? isRead : place != songs.end()));
            if (isRead && place == songs.end())
                ++unmountedRead;
            seen.push_back(queued.song.id);
        }
        // Before the first Play, add() under shuffle may draw an unread song before the first read one until update().
        if (isUpdated || !project.queueShuffle || clock.now.state != Transport::State::stopped || clock.now.sample != 0)
            REQUIRE(seen == shown);
        else
            REQUIRE(std::ranges::is_permutation(seen, shown));
    }

    // A song only ends before its file because of Next, and only after the point where it was pressed, or because the
    // change on the beat ends before it.
    void checkEnds() const
    {
        const auto project = bus.snapshot();
        for (const auto &[start, id] : starts())
        {
            const auto entry = std::ranges::find(project.queue, id, &QueueEntry::id);
            const auto media = std::ranges::find(project.media, *entry->mediaId, &MediaItem::id);
            for (const auto &track : project.tracks)
                if (const auto &clip = track.clips[0];
                    clip.id == entry->clipId &&
                    clip.sourceOffsetSamples + clip.lengthSamples != media->durationSamples &&
                    !(onBeat && std::ranges::any_of(project.transitions, [&](const Transition &record) {
                          return record.fromClipId == clip.id || record.toClipId == clip.id;
                      })))
                    REQUIRE((skipped.contains(id) && clock.now.sample >= start + skipped.at(id)));
        }
    }

    // Where a song falls alone because no other one was read in time: from the start of the fall to the end of the
    // song, even if a file arrived and the next one already enters over it.
    std::vector<std::pair<std::int64_t, std::int64_t>> checkFalls(bool isUpdated)
    {
        std::vector<std::pair<std::int64_t, std::int64_t>> falls;
        const auto songs = room::readTimeline(bus.snapshot()).songs;
        for (std::size_t i = 0; i < songs.size(); ++i)
        {
            const auto &[clip, start, end] = std::tie(songs[i].clip, songs[i].start, songs[i].end);
            const bool isLast = i + 1 == songs.size();
            const auto length = effectiveFades(clip, rate, bpm).outSamples;
            const auto usual = std::min<std::int64_t>(3 * rate, (end - start) / 2);
            // While nothing about its end is decided, the last song falls if others are being read, and only then.
            if (isUpdated && isLast && end - usual > editable())
                REQUIRE(std::abs(length - (isReading() ? usual : 0)) <= 1);
            if (length == 0 || (!isLast && songs[i + 1].start <= end - length + 1))
                continue;
            REQUIRE(length <= usual + 1);
            falls.emplace_back(end - length, end);
            ++fallen;
        }
        return falls;
    }

    // What will be heard has no hole and no cut: the songs always add up to one, but for a song that falls alone.
    void checkFuture(bool isUpdated)
    {
        const auto falls = checkFalls(isUpdated);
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
            if (std::ranges::any_of(falls,
                                    [&](const auto &fall) { return sample >= fall.first && sample < fall.second; }))
                REQUIRE(sum < 1.001);
            else if (!onBeat)
                REQUIRE(std::abs(sum - 1) < 0.001);
            else
                // A Fade goes down a little in the middle.
                REQUIRE((sum > 0.4 && sum < 2.001));
        }
    }

    // Time goes by like in the app, which looks at it about ten times per second.
    void listen(std::int64_t samples)
    {
        for (; samples > 0; samples -= rate / 10)
        {
            const auto from = room::songsUntil(room::readTimeline(bus.snapshot()), clock.now.sample);
            clock.now.sample += std::min<std::int64_t>(samples, rate / 10);
            const auto songs = room::readTimeline(bus.snapshot());
            for (auto i = from; i < room::songsUntil(songs, clock.now.sample); ++i)
            {
                const auto &clip = songs.songs[i].clip;
                REQUIRE((clip.speed == 1 || ready.contains({clip.mediaId, clip.speed})));
                entered += i > 0;
            }
            if (pick(4) == 0)
                prepare();
            update();
        }
    }
    // One more file at another speed, or one more analysis.
    void prepare()
    {
        std::vector<std::pair<Id, double>> wanted;
        for (const auto &song : room::readTimeline(bus.snapshot()).songs)
            if (const auto file = std::pair(song.clip.mediaId, song.clip.speed); file.second != 1)
                wanted.push_back(file);
        if (!wanted.empty() && pick(2))
            ready.insert(wanted[std::size_t(pick(int(wanted.size())))]);
        if (const auto tune = std::ranges::find_if(tunes, [](const auto &each) { return !each.second.known; });
            tune != tunes.end() && pick(2))
        {
            tune->second.known = true;
            analyzed();
        }
    }
    // Until nothing changes any more. Then the same news again changes nothing, and neither does opening this project
    // in a new Sala, which remembers nothing.
    void checkRest()
    {
        const auto rest = [&](const std::function<void()> &look) {
            auto last = bus.revision();
            for (int still = 0, i = 0; still < 12; ++i)
            {
                REQUIRE(i < 60);
                look();
                still = std::exchange(last, bus.revision()) == bus.revision() ? still + 1 : 0;
            }
        };
        if (isReading() && pick(2))
            return;
        while (isReading())
            finishReading();
        rest([&] { update(); });
        const auto revision = bus.revision();
        checkBeats();
        analyzed();
        rest([&] { update(); });
        REQUIRE(bus.revision() == revision);
        if (!skipped.empty())
            return;
        room::Room other(bus, *jobs, clock, analyses, [] {}, std::function<void()>{}, rhythm(), ordering(), mixedAhead);
        JobStatus done;
        done.kind = JobKind::AnalyzeMedia;
        done.state = JobState::Done;
        other.jobChanged(done);
        rest([&] {
            for (const auto &work : std::exchange(calculations, {}))
                work();
            other.update();
        });
        REQUIRE(bus.revision() == revision);
    }
    // While two songs play together, their beats do too. mix/ measures them where the analysis marks them, in steps of
    // 20 ms.
    void checkBeats()
    {
        const auto songs = room::readTimeline(bus.snapshot()).songs;
        for (std::size_t i = 1; i < songs.size(); ++i)
        {
            const auto &from = songs[i - 1], &to = songs[i];
            const auto &record = from.transition;
            faded += record && record->type == TransitionType::Fade;
            if (!record || record->type != TransitionType::BassSwap)
                continue;
            ++aligned;
            const auto place = [&](const room::PlacedSong &song, int number) {
                const auto mark = std::round(mix::test::beatSecond(number, tunes.at(song.clip.mediaId).bpm) * 50) / 50;
                return double(song.start - heardRange(song.clip).start) / rate + mark / song.clip.speed;
            };
            // The beat where the song that leaves ends is already silent.
            const auto end = double(from.end) / rate - 0.1;
            for (int beat = 0; beat < 200; ++beat)
                if (const auto at = place(to, beat); at >= double(to.start) / rate && at < end)
                {
                    double nearest = 1;
                    for (int other = 0; other < 200; ++other)
                        nearest = std::min(nearest, std::abs(place(from, other) - at));
                    REQUIRE(nearest * 1000 < mix::kMaxBeatErrorMs + 0.1);
                }
        }
    }

    void run(int actions)
    {
        // In some sessions the person does many things during one song, and in others almost everything was heard.
        const auto pace = std::array<std::int64_t, 4>{rate / 5, rate, 3 * rate, 10 * rate}[std::size_t(pick(4))];
        // Enough songs for many changes on the beat, whatever comes next.
        if (onBeat)
            add(8);
        for (int i = 0; i < actions; ++i)
        {
            const auto before = bus.snapshot();
            const auto now = clock.now;
            const auto safe = editable();
            const bool wasPlaying = playing();
            mixedBefore = mixed();
            INFO("action " << i);
            act();
            checkQueue(false);
            const auto after = bus.snapshot();
            // While it plays, no edit touches what is heard or about to be heard. A song that arrives when the last one
            // is ending may only fill the silence after it.
            // Without its file, the next song would be silent, so it changes at any time.
            const bool isSilent = std::ranges::any_of(before.tracks, [&](const Track &track) {
                const auto &clip = track.clips[0];
                return clip.speed != 1 && !ready.contains({clip.mediaId, clip.speed}) &&
                       startSample(clip.startBeat, rate, bpm) < double(safe + rate);
            });
            if (wasPlaying && now.sample == clock.now.sample && after != before && !isSilent)
                for (int k = 0; k < 20; ++k)
                {
                    const auto sample = std::uniform_int_distribution<std::int64_t>(0, safe - 1)(random);
                    INFO("sample " << sample << ", now " << now.sample);
                    const auto heard = levels(before, sample);
                    if (!heard.empty() || sample < now.sample)
                        REQUIRE(heard == levels(after, sample));
                }
            checkFuture(false);
            const auto time = playing() ? std::uniform_int_distribution<std::int64_t>(0, pace)(random) : 0;
            if (onBeat)
            {
                prepare();
                listen(time);
            }
            else
                clock.now.sample += time;
            update();
            if (onBeat && pick(3) == 0)
                checkRest();
            checkFuture(true);
            checkQueue(true);
            checkEnds();
            REQUIRE(agrees(order(), steps.at(step), changes()));
        }
        if (!onBeat)
            return;
        // And then only listens for a while.
        clock.now.state = Transport::State::playing;
        for (int i = 0; i < 4; ++i)
        {
            listen(15 * rate);
            checkFuture(true);
            checkEnds();
        }
    }
};

TEST_CASE("Nothing that a person does cuts the sound, and each undo takes back one thing", "[random]")
{
    int undone = 0, refused = 0, jumps = 0, cuts = 0, chosen = 0, fallen = 0, requeued = 0, shuffled = 0,
        undoneShuffle = 0;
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
        cuts += session.cuts;
        chosen += session.chosen;
        fallen += session.fallen;
        requeued += session.requeued;
        shuffled += session.shuffled;
        undoneShuffle += session.undoneShuffle;
    }
    INFO(undone << " " << refused << " " << jumps << " " << cuts << " " << chosen << " " << fallen << " " << requeued
                << " " << shuffled << " " << undoneShuffle);
    // The sequences really go through the history and along the songs.
    REQUIRE(undone > 100);
    REQUIRE(refused > 20);
    REQUIRE(jumps > 100);
    REQUIRE(cuts > 20);
    REQUIRE(chosen > 10);
    REQUIRE(fallen > 100);
    REQUIRE(requeued > 20);
    REQUIRE(shuffled > 50);
    REQUIRE(undoneShuffle > 10);
}

TEST_CASE("The same with changes on the beat, whose analyses and files come at any time", "[randomBeat]")
{
    int undone = 0, aligned = 0, faded = 0, entered = 0, shuffled = 0;
    const auto first = juce::SystemStats::getEnvironmentVariable("DEEJAI_ROOM_SEED", "1").getIntValue();
    for (auto seed = unsigned(first); seed < unsigned(first) + 4; ++seed)
    {
        INFO("seed " << seed);
        Session session(seed, true);
        session.run(40);
        undone += session.undone;
        aligned += session.aligned;
        faded += session.faded;
        entered += session.entered;
        shuffled += session.shuffled;
    }
    INFO(undone << " " << aligned << " " << faded << " " << entered << " " << shuffled);
    // Far below what usually happens, because the ids are random and no two runs are the same.
    REQUIRE(undone > 5);
    REQUIRE(aligned > 10);
    REQUIRE(faded > 0);
    REQUIRE(entered > 0);
    REQUIRE(shuffled > 2);
}

TEST_CASE("The same with the app choosing the order of the queue", "[randomOrder]")
{
    int undone = 0, arranged = 0, entered = 0, shuffled = 0;
    const auto first = juce::SystemStats::getEnvironmentVariable("DEEJAI_ROOM_SEED", "1").getIntValue();
    for (auto seed = unsigned(first); seed < unsigned(first) + 4; ++seed)
    {
        INFO("seed " << seed);
        Session session(seed, true, true);
        session.run(40);
        undone += session.undone;
        arranged += session.arranged;
        entered += session.entered;
        shuffled += session.shuffled;
    }
    INFO(undone << " " << arranged << " " << entered << " " << shuffled);
    REQUIRE(undone > 5);
    REQUIRE(arranged > 5);
    REQUIRE(entered > 0);
    REQUIRE(shuffled > 2);
}

TEST_CASE("The same with only 3 songs ahead kept in the mix", "[randomWindow]")
{
    int undone = 0, cuts = 0, unmountedRead = 0, shuffled = 0;
    const auto first = juce::SystemStats::getEnvironmentVariable("DEEJAI_ROOM_SEED", "1").getIntValue();
    for (auto seed = unsigned(first); seed < unsigned(first) + 8; ++seed)
    {
        INFO("seed " << seed);
        Session session(seed, false, false, 3);
        session.run(60);
        undone += session.undone;
        cuts += session.cuts;
        unmountedRead += session.unmountedRead;
        shuffled += session.shuffled;
    }
    INFO(undone << " " << cuts << " " << unmountedRead << " " << shuffled);
    REQUIRE(undone > 5);
    REQUIRE(cuts > 0);
    REQUIRE(unmountedRead > 0);
    REQUIRE(shuffled > 5);
}

TEST_CASE("The same with beat, automatic order and only 3 songs ahead kept in the mix", "[randomWindowOrder]")
{
    int undone = 0, arranged = 0, unmountedRead = 0;
    const auto first = juce::SystemStats::getEnvironmentVariable("DEEJAI_ROOM_SEED", "1").getIntValue();
    for (auto seed = unsigned(first); seed < unsigned(first) + 3; ++seed)
    {
        INFO("seed " << seed);
        // Shuffle stays off here until #423 and #426 (mixedAhead + checkRest/looksTheSame) are fixed.
        Session session(seed, true, true, 3, false);
        session.run(40);
        undone += session.undone;
        arranged += session.arranged;
        unmountedRead += session.unmountedRead;
    }
    INFO(undone << " " << arranged << " " << unmountedRead);
    REQUIRE(undone > 2);
    REQUIRE(arranged > 2);
    REQUIRE(unmountedRead > 0);
}

TEST_CASE("Undo skips an unreadable file even after a read song outside the window was mounted", "[.][windowUndo]")
{
    Session session(1, false, false, 3, false);
    session.readAll(5, "60");
    REQUIRE(session.starts().size() == 4);
    // Playing into the second song mounts the fifth one; seeking back keeps it mounted.
    const auto firstEnd = room::readTimeline(session.bus.snapshot()).songs[0].end;
    session.clock.now.state = Transport::State::playing;
    session.clock.now.sample = firstEnd + rate / 2;
    session.room->update();
    REQUIRE(session.starts().size() == 5);
    session.clock.now.sample = 5 * rate;
    session.room->update();
    REQUIRE(session.starts().size() == 5);
    // An unreadable file leaves the queue; undo must skip it and remove the fifth song instead of spending a step that
    // only unmounts the fifth song without changing anything visible on screen.
    session.readAll(1, "0");
    REQUIRE(session.order().size() == 5);
    const auto review = [&](const auto &now, const auto &proposed) { return session.room->review(now, proposed); };
    REQUIRE(session.bus.undo(review).ok);
    REQUIRE(session.order().size() == 4);
}

TEST_CASE("The beat of a whole queue is written at once, after the next change", "[rhythm]")
{
    Session session(1, true);
    session.knowsBeat = false;
    session.readAll(12, "60");
    session.learn(mix::test::Beat::Steady);
    // The next change does not wait. The other ten are built a few at a time, but only written when all of them are.
    std::vector<int> written;
    for (int i = 1; i < 9; ++i)
    {
        const auto revision = session.bus.revision();
        session.room->update();
        if (session.bus.revision() != revision)
            written.push_back(i);
    }
    REQUIRE(written == std::vector{1, 3});
    const auto songs = room::readTimeline(session.bus.snapshot()).songs;
    for (std::size_t i = 0; i < 11; ++i)
        REQUIRE(room::isOnBeat(songs[i].transition));
}

TEST_CASE("The analysis of a song that left the queue is not kept, and undo brings its changes back", "[returns]")
{
    Session session(1, true);
    session.readAll(3, "60");
    session.learn(mix::test::Beat::Steady);
    session.room->update();
    const auto songs = [&] { return room::readTimeline(session.bus.snapshot()).songs; };
    const auto planned = songs();
    auto &tune = session.tunes.at(planned[1].clip.mediaId);
    const std::weak_ptr analysis = tune.analysis;
    REQUIRE_FALSE(session.room->remove(planned[1].entryId));
    session.room->update();
    REQUIRE(room::isOnBeat(songs()[0].transition));
    const auto again = std::make_shared<media::AudioAnalysis>(*tune.analysis);
    tune.analysis = again;
    REQUIRE(analysis.expired());
    const auto review = [&](const auto &now, const auto &proposed) { return session.room->review(now, proposed); };
    REQUIRE(session.bus.undo(review).ok);
    session.room->update();
    REQUIRE(songs() == planned);
}

TEST_CASE("Back in an earlier song, the changes after it come on the beat again", "[returns]")
{
    Session session(1, true);
    session.readAll(3, "60");
    session.learn(mix::test::Beat::Steady);
    session.room->update();
    const auto songs = [&] { return room::readTimeline(session.bus.snapshot()).songs; };
    const auto planned = songs();
    for (std::size_t i = 0; i < 2; ++i)
        REQUIRE(room::isOnBeat(planned[i].transition));
    const auto fileOf = [](const room::PlacedSong &song) { return std::pair(song.clip.mediaId, song.clip.speed); };
    session.ready.insert(fileOf(planned[1]));
    // One second before the last change its file is not there.
    session.clock.now.state = Transport::State::playing;
    session.clock.now.sample = planned[2].start - rate;
    session.room->update();
    REQUIRE_FALSE(room::isOnBeat(songs()[1].transition));
    session.ready.insert(fileOf(planned[2]));
    session.clock.now.sample = planned[0].start + 10 * rate;
    session.room->update();
    REQUIRE(songs() == planned);
}

TEST_CASE("No undo is spent on what only the app knows about a change", "[travels]")
{
    const auto kind = GENERATE(mix::test::Beat::Steady, mix::test::Beat::None);
    INFO("beat " << int(kind));
    Session session(1, true);
    session.knowsBeat = false;
    session.readAll(3, "60");
    // This one does not open, so there is nothing of it to take back.
    session.readAll(1, "0");
    REQUIRE(session.order().size() == 3);
    const auto revision = session.bus.revision();
    const auto update = [&] {
        for (int i = 0; i < 5; ++i)
            session.room->update();
    };
    session.learn(kind);
    update();
    // Without a beat the change is still the one of 3 s, and the project stays as it was saved.
    REQUIRE((session.bus.revision() == revision) == (kind == mix::test::Beat::None));
    const auto review = [&](const auto &now, const auto &proposed) { return session.room->review(now, proposed); };
    REQUIRE(session.bus.undo(review).ok);
    REQUIRE(session.order().size() == 2);
}

TEST_CASE("Planning 50 or 100 songs on the beat never holds the window for long", "[.][time]")
{
    using Clock = std::chrono::steady_clock;
    const auto count = GENERATE(50, 100);
    Session session(1, true);
    session.readAll(count, "240");
    for (auto &[id, tune] : session.tunes)
        tune.known = true;
    const auto held = [](auto &&action) {
        const auto from = Clock::now();
        action();
        return std::chrono::duration<double, std::milli>(Clock::now() - from).count();
    };
    const auto follow = [&] {
        double longest = 0;
        for (int i = 0; i < 20; ++i)
            longest = std::max(longest, held([&] { session.room->update(); }));
        return longest;
    };
    session.analyzed();
    const auto first = follow();
    // Near the start, so that the speed of all the others changes.
    const auto queue = session.queue();
    const auto asking = held([&] { REQUIRE_FALSE(session.room->move(queue.at(20), std::nullopt)); });
    const auto moved = follow();
    const auto review = [&](const auto &now, const auto &proposed) { return session.room->review(now, proposed); };
    const auto undoing = held([&] { REQUIRE(session.bus.undo(review).ok); });
    const auto undone = follow();
    session.analyzed();
    const auto same = follow();
    WARN(count << " songs. All at once: " << first << " ms in the longest update. Move: " << asking << ", then "
               << moved << ". Undo: " << undoing << ", then " << undone << ". Nothing new: " << same << ".");
}

TEST_CASE("Choosing the order of 100 songs never holds the window for long", "[.][time]")
{
    using Clock = std::chrono::steady_clock;
    Session session(1, true, true);
    session.readAll(100, "240");
    for (auto &[id, tune] : session.tunes)
        tune.known = true;
    const auto arrival = session.order();
    const auto held = [](auto &&action) {
        const auto from = Clock::now();
        action();
        return std::chrono::duration<double, std::milli>(Clock::now() - from).count();
    };
    session.analyzed();
    double calculating = 0, updating = 0;
    for (int i = 0; i < 60; ++i)
    {
        // In the app this part is not in the message thread.
        for (const auto &work : std::exchange(session.calculations, {}))
            calculating = std::max(calculating, held(work));
        updating = std::max(updating, held([&] { session.room->update(); }));
    }
    WARN("Calculation: " << calculating << " ms, outside the message thread. Longest update: " << updating << " ms.");
    REQUIRE(session.order() != arrival);
    CHECK(updating < 200);
}
} // namespace
