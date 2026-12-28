// The app running its own tests: the same class, with a page that sends the commands instead of the player.
//   --self-test                            opens the page and goes all the way through commands, jobs and a reload
//   --self-test-player                     the same, with the tests of the player instead of the ones of the queue
//   --self-test-change                     the same, with the tests of the bars during a change
//   --self-test-editor                     the same, with the tests of the suggestion and of the transition editor
//   --self-test-chat                       the same, with the tests of the chat with the AI
//   --self-test-setup                      the same, with the tests of the settings and of the guide to install the AI
//   --self-test-controls                   the same, with the tests of the icons and of the questions of the screen
//   --self-test-order                      no page: the app orders the songs, saves, and opens the project again,
//                                          also without the files of some songs, and without the model that separates
//   --self-test-stems                      no page: the app separates songs, and changes projects and closes meanwhile
//   --self-test-analysis <wav> <cache>     analyses a file without opening a window
#include "App.h"
#include "AudioAnalysis.h"
#include "BeatAnalysis.h"
#include "BinaryData.h"
#include "CopySeparator.h"
#include "PlatformFile.h"
#include "ProjectSession.h"
#include "TemporaryProfile.h"
#include "WavWriter.h"
#include <algorithm>
#include <cmath>
#include <functional>
#include <iostream>
#include <memory>
#include <string>
#include <utility>
#include <variant>

namespace
{
std::filesystem::path toPath(const juce::String &path)
{
    return deejai::media::detail::utf8ToPath(path.toStdString());
}

juce::File toFile(const std::filesystem::path &path)
{
    return juce::File(juce::String::fromUTF8(deejai::media::detail::pathToUtf8(path).c_str()));
}

// Says how far the test went, so a timeout on another machine can be explained.
class Trace
{
  public:
    void start()
    {
        lastAt = startedAt = juce::Time::getMillisecondCounterHiRes();
    }

    void step(const juce::String &name, int page = 0)
    {
        lastStep = name + (page > 1 ? " (2a pagina)" : "");
        lastAt = juce::Time::getMillisecondCounterHiRes();
        std::cerr << "autoteste: " << juce::roundToInt(lastAt - startedAt) << " ms - " << lastStep << std::endl;
    }

    void request(const std::string &text, int page)
    {
        if (commandPage != page)
        {
            commandPage = page;
            step("primeiro comando", page);
        }
        if (jobPage == page)
            return;
        const auto parsed = juce::JSON::parse(juce::String::fromUTF8(text.c_str()));
        if (parsed.isObject() && parsed["op"].toString() == "startJob")
        {
            jobPage = page;
            step("primeiro trabalho", page);
        }
    }

    void timeout() const
    {
        const auto now = juce::Time::getMillisecondCounterHiRes();
        std::cerr << "autoteste: tempo esgotado aos " << juce::roundToInt(now - startedAt)
                  << " ms; ultima etapa: " << lastStep << " (" << juce::roundToInt(now - lastAt) << " ms desde ela)"
                  << std::endl;
    }

  private:
    double startedAt = 0, lastAt = 0;
    juce::String lastStep = "inicio";
    int commandPage = -1, jobPage = -1;
};

// In the place of the agent of the person, who pays for the real one. It is always ready and answers any text.
class FalseAgent final : public deejai::agent::AgentLink
{
  public:
    void onEvent(EventCallback callback) override
    {
        tell = std::move(callback);
    }
    void status(deejai::agent::AgentKind kind, StatusDone done) override
    {
        later([kind, done = std::move(done)] { done({kind, true, true, {}}); });
    }
    void models(deejai::agent::AgentKind, ModelsDone done) override
    {
        using enum deejai::agent::Effort;
        later([done = std::move(done)] {
            done({{"opus", "Opus 5.6", {Low, High}, true, false}, {"sonnet", "Sonnet 5.6", {Low, High}, false, false}});
        });
    }
    void start(deejai::agent::AgentKind, const deejai::agent::McpTarget &, Done done) override
    {
        later([this, done = std::move(done)] {
            open = true;
            done({});
        });
    }
    void prompt(const std::string &, const deejai::agent::ModelChoice &choice, Done done) override
    {
        const auto answer = "Resposta " + std::to_string(++answers);
        // The page only ever chooses the high one.
        const auto rest = " do agente falso" +
                          (choice.model.empty() ? "" : ", com " + choice.model + (choice.effort ? " e high" : "")) +
                          ".";
        later([done = std::move(done)] { done({}); });
        later([this, answer] { tell(deejai::agent::TextDelta{answer}); });
        later([this, rest] { tell(deejai::agent::TextDelta{rest}); });
        later([this, answer, rest] { tell(deejai::agent::TurnCompleted{answer + rest}); });
    }
    void interrupt(Done done) override
    {
        later([done = std::move(done)] { done({}); });
    }
    void stop(Done done) override
    {
        later([this, done = std::move(done)] {
            if (std::exchange(open, false))
                tell(deejai::agent::SessionEnded{});
            done({});
        });
    }

