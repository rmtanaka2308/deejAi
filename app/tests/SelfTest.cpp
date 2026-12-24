// The app running its own tests: the same class, with a page that sends the commands instead of the player.
//   --self-test                            opens the page and goes all the way through commands, jobs and a reload
//   --self-test-player                     the same, with the tests of the player instead of the ones of the queue
//   --self-test-change                     the same, with the tests of the bars during a change
//   --self-test-sound                      the same, with songs that play, on a device that nobody hears
//   --self-test-analysis <wav> <cache>     analyses a file without opening a window
#include "App.h"
#include "AudioAnalysis.h"
#include "BeatAnalysis.h"
#include "BinaryData.h"
#include "PlatformFile.h"
#include "ProjectSession.h"
#include "SilentDevice.h"
#include "TemporaryProfile.h"
#include "WavWriter.h"
#include <iostream>
#include <numbers>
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
        const juce::StringArray parts{"--self-test", "--self-test-player", "--self-test-change", "--self-test-sound"};
        if (words.size() != 1 || !parts.contains(words[0]))
        {
            std::cerr << "Uso: --self-test[-player|-change|-sound] ou --self-test-analysis <wav> <cache>" << std::endl;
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
        if (browser() != nullptr)
            trace.step("janela criada");
    }

    void shutdown() override
    {
        stopTimer();
        closeSoon.stopTimer();
        const auto unsaved = toFile(projectDirectory());
        App::shutdown();
        // Windows refuses to delete an open file, so nothing of the app may still be using one.
        if (closedHalfway &&
            (hasUnfinishedSong() || !opensAgain() || !savedProject.deleteRecursively() || !unsaved.deleteRecursively()))
        {
            std::cerr << "The app closed with files of the project still in use, or did not save it whole" << std::endl;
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

    // Which tests of the screen the page runs. Without a name, the ones of the queue.
    juce::String testedPart() const
    {
        return getCommandLineParameterArray()[0].fromFirstOccurrenceOf("--self-test-", false, false);
    }

    // The computer of the test may have no sound device, or somebody listening to it.
    std::unique_ptr<deejai::PlaybackSession> openPlayback(deejai::PlaybackEngine::ResolvePath resolve,
                                                          deejai::PlaybackEngine::FindStretched findStretched) override
    {
        if (testedPart() != "sound")
            return App::openPlayback(std::move(resolve), std::move(findStretched));
        return std::make_unique<deejai::PlaybackSession>(
            bus(), std::move(resolve), std::make_unique<deejai::SilentDevices>(), std::move(findStretched));
    }

    deejai::Browser::Options browserOptions() override
    {
        const auto options = App::browserOptions();
        const auto part = testedPart();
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

    // Goes away with the profile.
    std::filesystem::path projectDirectory() const override
    {
        return toPath(projects.getChildFile(bus().snapshot().id).getFullPathName());
    }

    // A test may not open the window of the system, so these songs take the place of the choice. The ones of the folder
    // are for ui/selfTest/testSound.ts: one goes from the lowest sounds to the highest, and the other is in the middle.
    void chooseSongs(deejai::BridgeServices::SongSource source,
                     std::function<void(std::optional<std::vector<std::string>>)> done) override
    {
        if (source == deejai::BridgeServices::SongSource::Folder)
        {
            const auto rises = profile.folder.getChildFile("Sobe.wav"),
                       middle = profile.folder.getChildFile("Meio.wav");
            writeSong(rises, 10, [](double second) { return tone(second < 4 ? 60 : 9000, second); });
            writeSong(middle, 8, [](double second) { return tone(700, second); });
            return done(std::vector{rises.getFullPathName().toStdString(), middle.getFullPathName().toStdString()});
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

    static float tone(double hz, double second)
    {
        return 0.25f * static_cast<float>(std::sin(2 * std::numbers::pi * hz * second));
    }

    // Without a sound, it is a constant level.
    static bool writeSong(const juce::File &file, int seconds, const std::function<float(double)> &sound = {})
    {
        const auto path = toPath(file.getFullPathName());
        deejai::media::detail::WavWriter writer;
        std::vector<float> samples(static_cast<std::size_t>(seconds) * 48000, 0.1f);
        for (std::size_t i = 0; sound && i < samples.size(); ++i)
            samples[i] = sound(static_cast<double>(i) / 48000);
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
