#include "AudioAnalysis.h"
#include "BeatAnalysis.h"
#include "BinaryData.h"
#include "CommandBridge.h"
#include "ImportJob.h"
#include "PlatformFile.h"
#include "PlaybackSession.h"
#include "ProjectAnalyses.h"
#include "benchmark/TimelineBenchmark.h"
#include "Version.h"
#include <algorithm>
#include <filesystem>
#include <functional>
#include <iostream>
#include <juce_gui_extra/juce_gui_extra.h>
#include <optional>
#include <utility>
#include <vector>

namespace
{
using Browser = juce::WebBrowserComponent;
const juce::String readyMessage = "Motor conectado.";

std::optional<Browser::Resource> resourceFor(const juce::String &path)
{
    const auto resource = [](const char *name, const char *mime) {
        int size = 0;
        const auto *first = reinterpret_cast<const std::byte *>(BinaryData::getNamedResource(name, size));
        return Browser::Resource{{first, first + size}, mime};
    };
    if (path == "/")
        return resource("index_html", "text/html");
    if (path == "/app.js")
        return resource("app_js", "text/javascript");
    if (path == "/app.css")
        return resource("app_css", "text/css");
    return std::nullopt;
}

std::filesystem::path toPath(const juce::String &path)
{
    return deejai::media::detail::utf8ToPath(path.toStdString());
}

// Installed beside the program, wherever that is.
std::filesystem::path beatModelPath()
{
    return toPath(juce::File::getSpecialLocation(juce::File::hostApplicationPath)
                      .getSiblingFile("models/beat_this_final0.onnx")
                      .getFullPathName());
}

// Proves that an installed copy can analyse a song, without opening a window.
bool analysisSelfTest(const juce::String &wav, const juce::String &cache)
{
    const auto result = deejai::media::analyzeAudio({toPath(wav), toPath(cache), beatModelPath(), {}});
    if (result.error)
    {
        std::cerr << (result.error->code == deejai::media::AnalyzeErrorCode::ModelUnavailable ? "ModelUnavailable: "
                                                                                              : "")
                  << result.error->message << std::endl;
        return false;
    }
    std::cerr << "ONNX Runtime " << deejai::media::beatRuntimeVersion()
              << (result.cached ? "" : "; the analysis could not be saved") << std::endl;
    return result.cached;
}

class SelfTestTrace
{
  public:
    void start()
    {
        enabled = true;
        lastAt = startedAt = juce::Time::getMillisecondCounterHiRes();
    }

    void step(const juce::String &name, int page = 0)
    {
        if (!enabled)
            return;
        lastStep = name + (page > 1 ? " (2a pagina)" : "");
        lastAt = juce::Time::getMillisecondCounterHiRes();
        std::cerr << "autoteste: " << juce::roundToInt(lastAt - startedAt) << " ms - " << lastStep << std::endl;
    }

    void request(const std::string &text, int page)
    {
        if (!enabled)
            return;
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
    bool enabled = false;
    double startedAt = 0, lastAt = 0;
    juce::String lastStep = "inicio";
    int commandPage = -1, jobPage = -1;
};

class AppBrowser final : public Browser
{
  public:
    AppBrowser(const Browser::Options &options, deejai::CommandBus &session, deejai::BridgeServices &offered,
               SelfTestTrace *selfTestTrace)
        : Browser(options), bus(session), services(offered), trace(selfTestTrace)
    {
    }

    // The answer may arrive later, while the file picker is open.
    void request(const std::string &text, std::function<void(const juce::String &)> done)
    {
        juce::ScopedValueSetter<bool> processing(inRequest, true);
        deejai::handleRequest(bus, text, services, [done = std::move(done)](std::string reply) {
            done(juce::String::fromUTF8(reply.c_str()));
        });
    }

    // Only for requests that always answer at once.
    juce::String request(const std::string &text)
    {
        juce::String answer;
        request(text, [&answer](const juce::String &reply) { answer = reply; });
        return answer;
    }

    void publish(const juce::String &text)
    {
        synchronousChange |= inRequest;
        if (isVisible())
            emitEventIfBrowserIsVisible("projectChanged", text);
        else
            pendingChange = text;
    }