  private:
    // Never before the call returns, and never after this is gone, as the real one.
    void later(std::function<void()> work) const
    {
        juce::MessageManager::callAsync([work = std::move(work), here = std::weak_ptr(alive)] {
            if (!here.expired())
                work();
        });
    }

    const std::shared_ptr<bool> alive = std::make_shared<bool>(true);
    EventCallback tell = [](const deejai::agent::Event &) {};
    bool open = false;
    int answers = 0;
};

class SelfTest final : public deejai::App, private juce::Timer
{
  public:
    SelfTest() : App(BinaryData::getNamedResource)
    {
    }

    void initialise(const juce::String &arguments) override
    {
        const auto words = getCommandLineParameterArray();
        if (words.size() == 3 && words[0] == "--self-test-analysis")
        {
            setApplicationReturnValue(analyse(words[1], words[2]) ? 0 : 1);
            quit();
            return;
        }
        setApplicationReturnValue(1);
        const juce::StringArray parts{"--self-test",        "--self-test-player", "--self-test-change",
                                      "--self-test-editor", "--self-test-chat",   "--self-test-controls",
                                      "--self-test-setup",  "--self-test-order",  "--self-test-stems"};
        if (words.size() != 1 || !parts.contains(words[0]))
        {
            std::cerr << "Uso: --self-test[-player|-change|-editor|-chat|-setup|-controls|-order|-stems] ou "
                         "--self-test-analysis "
                         "<wav> <cache>"
                      << std::endl;
            quit();
            return;
        }
        trace.start();
        startTimer(30000);
        if (oldSong.create().failed())
        {
            std::cerr << "The folder of an old session was not written" << std::endl;
            quit();
            return;
        }
        App::initialise(arguments);
        if (browser() == nullptr)
            return;
        trace.step("janela criada");
        if (!hasNoPage())
            return;
        nextStep = [this] { testsStems() ? savesBeforeSeparating() : orders(); };
        orderClock.startTimer(20);
        ask(R"({"op":"room","action":{"kind":"addSongs"}})");
    }

    void shutdown() override
    {
        stopTimer();
        closeSoon.stopTimer();
        orderClock.stopTimer();
        const auto unsaved = toFile(projectDirectory());
        App::shutdown();
        // The page left the first project for a new one, and later came back to it where it was saved.
        if (closedHalfway && unsaved.exists())
        {
            std::cerr << "The songs from before the first save are still there" << std::endl;
            setApplicationReturnValue(1);
        }
        // Windows refuses to delete an open file, so nothing of the app may still be using one.
        if (closedHalfway &&
            (hasUnfinishedSong() || !opensAgain() || !savedProject.deleteRecursively() || !unsaved.deleteRecursively()))
        {
            std::cerr << "The app closed with files of the project still in use, or did not save it whole" << std::endl;
            setApplicationReturnValue(1);
        }
        if (testsStems() && (separator->running || hasUnfinishedStems() || !savedProject.deleteRecursively()))
        {
            std::cerr << "The app closed with a separation still working" << std::endl;
            setApplicationReturnValue(1);
        }
        if (oldSong.exists())
        {
            std::cerr << "The app did not delete the folder of an old session" << std::endl;
            setApplicationReturnValue(1);
        }
        profile.remove();
    }

  private:
    // Proves that an installed copy can analyse a song, without opening a window.
    static bool analyse(const juce::String &wav, const juce::String &cache)
    {
        const auto result = deejai::media::analyzeAudio({toPath(wav), toPath(cache), beatModelPath(), {}});
        if (result.error)
        {
            const bool noModel = result.error->code == deejai::media::AnalyzeErrorCode::ModelUnavailable;
            std::cerr << (noModel ? "ModelUnavailable: " : "") << result.error->message << std::endl;
            return false;
        }
        std::cerr << "ONNX Runtime " << deejai::media::beatRuntimeVersion()
                  << (result.cached ? "" : "; the analysis could not be saved") << std::endl;
        return result.cached;
    }

