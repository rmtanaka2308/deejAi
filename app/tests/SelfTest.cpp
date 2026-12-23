// The app running its own tests: the same class, with a page that sends the commands instead of the player.
//   --self-test                            opens the page and goes all the way through commands, jobs and a reload
//   --self-test-analysis <wav> <cache>     analyses a file without opening a window
#include "App.h"
#include "AudioAnalysis.h"
#include "BeatAnalysis.h"
#include "BinaryData.h"
#include "PlatformFile.h"
#include "TemporaryProfile.h"
#include <iostream>
#include <variant>

namespace
{
std::filesystem::path toPath(const juce::String &path)
{
    return deejai::media::detail::utf8ToPath(path.toStdString());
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
        if (words != juce::StringArray{"--self-test"})
        {
            std::cerr << "Uso: --self-test, ou --self-test-analysis <wav> <pasta do cache>" << std::endl;
            quit();
            return;
        }
        trace.start();
        startTimer(30000);
        App::initialise(arguments);
        if (browser() != nullptr)
            trace.step("janela criada");
    }

    void shutdown() override
    {
        stopTimer();
        App::shutdown();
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
        return options
            .withResourceProvider([this, files = options.getResourceProvider()](const juce::String &path) {
                if (path == "/")
                    trace.step(page() > 1 ? "recarga da pagina" : "pagina pedida");
                return files(path);
            })
            .withEventListener("versionRead", [this](const auto &) { trace.step("versao lida", page()); })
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
            static_cast<bool>(result["commandsOk"]) && result["version"].toString() == getApplicationVersion() &&
            result["status"].toString() == readyMessage)
            setApplicationReturnValue(0);
        else
            std::cerr << "Command self-test failed at revision " << bus.revision()
                      << ", transaction active: " << bus.hasActiveTransaction() << std::endl;
        quit();
    }

    void answer(const std::string &request, std::function<void(const juce::String &)> done) override
    {
        trace.request(request, page());
        const juce::ScopedValueSetter<bool> answering(inRequest, true);
        App::answer(request, std::move(done));
    }

    void publishChange(deejai::AppBrowser &target, std::uint64_t revision, const juce::String &text) override
    {
        synchronousChange |= inRequest;
        // The page must also receive a change made while it was hidden.
        const bool hide = revision == 1;
        if (hide)
            target.setVisible(false);
        App::publishChange(target, revision, text);
        if (hide)
            target.setVisible(true);
    }

    void publishJob(deejai::AppBrowser &target, const std::string &id, const juce::String &text) override
    {
        synchronousChange |= inRequest;
        App::publishJob(target, id, text);
    }

    deejai::JobManager::Preparation prepareSelfTestJob(const deejai::SelfTestJob &job) override
    {
        return deejai::selfTestJob(job);
    }

    juce::File profileFolder() const override
    {
        return profile.folder;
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
    // A change may only reach the page after the answer to the request that caused it.
    bool inRequest = false, synchronousChange = false;
};
} // namespace

START_JUCE_APPLICATION(SelfTest)