    void publishJob(const std::string &id, const juce::String &text)
    {
        synchronousChange |= inRequest;
        if (isVisible())
        {
            emitEventIfBrowserIsVisible("jobChanged", text);
            return;
        }
        // Each event carries the whole job, so only the latest one matters.
        // It keeps its place, so the page receives the jobs in the order they started.
        const auto pending =
            std::find_if(pendingJobs.begin(), pendingJobs.end(), [&](const auto &item) { return item.first == id; });
        if (pending == pendingJobs.end())
            pendingJobs.emplace_back(id, text);
        else
            pending->second = text;
    }

    bool synchronousChange = false;
    // JUCE restarts its promise ids on every page, so an answer must not outlive its page.
    int pageLoads = 0;

  private:
    void visibilityChanged() override
    {
        Browser::visibilityChanged();
        // JUCE tests the component flag, independently of document.visibilityState.
        // One event suffices: a revision gap triggers a full read.
        if (isVisible() && pendingChange.isNotEmpty())
            publish(std::exchange(pendingChange, juce::String{}));
        if (isVisible())
            for (const auto &[id, text] : std::exchange(pendingJobs, {}))
                publishJob(id, text);
    }

    bool pageAboutToLoad(const juce::String &url) override
    {
        if (url != getResourceProviderRoot())
            return false;
        ++pageLoads;
        if (trace != nullptr)
            trace->step(pageLoads == 1 ? "pagina pedida" : "recarga da pagina");
        // The previous page can no longer finish its drag.
        if (bus.hasActiveTransaction())
            bus.commitTransaction();
        if (services.jobs != nullptr)
            services.jobs->transactionClosed();
        return true;
    }
    deejai::CommandBus &bus;
    deejai::BridgeServices &services;
    SelfTestTrace *trace;
    juce::String pendingChange;
    std::vector<std::pair<std::string, juce::String>> pendingJobs;
    bool inRequest = false;
    void newWindowAttemptingToLoad(const juce::String &) override
    {
    }
};

class Window final : public juce::DocumentWindow
{
  public:
    explicit Window(Browser::Options options, deejai::CommandBus &bus, deejai::BridgeServices &services,
                    const deejai::BenchmarkOptions &benchmarkOptions = {}, SelfTestTrace *selfTestTrace = nullptr)
        : DocumentWindow("deejAi", juce::Colours::darkslategrey, allButtons)
    {
        setUsingNativeTitleBar(true);
        setResizable(true, false);
        setContentOwned(new AppBrowser(options, bus, services, selfTestTrace), false);
        if (benchmarkOptions.enabled)
        {
            deejai::applyWindowModeAndFocus(this, benchmarkOptions);
        }
        else
        {
            centreWithSize(640, 400);
            setVisible(true);
        }
        if (selfTestTrace != nullptr)
            selfTestTrace->step("janela criada");
        browser().goToURL(Browser::getResourceProviderRoot());
    }

    AppBrowser &browser()
    {
        return *static_cast<AppBrowser *>(getContentComponent());
    }
    void closeButtonPressed() override
    {
        juce::JUCEApplication::getInstance()->systemRequestedQuit();
    }
};

class Application final : public juce::JUCEApplication, private juce::Timer, private juce::AsyncUpdater
{
  public:
    const juce::String getApplicationName() override
    {
        return "deejAi";
    }
    const juce::String getApplicationVersion() override
    {
        return deejai::appVersion().toString();
    }