    deejai::Browser::Options browserOptions() override
    {
        const auto options = App::browserOptions();
        // A blank page, because the one of the self-test would send its own commands.
        if (hasNoPage())
            return options.withResourceProvider(
                [](const juce::String &) -> std::optional<juce::WebBrowserComponent::Resource> {
                    return std::nullopt;
                });
        const auto part = getCommandLineParameterArray()[0].fromFirstOccurrenceOf("--self-test-", false, false);
        return options.withInitialisationData("screenTests", part.isEmpty() ? "queue" : part)
            .withResourceProvider([this, files = options.getResourceProvider()](const juce::String &path) {
                if (path == "/")
                    trace.step(page() > 1 ? "recarga da pagina" : "pagina pedida");
                return files(path);
            })
            .withEventListener("versionRead", [this](const auto &) { trace.step("versao lida", page()); })
            .withEventListener(
                "screenTest",
                [this](const juce::var &name) { trace.step("teste da tela: " + name.toString(), page()); })
            .withEventListener("pressClose", [this](const auto &) { closesWithoutAsking(); })
            .withNativeFunction("pressCloseAgain",
                                [this](const auto &, auto complete) {
                                    closesWithoutAsking();
                                    pageShowsQuestion = std::move(complete);
                                    pressedAgain.startTimer(20);
                                })
            .withEventListener("interfaceReady", [this](const juce::var &result) { finish(result); });
    }

    static bool testsOrder()
    {
        return getCommandLineParameterArray()[0] == "--self-test-order";
    }

    static bool testsStems()
    {
        return getCommandLineParameterArray()[0] == "--self-test-stems";
    }

    static bool hasNoPage()
    {
        return testsOrder() || testsStems();
    }

    // What the page would send. An answer that is not what a person expects ends the test.
    void ask(const juce::String &request)
    {
        App::answer(request.toStdString(), [this, request](const juce::String &reply) {
            if (!static_cast<bool>(juce::JSON::parse(reply)["ok"]))
                failOrder(request + " -> " + reply);
        });
    }

    void failOrder(const juce::String &what)
    {
        std::cerr << "Self-test failed: " << what << std::endl;
        orderClock.stopTimer();
        quit();
    }

    // The same state that the page receives.
    juce::var readRoom()
    {
        juce::var room;
        App::answer(R"({"op":"readRoom"})",
                    [&room](const juce::String &reply) { room = juce::JSON::parse(reply)["room"]; });
        if (!static_cast<bool>(room["automaticOrder"]))
            failOrder("the page does not hear that the app orders the queue: " + juce::JSON::toString(room, true));
        return room;
    }

    // The songs that can already be heard, from the first.
    static juce::String songsOf(const juce::var &room)
    {
        juce::StringArray names{room["playback"]["song"]["name"].toString()};
        if (const auto *queue = room["queue"].getArray())
            for (const auto &song : *queue)
                if (static_cast<bool>(song["ready"]))
                    names.add(song["name"].toString());
        return names.joinIntoString(" ").trim();
    }

    // Each step runs again until it says what comes next.

    // They arrive from the loudest to the quietest, and the app prefers the energy to rise.
    void orders()
    {
        if (songsOf(readRoom()) != "Calma Media Forte")
            return;
        trace.step("fila ordenada");
        // An order that the app would not choose, in places that nobody fixed.
        const auto queue = bus().snapshot().queue;
        if (!bus().execute(deejai::MoveInQueueCommand{queue.back().id, queue.front().id, false}).ok)
            failOrder("the queue did not change");
        nextStep = [this] { saves(); };
    }

    void saves()
    {
        if (songsOf(readRoom()) != "Calma Forte Media")
            return;
        // The Sala only moves the clips in its next update, because this change of the queue did not go through it.
        nextStep = [this, revision = bus().revision(), until = juce::Time::getMillisecondCounter() + 500] {
            savesWhenStill(revision, until);
        };
    }

    void savesWhenStill(std::uint64_t revision, juce::uint32 until)
    {
        if (bus().revision() != revision)
        {
            nextStep = [this] { saves(); };
            return;
        }
        if (juce::Time::getMillisecondCounter() < until)
            return;
        ask(R"({"op":"saveProject"})");
        nextStep = [this] { leaves(); };
    }

    void leaves()
    {
        const auto project = readRoom()["project"];
        if (!project.hasProperty("name") || static_cast<bool>(project["unsaved"]) ||
            static_cast<bool>(project["saving"]))
            return;
        trace.step("projeto salvo");
        ask(R"({"op":"newProject"})");
        nextStep = [this] { opens(); };
    }

    void opens()
    {
        if (readRoom()["project"].hasProperty("name") || !bus().snapshot().queue.empty())
            return;
        ask(R"({"op":"openProject"})");
        nextStep = [this] { knowsSongs(); };
    }

