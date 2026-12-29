#include "JobManager.h"

#include <algorithm>
#include <atomic>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <chrono>
#include <condition_variable>
#include <future>
#include <initializer_list>
#include <limits>
#include <map>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <thread>
#include <utility>

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#elif defined(__linux__)
#include <sys/resource.h>
#endif

namespace
{
using namespace deejai;
using namespace std::chrono_literals;

// Generous, because it only bounds a failure: nothing waits this long when the code works.
constexpr auto kTimeout = 10s;

JobSuccess success(int steps = 1)
{
    return {SelfTestResult{steps}, {}, {}};
}

JobDefinition job(std::function<JobOutcome(JobContext &)> run, bool editsProject = false)
{
    return {JobKind::SelfTest, editsProject, std::move(run)};
}

// Holds a body at a known point until the test lets it go.
class Gate
{
  public:
    void arriveAndWait()
    {
        arrived_.set_value();
        released_.get_future().wait();
    }
    void waitArrival()
    {
        REQUIRE(arrived_.get_future().wait_for(kTimeout) == std::future_status::ready);
    }
    void release()
    {
        if (!releaseRequested_.exchange(true))
            released_.set_value();
    }

  private:
    std::promise<void> arrived_, released_;
    std::atomic<bool> releaseRequested_{false};
};

// Declared after Fixture, so a failed assertion releases the gates before ~Fixture() waits for the workers.
class ReleaseGates
{
  public:
    explicit ReleaseGates(std::initializer_list<Gate *> gates) : gates_(gates)
    {
    }
    ~ReleaseGates()
    {
        for (Gate *gate : gates_)
            gate->release();
    }
    ReleaseGates(const ReleaseGates &) = delete;
    ReleaseGates &operator=(const ReleaseGates &) = delete;

  private:
    std::vector<Gate *> gates_;
};

struct Fixture
{
    CommandBus bus;
    std::vector<JobStatus> events;
    std::function<void(const JobStatus &)> listener;
    std::function<void()> beforeWake;
    JobManager::Options options;

    std::mutex mutex;
    std::condition_variable woken;
    int wakes = 0;

    std::unique_ptr<JobManager> jobs;

    explicit Fixture(std::size_t workers = 2, std::size_t maxFinished = 50)
    {
        options.workers = workers;
        options.maxFinished = maxFinished;
        options.onChange = [this](const JobStatus &status) {
            events.push_back(status);
            if (listener)
                listener(status);
        };
        options.wake = [this] {
            if (beforeWake)
                beforeWake();
            const std::lock_guard lock(mutex);
            ++wakes;
            woken.notify_all();
        };
        options.prepare = [](const JobRequest &request, const CommandBus &) -> JobManager::Preparation {
            return selfTestJob(std::get<SelfTestJob>(request));
        };
        create();
    }

    void create()
    {
        jobs = std::make_unique<JobManager>(bus, options);
    }

    Id start(JobDefinition definition)
    {
        return std::get<Id>(jobs->start(std::move(definition)));
    }

    JobStatus status(const Id &id) const
    {
        for (const auto &item : jobs->list())
            if (item.id == id)
                return item;
        throw std::runtime_error("Job is not listed");
    }

    // Runs the "message loop" only when woken, so a missing wake-up shows up as a timeout.
    template <class Predicate> void pumpUntil(Predicate done)
    {
        const auto deadline = std::chrono::steady_clock::now() + kTimeout;
        while (!done())
        {
            {
                std::unique_lock lock(mutex);
                REQUIRE(woken.wait_until(lock, deadline, [this] { return wakes > 0; }));
                wakes = 0;
            }
            jobs->pump();
        }
    }