    void initialise(const juce::String &arguments) override
    {
        if (const auto words = getCommandLineParameterArray(); words.size() == 3 && words[0] == "--self-test-analysis")
        {
            setApplicationReturnValue(analysisSelfTest(words[1], words[2]) ? 0 : 1);
            quit();
            return;
        }
        selfTest = arguments.trim() == "--self-test";
        benchmark = deejai::parseBenchmarkOptions(arguments);
        if (selfTest)
        {
            trace.start();
            setApplicationReturnValue(1);
            startTimer(30000);
        }
        else if (benchmark.enabled)
        {
            setApplicationReturnValue(1);
            startTimer(60000 + benchmark.runs * 30000);
        }
        auto options =
            Browser::Options{}
                .withNativeIntegrationEnabled()
                .withKeepPageLoadedWhenBrowserIsHidden()
                .withResourceProvider(resourceFor)
                .withInitialisationData("selfTest", selfTest)
                .withNativeFunction("projectRequest",
                                    [this](const juce::Array<juce::var> &args, auto complete) {
                                        auto text = args.size() == 1 && args[0].isString()
                                                        ? args[0].toString().toStdString()
                                                        : std::string{};
                                        if (!window)
                                        {
                                            complete(juce::var{});
                                            return;
                                        }
                                        const juce::Component::SafePointer<AppBrowser> browser(&window->browser());
                                        const auto page = browser->pageLoads;
                                        trace.request(text, page);
                                        browser->request(text, [browser, page, complete](const juce::String &reply) {
                                            // A late answer from the file picker may find the page closed or reloaded.
                                            if (browser != nullptr && browser->pageLoads == page)
                                                complete(reply);
                                        });
                                    })
                .withNativeFunction("getVersion",
                                    [this](const auto &, auto complete) {
                                        complete(getApplicationVersion());
                                        if (window != nullptr)
                                        {
                                            trace.step("versao lida", window->browser().pageLoads);
                                            window->browser().emitEventIfBrowserIsVisible("engineStatus", readyMessage);
                                        }
                                    })
                .withEventListener("interfaceReady", [this](const juce::var &payload) {
                    if (!selfTest || !window)
                        return;
                    trace.step("resultado recebido", window->browser().pageLoads);
                    // CI machines may lack a sound device, so only the answer itself is required.
                    const auto transport = juce::JSON::parse(window->browser().request(R"({"op":"readTransport"})"));
                    if (!static_cast<bool>(transport["ok"]))
                        std::cerr << "Transport self-test failed: " << juce::JSON::toString(transport, true)
                                  << std::endl;
                    if (static_cast<bool>(transport["ok"]) && !window->browser().synchronousChange &&
                        static_cast<bool>(payload["commandsOk"]) &&
                        payload["version"].toString() == getApplicationVersion() &&
                        payload["status"].toString() == readyMessage)
                        setApplicationReturnValue(0);
                    else
                        std::cerr << "Command self-test failed at revision " << bus.revision()
                                  << ", transaction active: " << bus.hasActiveTransaction() << std::endl;
                    quit();
                });
        if (benchmark.enabled)
        {
            options =
                options
                    .withNativeFunction("getBenchmarkConfig",
                                        [this](const auto &, auto complete) {
                                            complete(deejai::buildBenchmarkConfigVar(benchmark, window.get()));
                                        })
                    .withNativeFunction(
                        "getWindowState",
                        [this](const auto &, auto complete) { complete(deejai::captureWindowState(window.get())); })
                    .withNativeFunction("setAudioLoadEnabled",
                                        [this](const juce::Array<juce::var> &args, auto complete) {
                                            const bool enable = args.size() > 0 && static_cast<bool>(args[0]);
                                            if (enable)
                                            {
                                                complete(audioLoad.startSimulation());
                                            }
                                            else
                                            {
                                                complete(audioLoad.stopAndCollectStats());
                                            }
                                        })
                    .withNativeFunction("finishBenchmark", [this](const juce::Array<juce::var> &args, auto complete) {
                        const auto json = args.size() > 0 ? args[0].toString() : juce::String{};
                        const bool written =
                            json.isNotEmpty() && deejai::writeBenchmarkOutput(benchmark.outputFile, json);
                        if (!written)
                            std::cerr << "Falha ao gravar relatorio JSON em: " << benchmark.outputFile.getFullPathName()
                                      << std::endl;
                        const bool passed = args.size() > 1 && static_cast<bool>(args[1]);
                        setApplicationReturnValue(written && passed ? 0 : 1);
                        complete(written);
                        juce::MessageManager::callAsync([this] { quit(); });
                    });
        }
#if JUCE_WINDOWS
        // The profile is a disposable cache, so it must not roam. Automated modes get their own
        // folder to avoid sharing a profile with an app the user may have open.
        if (selfTest || benchmark.enabled)
            tempProfileData =
                juce::File::getSpecialLocation(juce::File::tempDirectory)
                    .getNonexistentChildFile(benchmark.enabled ? "deejAi-benchmark" : "deejAi-self-test", {}, false);
        const auto data = (selfTest || benchmark.enabled)
                              ? tempProfileData
                              : juce::File::getSpecialLocation(juce::File::windowsLocalAppData)
                                    .getChildFile("deejAi")
                                    .getChildFile("WebView2");
        options = options.withBackend(Browser::Options::Backend::webview2)
                      .withWinWebView2Options(Browser::Options::WinWebView2{}.withUserDataFolder(data));
        if (!Browser::areOptionsSupported(options))
        {
            reportMissingWebView();
            return;
        }
#endif
        startJobManager();
        // The benchmark measures the interface alone, so it does not open the sound device.
        if (!benchmark.enabled)
            startPlayback();
        services.jobs = jobs.get();
        services.transport = playback.get();
        analyses = std::make_unique<deejai::media::ProjectAnalyses>(*jobs, bus, projectDirectory(), beatModelPath());
        services.analyses = analyses.get();
        services.chooseMediaFile = [this](auto done) { chooseMediaFile(std::move(done)); };
        window = std::make_unique<Window>(options, bus, services, benchmark, &trace);
        const juce::Component::SafePointer<AppBrowser> browser(&window->browser());
        observer = bus.addObserver([this, browser, projectId = bus.snapshot().id](const deejai::ChangeEvent &event) {
            const auto text = juce::String::fromUTF8(deejai::encodeChange(bus, event, projectId).c_str());
            const bool testHidden = selfTest && event.revision == 1;
            juce::MessageManager::callAsync([browser, text, testHidden] {
                if (browser == nullptr)
                    return;
                if (testHidden)
                    browser->setVisible(false);
                browser->publish(text);
                if (testHidden)
                    browser->setVisible(true);
            });
        });
    }