    // Before the analyses the app could not order anything.
    void knowsSongs()
    {
        const auto media = bus().snapshot().media;
        if (media.size() != 3 || songsOf(readRoom()) != "Calma Forte Media")
            return;
        for (const auto &song : media)
        {
            juce::var analysis;
            App::answer(R"({"op":"readAnalysis","mediaId":")" + song.id + R"("})",
                        [&](const juce::String &reply) { analysis = juce::JSON::parse(reply)["analysis"]; });
            if (analysis["state"].toString() != "ready")
                return;
        }
        trace.step("projeto aberto e analisado");
        separatesWithoutModel([this, revision = bus().revision()] {
            nextStep = [this, revision, until = juce::Time::getMillisecondCounter() + 1500] {
                staysAsSaved(revision, until);
            };
        });
    }

    // With the separator of the app itself, in a computer that does not have the model yet.
    void separatesWithoutModel(std::function<void()> then)
    {
        const auto job = startSeparation(0);
        waitsFor(job, "failed", [this, job, then = std::move(then)] {
            const auto error = readJob(job)["error"];
            if (error["code"].toString() != "JobUnavailable" ||
                error["message"].toString() !=
                    juce::String::fromUTF8(
                        "Falta baixar o modelo que separa a voz e os instrumentos. Baixe e tente de novo."))
                return failOrder("without the model, the person reads: " + juce::JSON::toString(error, true));
            if (savedProject.getChildFile("stems").getNumberOfChildFiles(juce::File::findFilesAndDirectories) > 0)
                return failOrder("a separation without the model left something in the project");
            then();
        });
    }

    // Long enough for many updates of the Sala.
    void staysAsSaved(std::uint64_t revision, juce::uint32 until)
    {
        const auto room = readRoom();
        if (songsOf(room) != "Calma Forte Media" || static_cast<bool>(room["project"]["unsaved"]) ||
            bus().revision() != revision)
        {
            failOrder("opening the project changed it: " + juce::JSON::toString(room, true));
            return;
        }
        if (juce::Time::getMillisecondCounter() < until)
            return;
        // The songs without a file have their own time. CTest still stops the whole test.
        startTimer(30000);
        // Or the test would be heard.
        ask(R"({"op":"setOutputVolume","volumeDb":0,"muted":true})");
        keepsTheWait([this] {
            reopensWithout({"Media"}, [this] {
                playsTheOthers([this] {
                    dismisses();
                    reopensWithout({}, [this] { reopensWithout({"Calma", "Forte", "Media"}, [this] { forgets(); }); });
                });
            });
        });
    }

    // Each project has a Sala of its own, and the choice of the person is about all of them (#29).
    void keepsTheWait(std::function<void()> then)
    {
        opensEditor(true, [this, then = std::move(then)] {
            ask(R"({"op":"room","action":{"kind":"setOrderWaits","on":false}})");
            reopensWithout({}, [this, then] { opensEditor(false, then); });
        });
    }