    // Until the body of the job, which counts its starts, really runs. One that is told to stop before that skips it,
    // so being in the state Running is not enough. The body wakes nobody when it starts.
    void waitStart(const Id &id, const std::atomic_int &starts, int count)
    {
        pumpUntil([&] { return status(id).state == JobState::Running; });
        const auto deadline = std::chrono::steady_clock::now() + kTimeout;
        while (starts < count)
        {
            REQUIRE(std::chrono::steady_clock::now() < deadline);
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
    }

    JobStatus finish(const Id &id)
    {
        pumpUntil([&] { return status(id).finished(); });
        return status(id);
    }

    // The contract in one place: one final event per job, the last one, and no gaps in order.
    // The state only goes back when a job whose tryFirst had no answer waits again, which happens `returns` times.
    void checkEvents(const Id &id, int returns = 0) const
    {
        std::vector<JobStatus> own;
        std::copy_if(events.begin(), events.end(), std::back_inserter(own), [&](auto &e) { return e.id == id; });
        REQUIRE_FALSE(own.empty());
        REQUIRE(own.front().state == JobState::Queued);
        REQUIRE(std::count_if(own.begin(), own.end(), [](auto &e) { return e.finished(); }) == 1);
        REQUIRE(own.back().finished());
        REQUIRE_FALSE(own.back().cancellable);
        REQUIRE(own.back().result.has_value() == (own.back().state == JobState::Done));
        REQUIRE(own.back().error.has_value() == (own.back().state == JobState::Failed));
        for (std::size_t i = 1; i < own.size(); ++i)
        {
            REQUIRE(own[i].revision > own[i - 1].revision);
            if (own[i].state < own[i - 1].state)
            {
                REQUIRE(own[i - 1].state == JobState::Running);
                REQUIRE(own[i].state == JobState::Queued);
                --returns;
            }
            REQUIRE(own[i].progress.value_or(0) >= own[i - 1].progress.value_or(0));
            REQUIRE(own[i].cancellable <= own[i - 1].cancellable);
        }
        REQUIRE(returns == 0);
    }
};

TEST_CASE("A job reports progress and its result without occupying the message thread", "[jobs]")
{
    Gate gate;
    std::thread::id worker;
    Fixture f;
    ReleaseGates releaseGates{&gate};
    // Starting returns while the body is still held, which no synchronous run could do.
    const auto id = f.start(job([&](JobContext &context) -> JobOutcome {
        worker = std::this_thread::get_id();
        context.setProgress(0.25);
        gate.arriveAndWait();
        context.setProgress(0.75);
        return success(4);
    }));
    REQUIRE(f.status(id).state == JobState::Queued);
    gate.waitArrival();
    f.pumpUntil([&] { return f.status(id).progress == 0.25; });
    REQUIRE(f.status(id).state == JobState::Running);
    REQUIRE(f.status(id).cancellable);
    gate.release();
    const auto status = f.finish(id);
    REQUIRE(status.state == JobState::Done);
    REQUIRE(status.progress == 1.0);
    REQUIRE(status.result == JobResult{SelfTestResult{4}});
    REQUIRE(worker != std::this_thread::get_id());
    REQUIRE(f.bus.revision() == 0);
    f.checkEvents(id);
}

TEST_CASE("Cancelling stops a running job and one still in the queue", "[jobs]")
{
    Gate gate;
    bool cleaned = false, secondRan = false;
    Fixture f(1);
    ReleaseGates releaseGates{&gate};
    const auto running = f.start(job([&](JobContext &context) -> JobOutcome {
        gate.arriveAndWait();
        // The request came first, so the point of no return is closed.
        if (!context.cancelRequested() || context.enterFinalStage())
            return success();
        cleaned = true;
        return JobCancelled{};
    }));
    const auto queued = f.start(job([&](JobContext &) -> JobOutcome {
        secondRan = true;
        return success();
    }));
    gate.waitArrival();
    REQUIRE(f.jobs->cancel(queued));
    REQUIRE(f.status(queued).state == JobState::Cancelled);
    REQUIRE(f.jobs->cancel(running));
    REQUIRE_FALSE(f.status(running).cancellable);
    REQUIRE_FALSE(f.status(running).finished());
    const auto announced = f.events.size();
    REQUIRE(f.jobs->cancel(running));
    REQUIRE(f.events.size() == announced);
    gate.release();
    REQUIRE(f.finish(running).state == JobState::Cancelled);
    REQUIRE(cleaned);
    REQUIRE_FALSE(secondRan);
    f.checkEvents(running);
    f.checkEvents(queued);

    REQUIRE(f.jobs->cancel(running));
    REQUIRE(f.status(running).state == JobState::Cancelled);
    REQUIRE_FALSE(f.jobs->cancel(generateId()));
}

TEST_CASE("After the point of no return a cancellation changes nothing", "[jobs]")
{
    const bool fails = GENERATE(false, true);
    Gate gate;
    Fixture f;
    ReleaseGates releaseGates{&gate};
    const auto id = f.start(job([&](JobContext &context) -> JobOutcome {
        if (!context.enterFinalStage())
            return JobCancelled{};
        gate.arriveAndWait();
        // A second call must not read the late request as an earlier one.
        if (context.cancelRequested() || !context.enterFinalStage())
            return JobCancelled{};
        if (fails)
            return JobError{ErrorCode::OutOfRange, "job.x", "real failure"};
        return success();
    }));
    gate.waitArrival();
    f.pumpUntil([&] { return !f.status(id).cancellable; });
    REQUIRE(f.jobs->cancel(id));
    gate.release();
    REQUIRE(f.finish(id).state == (fails ? JobState::Failed : JobState::Done));
    f.checkEvents(id);
}

TEST_CASE("A body that ends on its own after a cancellation keeps its real outcome", "[jobs]")
{
    const bool fails = GENERATE(false, true);
    Gate gate;
    Fixture f;
    ReleaseGates releaseGates{&gate};
    const auto id = f.start(job([&](JobContext &) -> JobOutcome {
        gate.arriveAndWait();
        if (fails)
            return JobError{ErrorCode::OutOfRange, "job.x", "real failure"};
        return success();
    }));
    gate.waitArrival();
    REQUIRE(f.jobs->cancel(id));
    gate.release();
    REQUIRE(f.finish(id).state == (fails ? JobState::Failed : JobState::Done));
    f.checkEvents(id);
}

TEST_CASE("Every way to fail ends in a single failed state with its error", "[jobs]")
{
    Fixture f;
    const auto failure = [&](JobDefinition definition) {
        const auto id = f.start(std::move(definition));
        const auto status = f.finish(id);
        REQUIRE(status.state == JobState::Failed);
        f.checkEvents(id);
        return *status.error;
    };
    REQUIRE(failure(job([](JobContext &) -> JobOutcome {
                return JobError{ErrorCode::NotFound, "job.path", "missing"};
            })) == JobError{ErrorCode::NotFound, "job.path", "missing"});
    REQUIRE(failure(job([](JobContext &) -> JobOutcome { throw std::runtime_error("n\xe3o"); })) ==
            JobError{ErrorCode::InternalError, "job", "n?o"});
    REQUIRE(failure(job([](JobContext &) -> JobOutcome { throw 7; })).code == ErrorCode::InternalError);
    REQUIRE(failure(job([](JobContext &) -> JobOutcome { return JobCancelled{}; })).code == ErrorCode::InternalError);

    const auto edit = [](std::string id) {
        return [id](JobContext &) -> JobOutcome {
            return JobSuccess{SelfTestResult{1}, "Edit", {AddTrackCommand{id, "A"}}};
        };
    };
    REQUIRE(failure(job(edit(generateId()))).code == ErrorCode::InternalError);
    REQUIRE(failure(job(edit("not a uuid"), true)).code == ErrorCode::InvalidId);
    REQUIRE(f.bus.revision() == 0);

    // The workers survived all of it.
    REQUIRE(f.finish(f.start(job([](JobContext &) -> JobOutcome { return success(); }))).state == JobState::Done);
}

TEST_CASE("A refused request starts nothing", "[jobs]")
{
    Fixture f;
    f.options.prepare = [](const JobRequest &, const CommandBus &) -> JobManager::Preparation {
        return JobError{ErrorCode::OutOfRange, "job.steps", "no"};
    };
    f.create();
    REQUIRE(std::get<JobError>(f.jobs->start(SelfTestJob{})).path == "job.steps");
    f.options.prepare = [](const JobRequest &, const CommandBus &) -> JobManager::Preparation {
        throw std::runtime_error("boom");
    };
    f.create();
    REQUIRE(std::get<JobError>(f.jobs->start(SelfTestJob{})).code == ErrorCode::InternalError);
    f.options.prepare = nullptr;
    f.create();
    REQUIRE(std::get<JobError>(f.jobs->start(SelfTestJob{})).code == ErrorCode::JobUnavailable);
    REQUIRE(std::get<JobError>(f.jobs->start(JobDefinition{})).code == ErrorCode::InternalError);
    REQUIRE(f.jobs->list().empty());
    REQUIRE(f.events.empty());
}

TEST_CASE("Results edit the project as one undo step each", "[jobs]")
{
    const auto a = generateId(), b = generateId();
    Fixture f;
    const auto id = f.start(job(
        [&](JobContext &) -> JobOutcome {
            return JobSuccess{SelfTestResult{2}, "Import", {AddTrackCommand{a, "A"}, AddTrackCommand{b, "B"}}};
        },
        true));
    REQUIRE(f.finish(id).state == JobState::Done);
    const auto after = f.bus.snapshot();
    REQUIRE(after.tracks.size() == 2);
    REQUIRE(f.bus.undo().ok);
    REQUIRE(f.bus.snapshot().tracks.empty());
    REQUIRE_FALSE(f.bus.canUndo());
    REQUIRE(f.bus.redo().ok);
    REQUIRE(f.bus.snapshot() == after);
}

TEST_CASE("An edit can still change, or be refused, for the project that it finds", "[jobs]")
{
    Fixture f;
    Gate gate;
    const ReleaseGates release{&gate};
    const auto importing = [&](std::function<void()> work) {
        auto definition = job(
            [work = std::move(work)](JobContext &) -> JobOutcome {
                work();
                return JobSuccess{SelfTestResult{1}, "Import", {AddTrackCommand{generateId(), "New"}}};
            },
            true);
        definition.beforeEdit = [&f, messageThread =
                                         std::this_thread::get_id()](JobSuccess &success) -> std::optional<JobError> {
            CHECK(std::this_thread::get_id() == messageThread);
            const auto tracks = f.bus.snapshot().tracks;
            if (tracks.size() > 1)
                return JobError{ErrorCode::InvalidTarget, "job", "Too many"};
            std::get<AddTrackCommand>(success.commands.front()).name = "After " + tracks.at(0).name;
            return {};
        };
        return definition;
    };
    const auto id = f.start(importing([&] { gate.arriveAndWait(); }));
    gate.waitArrival();
    // While the work is under way.
    REQUIRE(f.bus.execute(AddTrackCommand{generateId(), "A"}).ok);
    gate.release();
    REQUIRE(f.finish(id).state == JobState::Done);
    const auto after = f.bus.snapshot();
    REQUIRE(after.tracks.size() == 2);
    CHECK(after.tracks[1].name == "After A");

    const auto refused = f.finish(f.start(importing([] {})));
    CHECK(refused.state == JobState::Failed);
    CHECK(refused.error == JobError{ErrorCode::InvalidTarget, "job", "Too many"});
    CHECK(f.bus.snapshot() == after);
    REQUIRE(f.bus.undo().ok);
    CHECK(f.bus.snapshot().tracks.size() == 1);
}

TEST_CASE("What an automatic request edits leaves with the edit of the person before it", "[jobs]")
{
    Fixture f;
    f.options.prepare = [](const JobRequest &, const CommandBus &) -> JobManager::Preparation {
        return job(
            [](JobContext &) -> JobOutcome {
                return JobSuccess{SelfTestResult{}, "Import", {AddTrackCommand{generateId(), "Track"}}};
            },
            true);
    };
    f.create();
    REQUIRE(f.finish(std::get<Id>(f.jobs->start(SelfTestJob{}, true))).state == JobState::Done);
    REQUIRE(f.bus.snapshot().tracks.size() == 1);
    REQUIRE_FALSE(f.bus.canUndo());
    REQUIRE(f.finish(std::get<Id>(f.jobs->start(SelfTestJob{}))).state == JobState::Done);
    REQUIRE(f.finish(std::get<Id>(f.jobs->start(SelfTestJob{}, true))).state == JobState::Done);
    REQUIRE(f.bus.undo().ok);
    REQUIRE(f.bus.snapshot().tracks.size() == 1);
    REQUIRE_FALSE(f.bus.canUndo());
}

TEST_CASE("A result waits for the drag in progress and stays out of its undo step", "[jobs]")
{
    Fixture f(1);
    const auto importing = [](const char *name) {
        return job(
            [name](JobContext &) -> JobOutcome {
                return JobSuccess{SelfTestResult{1}, name, {AddTrackCommand{generateId(), name}}};
            },
            true);
    };
    REQUIRE(f.bus.beginTransaction("Drag").ok);
    REQUIRE(f.bus.execute(SetVolumeCommand{"master", -3}).ok);
    const auto first = f.start(importing("1")), second = f.start(importing("2"));
    const auto other = f.start(job([](JobContext &) -> JobOutcome { return success(); }));
    // Same worker, so both results were already delivered when the last job ends.
    REQUIRE(f.finish(other).state == JobState::Done);
    REQUIRE(f.status(first).state == JobState::Running);
    REQUIRE_FALSE(f.status(first).cancellable);
    REQUIRE(f.bus.snapshot().tracks.empty());

    // Told too early, it keeps waiting.
    f.jobs->transactionClosed();
    f.jobs->pump();
    REQUIRE(f.status(first).state == JobState::Running);

    REQUIRE(f.bus.execute(SetVolumeCommand{"master", -6}).ok);
    REQUIRE(f.bus.commitTransaction().ok);
    f.jobs->transactionClosed();
    REQUIRE(f.finish(second).state == JobState::Done);
    REQUIRE(f.status(first).state == JobState::Done);
    const auto tracks = f.bus.snapshot().tracks;
    REQUIRE(tracks.size() == 2);
    REQUIRE(tracks[0].name == "1");
    REQUIRE(tracks[1].name == "2");
    REQUIRE(f.bus.undo().ok);
    REQUIRE(f.bus.undo().ok);
    REQUIRE(f.bus.snapshot().tracks.empty());
    REQUIRE(f.bus.snapshot().master.volumeDb == -6);
    REQUIRE(f.bus.undo().ok);
    REQUIRE(f.bus.snapshot().master.volumeDb == 0);
    REQUIRE_FALSE(f.bus.canUndo());
}

TEST_CASE("A listener that ends the wait while results are handed out leaves no job behind", "[jobs]")
{
    const bool replaces = GENERATE(false, true);
    CommandBus next;
    Gate gate;
    Fixture f(1);
    ReleaseGates releaseGates{&gate};
    const auto importing = [](const char *name) {
        return job(
            [name](JobContext &) -> JobOutcome {
                return JobSuccess{SelfTestResult{1}, name, {AddTrackCommand{generateId(), name}}};
            },
            true);
    };
    REQUIRE(f.bus.beginTransaction("Drag").ok);
    const auto first = f.start(importing("1"));
    const auto reading = f.start(job([](JobContext &) -> JobOutcome { return success(); }));
    const auto second = f.start(importing("2"));
    // The same worker reaches this body only after delivering the three results above.
    const auto last = f.start(job([&](JobContext &) -> JobOutcome {
        gate.arriveAndWait();
        return success();
    }));
    gate.waitArrival();
    f.listener = [&](const JobStatus &status) {
        if (status.id != reading || !status.finished())
            return;
        REQUIRE_FALSE(f.status(first).finished());
        if (replaces)
            f.jobs->projectReplaced(next);
        else
        {
            REQUIRE(f.bus.commitTransaction().ok);
            f.jobs->transactionClosed();
        }
    };
    f.jobs->pump();
    REQUIRE(f.status(reading).state == JobState::Done);
    const auto expected = replaces ? JobState::Failed : JobState::Done;
    REQUIRE(f.finish(first).state == expected);
    REQUIRE(f.finish(second).state == expected);
    f.checkEvents(first);
    f.checkEvents(second);
    gate.release();
    f.finish(last);
    const auto tracks = f.bus.snapshot().tracks;
    REQUIRE(next.snapshot().tracks.empty());
    if (replaces)
        REQUIRE(tracks.empty());
    else
    {
        REQUIRE(tracks.size() == 2);
        REQUIRE(tracks[0].name == "1");
        REQUIRE(tracks[1].name == "2");
    }
}

TEST_CASE("Replacing the project discards edits made for the previous one", "[jobs]")
{
    CommandBus next;
    Gate gate;
    Fixture f(1);
    ReleaseGates releaseGates{&gate};
    const auto editing = [](Gate *gate) {
        return job(
            [gate](JobContext &) -> JobOutcome {
                if (gate)
                    gate->arriveAndWait();
                return JobSuccess{SelfTestResult{1}, "Import", {AddTrackCommand{generateId(), "Old"}}};
            },
            true);
    };
    const auto failedWithSessionChanged = [&](const Id &id) {
        const auto status = f.finish(id);
        REQUIRE(status.state == JobState::Failed);
        REQUIRE(status.error->code == ErrorCode::SessionChanged);
        f.checkEvents(id);
    };
    SECTION("while running, queued or only reading")
    {
        const auto running = f.start(editing(&gate));
        const auto queued = f.start(editing(nullptr));
        const auto reading = f.start(job([](JobContext &) -> JobOutcome { return success(); }));
        gate.waitArrival();
        f.jobs->projectReplaced(next);
        REQUIRE(f.status(queued).finished());
        // The stop was already requested, so there is nothing left to offer.
        REQUIRE_FALSE(f.status(running).cancellable);
        REQUIRE_FALSE(f.status(running).finished());
        REQUIRE(f.events.back().id == queued);
        REQUIRE(std::count_if(f.events.begin(), f.events.end(),
                              [&](auto &e) { return e.id == running && !e.cancellable; }) == 1);
        REQUIRE(f.status(reading).cancellable);
        const auto announced = f.events.size();
        REQUIRE(f.jobs->cancel(running));
        REQUIRE(f.events.size() == announced);
        gate.release();
        failedWithSessionChanged(running);
        failedWithSessionChanged(queued);
        // An export keeps its own snapshot, so it goes on.
        REQUIRE(f.finish(reading).state == JobState::Done);
        REQUIRE(f.finish(f.start(editing(nullptr))).state == JobState::Done);
        REQUIRE(next.snapshot().tracks.size() == 1);
        REQUIRE(f.bus.revision() == 0);
        return;
    }
    SECTION("while the result waits for a drag")
    {
        REQUIRE(f.bus.beginTransaction("Drag").ok);
        const auto waiting = f.start(editing(nullptr));
        f.finish(f.start(job([](JobContext &) -> JobOutcome { return success(); })));
        REQUIRE_FALSE(f.status(waiting).finished());
        f.jobs->projectReplaced(next);
        failedWithSessionChanged(waiting);
    }
    SECTION("after the user had already asked to cancel")
    {
        const auto running = f.start(editing(&gate));
        gate.waitArrival();
        f.jobs->cancel(running);
        f.jobs->projectReplaced(next);
        gate.release();
        failedWithSessionChanged(running);
    }
    REQUIRE(next.revision() == 0);
    REQUIRE(f.bus.revision() == 0);
}

TEST_CASE("Background jobs run one at a time and never hold the others back", "[jobs]")
{
    Gate gate;
    std::vector<int> order;
    Fixture f(1);
    ReleaseGates releaseGates{&gate};
    const auto background = [&](int number, bool automatic) {
        auto definition = job([&order, number](JobContext &) {
            order.push_back(number); // Only the background thread writes here.
            return success();
        });
        definition.background = true;
        definition.automatic = automatic;
        return definition;
    };
    auto first = background(1, true);
    first.id = generateId();
    first.run = [&](JobContext &) {
        order.push_back(1);
        gate.arriveAndWait();
        return success();
    };
    const auto chosen = first.id;
    const auto running = f.start(std::move(first));
    CHECK(running == chosen);
    gate.waitArrival();
    const auto second = f.start(background(2, true));
    const auto third = f.start(background(3, true));
    // What someone asks for goes ahead of what the app started by itself.
    const auto asked = f.start(background(4, false));
    const auto askedLater = f.start(background(5, false));

    // The single worker still takes the other jobs, while every background job waits for the first.
    CHECK(f.finish(f.start(job([](JobContext &) { return success(); }))).state == JobState::Done);
    for (const auto &waiting : {second, third, asked, askedLater})
        CHECK(f.status(waiting).state == JobState::Queued);
    f.jobs->cancel(third);
    CHECK(f.status(third).state == JobState::Cancelled);

    gate.release();
    for (const auto &waiting : {running, second, asked, askedLater})
        CHECK(f.finish(waiting).state == JobState::Done);
    CHECK(order == std::vector{1, 4, 5, 2});
}

#if defined(_WIN32) || defined(__linux__)
TEST_CASE("Background jobs give way to the threads of the rest of the app", "[jobs]")
{
    // Higher means more important on both systems.
    const auto priority = [] {
#if defined(_WIN32)
        return ::GetThreadPriority(::GetCurrentThread());
#else
        return -::getpriority(PRIO_PROCESS, 0);
#endif
    };
    int normal = 0;
    int background = 0;
    Fixture f(1);
    f.finish(f.start(job([&](JobContext &) {
        normal = priority();
        return success();
    })));
    CHECK(normal == priority());
    for (const bool urgent : {false, true})
    {
        background = 0;
        auto heavy = job([&](JobContext &) {
            background = priority();
            return success();
        });
        heavy.background = true;
        heavy.urgent = urgent;
        f.finish(f.start(std::move(heavy)));
        CHECK(background < normal);
    }
}
#endif

TEST_CASE("Urgent jobs do not wait for the other background ones, and those waiting can change places", "[jobs]")
{
    Gate slow, gate;
    std::vector<int> order;
    Fixture f(1);
    // With only one, the order in which they run is the one in which they wait.
    f.options.urgentWorkers = 1;
    f.create();
    ReleaseGates releaseGates{&slow, &gate};
    const auto background = [&](int number, bool urgent, Gate *hold = nullptr) {
        auto definition = job([&order, number, urgent, hold](JobContext &) {
            if (hold != nullptr)
                hold->arriveAndWait();
            if (urgent)
                order.push_back(number); // Only the urgent thread writes here.
            return success();
        });
        definition.background = definition.automatic = true;
        definition.urgent = urgent;
        return definition;
    };
    const auto analysis = f.start(background(0, false, &slow));
    const auto waiting = f.start(background(0, false));
    slow.waitArrival();
    const auto first = f.start(background(1, true, &gate));
    gate.waitArrival();
    std::vector<Id> urgent;
    for (int number = 2; number <= 5; ++number)
        urgent.push_back(f.start(background(number, true)));

    // Unknown, running and finished jobs in the list change nothing, and neither do the jobs left out of it.
    f.jobs->runFirst({generateId(), first, urgent[3], urgent[1]});
    const auto events = f.events.size();
    CHECK(f.status(urgent[3]).state == JobState::Queued);
    CHECK(f.events.size() == events);
    gate.release();
    for (const auto &id : urgent)
        CHECK(f.finish(id).state == JobState::Done);
    CHECK(order == std::vector{1, 5, 3, 2, 4});
    f.jobs->runFirst({first});
    // Neither queue takes the jobs of the other.
    CHECK(f.status(analysis).state == JobState::Running);
    CHECK(f.status(waiting).state == JobState::Queued);
    slow.release();
    CHECK(f.finish(waiting).state == JobState::Done);
}

TEST_CASE("Two urgent jobs run at once, and never a third", "[jobs]")
{
    Gate first, second;
    Fixture f(1);
    ReleaseGates releaseGates{&first, &second};
    const auto urgent = [&](Gate *hold) {
        auto definition = job([hold](JobContext &) {
            if (hold != nullptr)
                hold->arriveAndWait();
            return success();
        });
        definition.background = definition.urgent = true;
        return f.start(std::move(definition));
    };
    const auto one = urgent(&first), two = urgent(&second), three = urgent(nullptr);
    first.waitArrival();
    second.waitArrival();
    // Another queue still moves, so there was time for the third to begin.
    CHECK(f.finish(f.start(job([](JobContext &) { return success(); }))).state == JobState::Done);
    CHECK(f.status(three).state == JobState::Queued);
    first.release();
    CHECK(f.finish(three).state == JobState::Done);
    CHECK(f.status(two).state == JobState::Running);
    second.release();
    CHECK(f.finish(one).state == JobState::Done);
    CHECK(f.finish(two).state == JobState::Done);
}

TEST_CASE("A job that can start over gives its thread to one that cannot wait, and runs again later", "[jobs]")
{
    Gate gate;
    std::vector<int> order;
    std::atomic_bool free = false;
    std::atomic_int starts = 0, stops = 0;
    Fixture f(1);
    ReleaseGates releaseGates{&gate};
    const auto background = [&](int number) {
        auto definition = job([&, number](JobContext &context) -> JobOutcome {
            // Only the background thread writes here, and the test reads it after the last one ended.
            order.push_back(number);
            context.setProgress(0.5);
            ++starts;
            while (!free && !context.cancelRequested())
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            if (!context.cancelRequested())
                return success(number);
            ++stops;
            return JobCancelled{};
        });
        definition.background = definition.canStartOver = true;
        return definition;
    };
    // Asked for by a person, and even so it does not come back ahead of the one that it gives way to.
    const auto first = f.start(background(1));
    auto automatic = background(2);
    automatic.automatic = true;
    const auto second = f.start(automatic), third = f.start(background(3));
    const auto waitStart = [&](const Id &id, int count) { f.waitStart(id, starts, count); };
    waitStart(first, 1);

    // The order alone stops nothing, and one that is needed too keeps its thread.
    f.jobs->runFirst({second, first});
    f.jobs->runFirst({first, second}, 2);
    f.jobs->runFirst({first, second}, 1);
    std::this_thread::sleep_for(20ms);
    CHECK(stops == 0);

    f.jobs->runFirst({second, first}, 1);
    waitStart(second, 2);
    CHECK(f.status(first).state == JobState::Queued);
    CHECK(f.status(first).cancellable);
    CHECK(f.status(first).progress == 0.5);

    // While it waits, it is cancelled like any other.
    CHECK(f.jobs->cancel(first));
    CHECK(f.status(first).state == JobState::Cancelled);
    f.jobs->runFirst({third}, 1);
    waitStart(third, 3);
    free = true;
    CHECK(f.finish(third).state == JobState::Done);
    CHECK(f.finish(second).result == JobResult{SelfTestResult{2}});
    CHECK(order == std::vector{1, 2, 3, 2});

    // One that cannot start over keeps its thread.
    auto whole = job([&gate](JobContext &context) {
        gate.arriveAndWait();
        return context.cancelRequested() ? JobOutcome(JobCancelled{}) : success();
    });
    whole.background = true;
    const auto kept = f.start(whole);
    gate.waitArrival();
    const auto waiting = f.start(background(4));
    f.jobs->runFirst({waiting}, 1);
    gate.release();
    CHECK(f.finish(kept).state == JobState::Done);
    CHECK(f.finish(waiting).state == JobState::Done);
}

TEST_CASE("A job gives way only once", "[jobs]")
{
    std::atomic_bool free = false;
    std::atomic_int starts = 0, stops = 0;
    Fixture f(1);
    const auto background = [&] {
        auto definition = job([&](JobContext &context) -> JobOutcome {
            ++starts;
            while (!free && !context.cancelRequested())
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            if (!context.cancelRequested())
                return success();
            ++stops;
            return JobCancelled{};
        });
        definition.background = definition.automatic = definition.canStartOver = true;
        return definition;
    };
    const auto first = f.start(background()), second = f.start(background());
    const auto waitStart = [&](const Id &id, int count) { f.waitStart(id, starts, count); };
    waitStart(first, 1);
    f.jobs->runFirst({second, first}, 1);
    waitStart(second, 2);
    f.jobs->runFirst({first, second}, 1);
    waitStart(first, 3);
    CHECK(stops == 2);

    f.jobs->runFirst({second, first}, 1);
    std::this_thread::sleep_for(20ms);
    CHECK(stops == 2);
    CHECK(f.status(second).state == JobState::Queued);
    // Someone still cancels it.
    CHECK(f.jobs->cancel(first));
    CHECK(f.finish(first).state == JobState::Cancelled);
    waitStart(second, 4);
    free = true;
    CHECK(f.finish(second).state == JobState::Done);
}

TEST_CASE("Only what is needed goes ahead of what someone asked for", "[jobs]")
{
    Gate gate;
    std::vector<int> order;
    Fixture f(1);
    ReleaseGates releaseGates{&gate};
    const auto background = [&](int number, bool automatic) {
        auto definition = job([&order, number](JobContext &) {
            order.push_back(number); // Only the background thread writes here.
            return success();
        });
        definition.background = true;
        definition.automatic = automatic;
        return definition;
    };
    auto holder = job([&gate](JobContext &) {
        gate.arriveAndWait();
        return success();
    });
    holder.background = true;
    f.start(std::move(holder));
    gate.waitArrival();
    std::vector<Id> ids;
    for (int number = 0; number < 6; ++number)
        ids.push_back(f.start(background(number, number < 4)));

    f.jobs->runFirst({ids[3], ids[2], ids[5], ids[1]}, 1);
    // One that has nothing here changes nothing here.
    f.jobs->runFirst({generateId()}, 1);
    gate.release();
    for (const auto &id : ids)
        CHECK(f.finish(id).state == JobState::Done);
    CHECK(order == std::vector{3, 4, 5, 2, 1, 0});
}

TEST_CASE("Lengthy jobs run one at a time and hold nothing else back", "[jobs]")
{
    Gate gate;
    Fixture f(1);
    ReleaseGates releaseGates{&gate};
    auto lengthy = job([&gate](JobContext &) {
        gate.arriveAndWait();
        return success();
    });
    lengthy.lengthy = true;
    const auto running = f.start(lengthy);
    gate.waitArrival();
    auto next = job([](JobContext &) { return success(); });
    next.lengthy = true;
    const auto waiting = f.start(next);

    auto normal = job([](JobContext &) { return success(); }), background = normal, urgent = normal;
    background.background = urgent.background = urgent.urgent = true;
    for (const auto &other : {normal, background, urgent})
        CHECK(f.finish(f.start(other)).state == JobState::Done);
    CHECK(f.status(running).state == JobState::Running);
    CHECK(f.status(waiting).state == JobState::Queued);
    gate.release();
    CHECK(f.finish(waiting).state == JobState::Done);
    CHECK(f.finish(running).state == JobState::Done);
}

TEST_CASE("A lengthy job that has a quick answer passes the others, and without one waits for its turn", "[jobs]")
{
    Gate gate, asking;
    Fixture f;
    ReleaseGates releaseGates{&gate, &asking};
    auto lengthy = job([&gate](JobContext &) {
        gate.arriveAndWait();
        return success();
    });
    lengthy.lengthy = true;
    const auto running = f.start(lengthy);
    gate.waitArrival();

    std::atomic<int> runs = 0;
    auto quick = job([&runs](JobContext &) {
        ++runs;
        return success(2);
    });
    quick.lengthy = true;
    auto slow = quick;
    quick.tryFirst = [](JobContext &) { return std::optional<JobOutcome>(success(1)); };
    const auto passed = f.finish(f.start(quick));
    CHECK(passed.state == JobState::Done);
    CHECK(passed.result == JobResult{SelfTestResult{1}});
    CHECK(runs == 0);

    SECTION("It ends after the one that was ahead")
    {
        slow.tryFirst = [](JobContext &) { return std::optional<JobOutcome>(); };
        const auto waiting = f.start(slow);
        // This one goes through the same queue later, so the first question was answered.
        f.finish(f.start(quick));
        CHECK(f.status(waiting).state == JobState::Queued);
        CHECK(f.status(waiting).cancellable);
        CHECK(runs == 0);
        gate.release();
        CHECK(f.finish(waiting).result == JobResult{SelfTestResult{2}});
        CHECK(runs == 1);
        f.checkEvents(waiting, 1);
    }
    SECTION("Someone cancels it while it waits again")
    {
        slow.tryFirst = [](JobContext &) { return std::optional<JobOutcome>(); };
        const auto waiting = f.start(slow);
        f.finish(f.start(quick));
        CHECK(f.jobs->cancel(waiting));
        CHECK(f.status(waiting).state == JobState::Cancelled);
        gate.release();
        f.finish(running);
        CHECK(runs == 0);
        f.checkEvents(waiting, 1);
    }
    SECTION("Someone cancels it before the answer, and it does not wait for the others to end")
    {
        slow.tryFirst = [&asking](JobContext &) {
            asking.arriveAndWait();
            return std::optional<JobOutcome>();
        };
        const auto waiting = f.start(slow);
        asking.waitArrival();
        CHECK(f.jobs->cancel(waiting));
        asking.release();
        CHECK(f.finish(waiting).state == JobState::Cancelled);
        CHECK(f.status(running).state == JobState::Running);
        CHECK(runs == 0);
        f.checkEvents(waiting);
    }
}

TEST_CASE("Progress is bounded, never goes back and ignores invalid numbers", "[jobs]")
{
    Fixture f;
    const auto id = f.start(job([](JobContext &context) -> JobOutcome {
        for (const double bad : {std::numeric_limits<double>::quiet_NaN(), std::numeric_limits<double>::infinity()})
            context.setProgress(bad);
        for (int i = -10; i <= 100'000; ++i)
            context.setProgress(i / 90'000.0);
        context.setProgress(0.1);
        return success();
    }));
    REQUIRE(f.finish(id).progress == 1.0);
    f.checkEvents(id);
    REQUIRE(f.events.size() < 110);
}

TEST_CASE("A failing wake-up or listener does not lose a result", "[jobs]")
{
    std::atomic<bool> broken = true;
    Gate gate;
    Fixture f(1);
    ReleaseGates releaseGates{&gate};
    SECTION("wake-up")
    {
        f.beforeWake = [&] {
            if (broken)
                throw std::runtime_error("no message loop");
        };
        const auto lost = f.start(job([](JobContext &) -> JobOutcome { return success(); }));
        const auto next = f.start(job([&](JobContext &) -> JobOutcome {
            gate.arriveAndWait();
            return success();
        }));
        gate.waitArrival();
        broken = false;
        gate.release();
        REQUIRE(f.finish(next).state == JobState::Done);
        REQUIRE(f.status(lost).state == JobState::Done);
        f.checkEvents(lost);
    }
    SECTION("listener")
    {
        f.listener = [](const JobStatus &) { throw std::runtime_error("listener"); };
        const auto first = f.start(job([](JobContext &) -> JobOutcome { return success(); }));
        const auto second = f.start(job([](JobContext &) -> JobOutcome { return success(); }));
        REQUIRE(f.finish(second).state == JobState::Done);
        REQUIRE(f.status(first).state == JobState::Done);
        f.checkEvents(first);
    }
}

TEST_CASE("A listener may start, cancel, list and even run the message loop", "[jobs]")
{
    std::optional<Id> chained;
    Fixture f;
    f.listener = [&](const JobStatus &status) {
        f.jobs->pump();
        if (status.finished() && !chained)
        {
            chained = f.start(job([](JobContext &context) -> JobOutcome {
                while (!context.cancelRequested())
                    std::this_thread::sleep_for(1ms);
                return JobCancelled{};
            }));
            f.jobs->cancel(*chained);
        }
    };
    const auto id = f.start(selfTestJob({20, 0, false}));
    REQUIRE(f.finish(id).state == JobState::Done);
    REQUIRE(f.finish(*chained).state == JobState::Cancelled);
    f.checkEvents(id);
}

TEST_CASE("A nested message loop does not deliver the end before the progress", "[jobs]")
{
    Gate middle, after;
    Fixture f(1);
    ReleaseGates releaseGates{&middle, &after};
    const auto id = f.start(job([&](JobContext &context) -> JobOutcome {
        context.setProgress(0.25);
        middle.arriveAndWait();
        return success();
    }));
    // Same worker, so its arrival means that the outcome of the first job is in the inbox.
    f.start(job([&](JobContext &) -> JobOutcome {
        after.arriveAndWait();
        return success();
    }));
    middle.waitArrival();
    bool nested = false;
    f.listener = [&](const JobStatus &) {
        if (std::exchange(nested, true))
            return;
        middle.release();
        after.waitArrival();
        f.jobs->pump();
    };
    f.jobs->pump();
    REQUIRE(nested);
    after.release();
    f.finish(id);
    f.checkEvents(id);
    REQUIRE(std::any_of(f.events.begin(), f.events.end(),
                        [&](const JobStatus &event) { return event.id == id && event.progress == 0.25; }));
}

TEST_CASE("Only the most recently finished jobs are kept", "[jobs]")
{
    Gate gate;
    Fixture f(2, 2);
    ReleaseGates releaseGates{&gate};
    const auto slow = f.start(job([&](JobContext &) -> JobOutcome {
        gate.arriveAndWait();
        return success();
    }));
    gate.waitArrival();
    std::vector<Id> quick;
    for (int i = 0; i < 4; ++i)
    {
        quick.push_back(f.start(job([](JobContext &) -> JobOutcome { return success(); })));
        f.finish(quick.back());
    }
    const auto ids = [&] {
        std::vector<Id> result;
        for (const auto &status : f.jobs->list())
            result.push_back(status.id);
        return result;
    };
    REQUIRE(ids() == std::vector<Id>{slow, quick[2], quick[3]});
    gate.release();
    // Started first but finished last, so it is the one that has to stay.
    f.finish(slow);
    REQUIRE(ids() == std::vector<Id>{slow, quick[3]});
}

TEST_CASE("Destroying the manager stops the bodies and announces nothing", "[jobs]")
{
    Gate gate;
    std::atomic<bool> stopped = false, queuedRan = false;
    Fixture f(1);
    ReleaseGates releaseGates{&gate};
    f.start(job([&](JobContext &context) -> JobOutcome {
        gate.arriveAndWait();
        while (!context.cancelRequested())
            std::this_thread::sleep_for(1ms);
        stopped = true;
        return JobCancelled{};
    }));
    f.start(job([&](JobContext &) -> JobOutcome {
        queuedRan = true;
        return success();
    }));
    gate.waitArrival();
    const auto announced = f.events.size();
    gate.release();
    f.jobs.reset();
    REQUIRE(stopped);
    REQUIRE_FALSE(queuedRan);
    REQUIRE(f.events.size() == announced);
}

TEST_CASE("Cancelling at any moment leaves no job half done", "[jobs]")
{
    constexpr int kJobs = 400;
    // What a body did and could not undo. It must exist exactly for the jobs that ended as done.
    std::mutex mutex;
    std::map<int, bool> effects;
    std::vector<Id> ids;
    Fixture f(4, kJobs);
    for (int i = 0; i < kJobs; ++i)
    {
        ids.push_back(f.start(job([&, i](JobContext &context) -> JobOutcome {
            for (int spin = 0; spin < i % 7; ++spin)
                std::this_thread::yield();
            if (!context.enterFinalStage())
                return JobCancelled{};
            const std::lock_guard lock(mutex);
            effects[i] = true;
            return success(i);
        })));
        // Reaches jobs that are queued, starting, running and finished.
        if (i % 2 == 0)
            f.jobs->cancel(ids[static_cast<std::size_t>(i - i % 5)]);
    }
    f.pumpUntil([&] {
        const auto list = f.jobs->list();
        return std::all_of(list.begin(), list.end(), [](auto &status) { return status.finished(); });
    });
    for (int i = 0; i < kJobs; ++i)
    {
        const auto status = f.status(ids[static_cast<std::size_t>(i)]);
        REQUIRE((status.state == JobState::Done || status.state == JobState::Cancelled));
        REQUIRE(effects.contains(i) == (status.state == JobState::Done));
        f.checkEvents(status.id);
    }
}
} // namespace