    void shutdown() override
    {
        stopTimer();
        audioLoad.stopAndCollectStats();
        messageBox.close();
        bus.removeObserver(observer);
        chooser.reset();
        window.reset();
        services.chooseMediaFile = nullptr;
        services.transport = nullptr;
        services.analyses = nullptr;
        services.jobs = nullptr;
        // An answer from a picker that is still closing finds no session.
        services.picker = std::make_shared<deejai::BridgeServices::PickerState>();
        playback.reset();
        analyses.reset();
        // Waits for the running jobs to stop, so nothing can ask for another update afterwards.
        jobs.reset();
        cancelPendingUpdate();
        // WebView2 processes release the profile shortly after the window closes.
        for (int attempt = 0; attempt < 20 && tempProfileData.exists(); ++attempt)
            if (!tempProfileData.deleteRecursively())
                juce::Thread::sleep(100);
    }

  private:
    // Until the session UI opens saved projects, each untitled project owns a private directory.
    std::filesystem::path projectDirectory() const
    {
        const auto root = juce::File::getSpecialLocation(juce::File::userApplicationDataDirectory)
                              .getChildFile("deejAi/Projects")
                              .getChildFile(juce::String::fromUTF8(bus.snapshot().id.c_str()));
        return deejai::media::detail::utf8ToPath(root.getFullPathName().toStdString());
    }
    void chooseMediaFile(std::function<void(std::optional<std::string>)> done)
    {
        // Common audio and video formats. The import accepts whatever FFmpeg opens.
        chooser = std::make_unique<juce::FileChooser>(
            juce::String::fromUTF8("Escolha uma música ou um vídeo"),
            juce::File::getSpecialLocation(juce::File::userMusicDirectory),
            "*.mp3;*.wav;*.flac;*.ogg;*.opus;*.m4a;*.aac;*.aif;*.aiff;*.wma;*.mp4;*.m4v;*.mov;*.mkv;*.webm;*.avi", true,
            false, window.get());
        chooser->launchAsync(juce::FileBrowserComponent::openMode | juce::FileBrowserComponent::canSelectFiles,
                             [done = std::move(done)](const juce::FileChooser &picker) {
                                 const auto file = picker.getResult();
                                 if (file == juce::File{})
                                     done(std::nullopt);
                                 else
                                     done(file.getFullPathName().toStdString());
                             });
    }
    void startPlayback()
    {
        try
        {
            playback = std::make_unique<deejai::PlaybackSession>(
                bus, [directory = projectDirectory()](const std::string &path) {
                    return directory / deejai::media::detail::utf8ToPath(path);
                });
        }
        catch (const std::exception &e)
        {
            // The engine needs a writable temporary folder. Without it the app still opens,
            // and the bridge answers transport requests with AudioEngineUnavailable.
            std::cerr << "Playback is unavailable: " << e.what() << std::endl;
        }
    }
    void startJobManager()
    {
        deejai::JobManager::Options options;
        const auto directory = projectDirectory();
        options.prepare = [this, directory](const deejai::JobRequest &request,
                                            const deejai::CommandBus &current) -> deejai::JobManager::Preparation {
            if (std::holds_alternative<deejai::ImportJob>(request))
                return deejai::media::prepareImportJob(request, current, directory);
            if (const auto *analyze = std::get_if<deejai::AnalyzeJob>(&request); analyze && analyses)
                return analyses->prepare(*analyze);
            if (!selfTest)
                return deejai::JobError{deejai::ErrorCode::JobUnavailable, "job.kind", "Only for the self-test"};
            return deejai::selfTestJob(std::get<deejai::SelfTestJob>(request));
        };
        options.wake = [this] { triggerAsyncUpdate(); };
        options.onChange = [this](const deejai::JobStatus &status) {
            publishJob(status);
            if (analyses != nullptr)
                analyses->jobChanged(status);
        };
        jobs = std::make_unique<deejai::JobManager>(bus, std::move(options));
    }
    void publishJob(const deejai::JobStatus &status)
    {
        if (window == nullptr)
            return;
        const juce::Component::SafePointer<AppBrowser> browser(&window->browser());
        const auto text = juce::String::fromUTF8(deejai::encodeJob(status).c_str());
        // Never from inside the request that caused it.
        juce::MessageManager::callAsync([browser, id = status.id, text] {
            if (browser != nullptr)
                browser->publishJob(id, text);
        });
    }
    void handleAsyncUpdate() override
    {
        if (jobs != nullptr)
            jobs->pump();
    }
    void reportMissingWebView()
    {
        setApplicationReturnValue(1);
        const juce::String title = juce::String::fromUTF8("Falta um componente do Windows");
        const juce::String message =
            juce::String::fromUTF8("O deejAi usa o Microsoft Edge WebView2 para mostrar a interface, e ele não foi "
                                   "encontrado neste computador.\n\nInstale o WebView2 Runtime e abra o deejAi de "
                                   "novo:\nhttps://developer.microsoft.com/microsoft-edge/webview2/");
        if (selfTest || benchmark.enabled)
        {
            std::cerr << message << std::endl;
            quit();
            return;
        }
        messageBox =
            juce::NativeMessageBox::showScopedAsync(juce::MessageBoxOptions{}
                                                        .withIconType(juce::MessageBoxIconType::WarningIcon)
                                                        .withTitle(title)
                                                        .withMessage(message)
                                                        .withButton(juce::MessageBoxButtonOptions("OK", 0)
                                                                        .withRole(juce::MessageBoxButtonRole::cancel)
                                                                        .withPreferredAction()),
                                                    [](int) { quit(); });
    }
    void timerCallback() override
    {
        if (benchmark.enabled)
            std::cerr << "Tempo esgotado no benchmark da linha do tempo." << std::endl;
        if (selfTest)
            trace.timeout();
        quit();
    }
    bool selfTest = false;
    SelfTestTrace trace;
    deejai::BenchmarkOptions benchmark;
    deejai::AudioLoadSimulator audioLoad;
    juce::File tempProfileData;
    juce::ScopedMessageBox messageBox;
    deejai::CommandBus bus;
    deejai::ObserverToken observer = 0;
    std::unique_ptr<deejai::JobManager> jobs;
    std::unique_ptr<deejai::PlaybackSession> playback;
    std::unique_ptr<deejai::media::ProjectAnalyses> analyses;
    // Destroyed before the bus, so a late picker answer is dropped.
    deejai::BridgeServices services;
    std::unique_ptr<juce::FileChooser> chooser;
    std::unique_ptr<Window> window;
};
} // namespace

START_JUCE_APPLICATION(Application)