    void opensEditor(bool waits, std::function<void()> then)
    {
        ask(R"({"op":"room","action":{"kind":"editTransition","songId":")" + readRoom()["queue"][0]["id"].toString() +
            R"("}})");
        const auto editor = readRoom()["editor"];
        if (!editor.isObject() || static_cast<bool>(editor["orderWaits"]) != waits)
            return failOrder(juce::String("the queue should ") + (waits ? "" : "not ") +
                             "wait for the editor: " + juce::JSON::toString(editor, true));
        ask(R"({"op":"room","action":{"kind":"cancelTransition"}})");
        trace.step(waits ? "a fila espera o editor" : "a fila nao espera o editor");
        then();
    }

    // Closes the project, takes the files of these songs away or puts all back, opens it, and checks what the person
    // sees (#242).
    void reopensWithout(const juce::StringArray &lost, std::function<void()> then)
    {
        const auto project = bus().snapshot();
        ask(R"({"op":"newProject"})");
        nextStep = [this, lost, project, then = std::move(then)] {
            if (readRoom()["project"].hasProperty("name") || !bus().snapshot().queue.empty())
                return;
            for (const auto &entry : project.queue)
            {
                const auto name =
                    juce::String::fromUTF8(entry.fileName.c_str()).upToLastOccurrenceOf(".", false, false);
                const auto media = std::ranges::find(project.media, *entry.mediaId, &deejai::MediaItem::id);
                const auto file = savedProject.getChildFile(juce::String::fromUTF8(media->path.c_str()));
                const auto away = profile.folder.getChildFile("away-" + file.getFileName());
                const bool isLost = lost.contains(name);
                if (isLost != away.exists() && !(isLost ? file.moveFileTo(away) : away.moveFileTo(file)))
                    return failOrder("the file of " + name + " did not move");
            }
            ask(R"({"op":"openProject"})");
            nextStep = [this, lost, project, then] {
                if (!readRoom()["project"].hasProperty("name"))
                    return;
                nextStep = [this, lost, project, then, until = juce::Time::getMillisecondCounter() + 700] {
                    opensAsSaved(lost, project, until, then);
                };
            };
        };
    }

    void opensAsSaved(const juce::StringArray &lost, const deejai::ProjectSnapshot &saved, juce::uint32 until,
                      const std::function<void()> &then)
    {
        const auto room = readRoom();
        const auto &project = room["project"];
        juce::StringArray missing;
        if (const auto *names = project["missing"].getArray())
            for (const auto &name : *names)
                missing.add(name.toString());
        missing.sort(false);
        if (missing != lost || static_cast<bool>(project["allMissing"]) != (lost.size() == int(saved.queue.size())))
            return failOrder("without the files of [" + lost.joinIntoString(", ") +
                             "] the page hears: " + juce::JSON::toString(project, true));
        const auto now = bus().snapshot();
        if (static_cast<bool>(project["unsaved"]) || now.media != saved.media || now.queue != saved.queue)
            return failOrder("opening without a file changed the project: " + juce::JSON::toString(room, true));
        // Long enough for the Sala to change it, if it would.
        if (juce::Time::getMillisecondCounter() < until)
            return;
        trace.step("projeto aberto sem " + juce::String(lost.size()) + " arquivo(s)");
        then();
    }

    juce::var readTransport()
    {
        juce::var transport;
        App::answer(R"({"op":"readTransport"})",
                    [&transport](const juce::String &reply) { transport = juce::JSON::parse(reply)["transport"]; });
        return transport;
    }

    void playsTheOthers(std::function<void()> then)
    {
        // A CI machine may have no sound device, and then nothing plays.
        if (readTransport()["output"].toString() != "ready")
            return then();
        ask(R"({"op":"room","action":{"kind":"play"}})");
        nextStep = [this, then = std::move(then)] {
            const auto transport = readTransport();
            if (transport["state"].toString() != "playing" || static_cast<juce::int64>(transport["sample"]) < 4800)
                return;
            trace.step("as outras tocam");
            ask(R"({"op":"room","action":{"kind":"pause"}})");
            then();
        };
    }

    void dismisses()
    {
        ask(R"({"op":"dismissMissingSongs"})");
        const auto project = readRoom()["project"];
        if (project.hasProperty("missing") || static_cast<bool>(project["unsaved"]))
            failOrder("the warning did not go away: " + juce::JSON::toString(project, true));
    }

    // Its media stays in the project after the person takes the song out. Without this, following the advice to add the
    // song again would not end the warning.
    void forgets()
    {
        ask(R"({"op":"room","action":{"kind":"removeSong","songId":")" + bus().snapshot().queue.back().id + R"("}})");
        nextStep = [this] {
            if (bus().snapshot().queue.size() != 2)
                return;
            ask(R"({"op":"saveProject"})");
            nextStep = [this] {
                const auto project = readRoom()["project"];
                if (static_cast<bool>(project["unsaved"]) || static_cast<bool>(project["saving"]))
                    return;
                // The file of the song that left does not come back.
                reopensWithout({}, [this] {
                    if (bus().snapshot().media.size() != 3)
                        return failOrder("the project lost the media of the song that left");
                    orderClock.stopTimer();
                    setApplicationReturnValue(0);
                    systemRequestedQuit();
                });
            };
        };
    }

    void savesBeforeSeparating()
    {
        if (songsOf(readRoom()) != "Calma Media Forte")
            return;
        ask(R"({"op":"saveProject"})");
        nextStep = [this] {
            if (!isSaved())
                return;
            trace.step("projeto salvo");
            separator->hold = true;
            separates(0, [this](const juce::String &job) { cancels(job); });
        };
    }

    bool isSaved()
    {
        const auto project = readRoom()["project"];
        return project.hasProperty("name") && !static_cast<bool>(project["unsaved"]) &&
               !static_cast<bool>(project["saving"]);
    }

    juce::String startSeparation(int song)
    {
        juce::String job;
        const auto start = juce::Time::getMillisecondCounterHiRes();
        App::answer(R"({"op":"startJob","job":{"kind":"separate_stems","mediaId":")" +
                        bus().snapshot().media[static_cast<std::size_t>(song)].id + R"("}})",
                    [&](const juce::String &reply) {
                        job = juce::JSON::parse(reply)["jobId"].toString();
                        if (job.isEmpty())
                            failOrder("the separation did not start: " + reply);
                    });
        if (juce::Time::getMillisecondCounterHiRes() - start > 100)
            failOrder("the separation took too long to start");
        return job;
    }

    juce::var readJob(const juce::String &id)
    {
        juce::var found;
        App::answer(R"({"op":"listJobs"})", [&](const juce::String &reply) {
            const auto list = juce::JSON::parse(reply)["jobs"];
            for (const auto &job : *list.getArray())
                if (job["id"].toString() == id)
                    found = job;
        });
        return found;
    }

    // Starts a separation that stays halfway, and goes on from there.
    void separates(int song, std::function<void(const juce::String &)> then)
    {
        nextStep = [this, job = startSeparation(song), then = std::move(then)] {
            if (separator->running && static_cast<double>(readJob(job)["progress"]) > 0)
                then(job);
        };
    }

    void waitsFor(const juce::String &job, const char *state, std::function<void()> then)
    {
        nextStep = [this, job, state = juce::String(state), then = std::move(then)] {
            const auto now = readJob(job);
            if (now["state"].toString() == "queued" || now["state"].toString() == "running")
                return;
            if (now["state"].toString() != state)
                return failOrder("the separation should be " + state + ": " + juce::JSON::toString(now, true));
            trace.step("separacao: " + state);
            then();
        };
    }

    void cancels(const juce::String &job)
    {
        if (startSeparation(0) != job)
            return failOrder("asking again started another separation");
        const auto revision = bus().revision();
        ask(R"({"op":"cancelJob","jobId":")" + job + R"("})");
        waitsFor(job, "cancelled", [this, revision] {
            separator->hold = false;
            waitsFor(startSeparation(0), "done", [this, revision] {
                if (stemFiles("*.flac") != 4 || hasUnfinishedStems())
                    return failOrder("the project should have the four stems of one song");
                if (bus().revision() != revision || !isSaved())
                    return failOrder("separating changed the project");
                separator->hold = true;
                separates(1, [this](const juce::String &other) { leavesHalfway(other); });
            });
        });
    }

    void leavesHalfway(const juce::String &job)
    {
        ask(R"({"op":"newProject"})");
        waitsFor(job, "cancelled", [this] {
            nextStep = [this] {
                if (readRoom()["project"].hasProperty("name"))
                    return;
                if (stemFiles("*.flac") != 4 || hasUnfinishedStems())
                    return failOrder("the project that closed kept half a separation");
                ask(R"({"op":"openProject"})");
                nextStep = [this] { closesHalfway(); };
            };
        });
    }

    void closesHalfway()
    {
        if (!isSaved() || bus().snapshot().media.size() != 3)
            return;
        separator->hold = false;
        waitsFor(startSeparation(0), "done", [this, runs = separator->runs.load()] {
            if (separator->runs != runs)
                return failOrder("the song was separated again after the project opened");
            separator->hold = true;
            separates(1, [this](const juce::String &) {
                trace.step("fechando durante uma separacao");
                orderClock.stopTimer();
                setApplicationReturnValue(0);
                systemRequestedQuit();
            });
        });
    }

    int stemFiles(const char *pattern) const
    {
        return savedProject.getChildFile("stems").findChildFiles(juce::File::findFiles, true, pattern).size();
    }

    bool hasUnfinishedStems() const
    {
        return savedProject.getChildFile("stems").getNumberOfChildFiles(juce::File::findDirectories, "*.tmp") > 0;
    }

    void finish(const juce::var &result)
    {
        trace.step("resultado recebido", page());
        // CI machines may lack a sound device, so only the answer itself is required.
        juce::var transport;
        App::answer(R"({"op":"readTransport"})",
                    [&transport](const juce::String &reply) { transport = juce::JSON::parse(reply); });
        if (!static_cast<bool>(transport["ok"]))
            std::cerr << "Transport self-test failed: " << juce::JSON::toString(transport, true) << std::endl;
        // This program runs the test jobs, but the app itself must refuse them.
        const auto prepared = App::prepareSelfTestJob({});
        const auto *refusal = std::get_if<deejai::JobError>(&prepared);
        const bool refused = refusal != nullptr && refusal->code == deejai::ErrorCode::JobUnavailable;
        if (refused && static_cast<bool>(transport["ok"]) && !synchronousChange &&
            static_cast<bool>(result["commandsOk"]) && result["screen"].size() == 0 &&
            result["version"].toString() == getApplicationVersion() && result["status"].toString() == readyMessage &&
            !closesWithoutAsking())
        {
            // A page that does not show the question, like one that stopped. Without another way to ask, the test runs
            // out of time, as the person would run out of patience.
            trace.step("pergunta fora da pagina");
            browser()->setVisible(false);
            closesWithoutAsking();
            return;
        }
        if (const auto *problems = result["screen"].getArray())
            for (const auto &problem : *problems)
                std::cerr << "Screen self-test failed (ui/selfTest/testScreen.tsx): " << problem.toString()
                          << std::endl;
        std::cerr << "Self-test failed. Commands ok: " << result["commandsOk"].toString()
                  << ", revision: " << bus().revision() << ", transaction active: " << bus().hasActiveTransaction()
                  << std::endl;
        quit();
    }

    // A test may not open the window of the system, so this answers in its place.
    void askOutsideThePage(std::function<void(deejai::ProjectControl::Choice)> done) override
    {
        askedOutside = true;
        done(deejai::ProjectControl::Choice::Cancel);
        browser()->setVisible(true);
        if (placeFasterSong())
            closeSoon.startTimer(10);
        else
            quit();
    }

    // What the X, Alt+F4 and the taskbar do in the end. The project has something that is not saved.
    bool closesWithoutAsking()
    {
        browser()->findParentComponentOfClass<juce::DocumentWindow>()->closeButtonPressed();
        const bool closed = isClosing();
        if (closed)
            std::cerr << "The app closed without asking about what is not saved" << std::endl;
        return closed;
    }

    static bool isClosing()
    {
        return juce::MessageManager::getInstance()->hasStopMessageBeenSent();
    }

    // At last, the app closes while it prepares a song at another speed. The song is long, or it would be ready first.
    bool placeFasterSong()
    {
        constexpr int seconds = 90;
        const auto name = deejai::generateId(), track = deejai::generateId();
        const auto file = savedProject.getChildFile("media/" + name + ".wav");
        return file.getParentDirectory().createDirectory().wasOk() && writeSong(file, seconds) &&
               bus()
                   .executeGroup("Song", {deejai::ImportMediaCommand{name, "media/" + name + ".wav",
                                                                     std::string(64, '0'), seconds * 48000},
                                          deejai::AddTrackCommand{track, "Song"},
                                          deejai::CreateClipCommand{.id = deejai::generateId(),
                                                                    .trackId = track,
                                                                    .mediaId = name,
                                                                    .lengthSamples = seconds * 48000,
                                                                    .speed = 1.04}})
                   .ok;
    }

    bool hasUnfinishedSong() const
    {
        return savedProject.getChildFile("cache/velocidade").getNumberOfChildFiles(juce::File::findFiles, "*.tmp") > 0;
    }

    // The page saved it while it had one song, and took the song out afterwards.
    bool opensAgain() const
    {
        deejai::ProjectSession session;
        const auto opened = session.openProject(toPath(savedProject.getFullPathName()));
        const auto project = session.bus().snapshot();
        return opened.ok && opened.missingMedia.empty() && project.media.size() == 1 && project.tracks.size() == 1;
    }

    void answer(const std::string &request, std::function<void(const juce::String &)> done) override
    {
        trace.request(request, page());
        const juce::ScopedValueSetter<bool> answering(inRequest, true);
        App::answer(request, std::move(done));
    }

    void publishChange(deejai::AppBrowser &target, std::uint64_t revision, const juce::String &text) override
    {
        publish(target, [&] { App::publishChange(target, revision, text); });
    }

    void publishJob(deejai::AppBrowser &target, const std::string &id, const juce::String &text) override
    {
        synchronousChange |= inRequest;
        App::publishJob(target, id, text);
    }

    void publishRoom(deejai::AppBrowser &target) override
    {
        publish(target, [&] { App::publishRoom(target); });
    }

    // The page must also receive a change made while it was hidden.
    template <class Send> void publish(deejai::AppBrowser &target, Send send)
    {
        synchronousChange |= inRequest;
        const bool hide = bus().revision() == 1;
        if (hide)
            target.setVisible(false);
        send();
        if (hide)
            target.setVisible(true);
    }

    deejai::JobManager::Preparation prepareSelfTestJob(const deejai::SelfTestJob &job) override
    {
        return deejai::selfTestJob(job);
    }

    juce::File profileFolder() const override
    {
        return profile.folder;
    }

    std::unique_ptr<deejai::agent::AgentLink> createAgentLink() override
    {
        return std::make_unique<FalseAgent>();
    }

    std::shared_ptr<deejai::media::StemSeparator> createStemSeparator() override
    {
        return testsStems() ? separator : App::createStemSeparator();
    }

    // Never the one of the person who runs the test, who may have the model, and then a song would take minutes.
    std::filesystem::path stemModelFolder() const override
    {
        return toPath(profile.folder.getChildFile("models").getFullPathName());
    }

    // Never the one of the person who runs the test.
    juce::File preferencesFile() const override
    {
        return profile.folder.getChildFile("preferences.xml");
    }

    // Goes away with the profile.
    std::filesystem::path projectDirectory() const override
    {
        return toPath(projects.getChildFile(bus().snapshot().id).getFullPathName());
    }

    // Never touch the user's real Roaming folder in self-tests.
    std::filesystem::path legacyProjectsRoot() const override
    {
        return {};
    }

    // A test may not open the window of the system, so this song takes the place of the choice.
    void chooseSongs(deejai::BridgeServices::SongSource,
                     std::function<void(std::optional<std::vector<std::string>>)> done) override
    {
        if (hasNoPage())
        {
            std::vector<std::string> songs;
            for (const auto &[name, level] :
                 {std::pair{"Forte", 0.8f}, std::pair{"Media", 0.1f}, std::pair{"Calma", 0.05f}})
            {
                const auto song = profile.folder.getChildFile(juce::String(name) + ".wav");
                writeSamples(song, tone(level));
                songs.push_back(song.getFullPathName().toStdString());
            }
            done(std::move(songs));
            return;
        }
        const auto song = profile.folder.getChildFile(juce::String::fromUTF8("Maré.wav"));
        writeSong(song, 1);
        done(std::vector{song.getFullPathName().toStdString()});
    }

    void chooseProjectFolder(const std::string &,
                             std::function<void(std::optional<std::filesystem::path>)> done) override
    {
        done(toPath(savedProject.getFullPathName()));
    }

    void chooseProjectToOpen(std::function<void(std::optional<std::filesystem::path>)> done) override
    {
        done(toPath(savedProject.getFullPathName()));
    }

    static bool writeSong(const juce::File &file, int seconds)
    {
        return writeSamples(file, std::vector<float>(static_cast<std::size_t>(seconds) * 48000, 0.1f));
    }

    static std::vector<float> tone(float level)
    {
        std::vector<float> samples(std::size_t{4} * 48000);
        for (std::size_t i = 0; i < samples.size(); ++i)
            samples[i] = level * std::sin(static_cast<float>(i % 480) * juce::MathConstants<float>::twoPi / 120);
        return samples;
    }

    static bool writeSamples(const juce::File &file, const std::vector<float> &samples)
    {
        const auto path = toPath(file.getFullPathName());
        deejai::media::detail::WavWriter writer;
        bool isLarge = false;
        std::string error;
        if (writer.open(path, 48000, 1, ~std::uint32_t{}, {}, error) &&
            writer.writeInterleavedFrames(samples.data(), samples.size(), error) && writer.finalize(isLarge, error))
            writer.publishNoOverwrite(path, error);
        if (!error.empty())
            std::cerr << "The song was not written: " << error << std::endl;
        return error.empty();
    }

    void reportMissingWebView() override
    {
        std::cerr << deejai::missingWebViewMessage() << std::endl;
        quit();
    }

    void timerCallback() override
    {
        trace.timeout();
        quit();
    }

    int page() const
    {
        return browser() != nullptr ? browser()->pageLoads : 0;
    }

    Trace trace;
    const deejai::TemporaryProfile profile{"deejAi-self-test"};
    const juce::File projects = profile.folder.getChildFile("Projects");
    const juce::File savedProject = profile.folder.getChildFile("Fim de tarde");
    // Left by a session that ended without saving.
    const juce::File oldSong = projects.getChildFile(deejai::generateId() + "/media/song.wav");
    // A change may only reach the page after the answer to the request that caused it.
    bool inRequest = false, synchronousChange = false;
    bool closedHalfway = false;
    // Of --self-test-stems.
    const std::shared_ptr<deejai::media::test::CopySeparator> separator =
        std::make_shared<deejai::media::test::CopySeparator>();
    // Of the tests without a page.
    std::function<void()> nextStep;
    juce::TimedCallback orderClock{[this] {
        // A step may put the next one in its place.
        const auto step = nextStep;
        step();
    }};
    bool askedOutside = false;
    std::function<void(const juce::var &)> pageShowsQuestion;
    juce::TimedCallback pressedAgain{[this] {
        if (lookingForQuestion())
            return;
        pressedAgain.stopTimer();
        pageShowsQuestion(!askedOutside);
    }};
    juce::TimedCallback closeSoon{[this] {
        closedHalfway = hasUnfinishedSong();
        if (!closedHalfway)
            return;
        closeSoon.stopTimer();
        trace.step("fechando durante um preparo");
        if (closesWithoutAsking())
            return;
        // Windows is shutting down, and JUCE says it like this. It cannot wait for the answer of the person.
        systemRequestedQuit();
        if (isClosing())
            setApplicationReturnValue(0);
    }};
};
} // namespace

START_JUCE_APPLICATION(SelfTest)
