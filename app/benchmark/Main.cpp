// Measures how the timeline draws inside the WebView (docs/relatorios/f0-3-linha-do-tempo.md). It needs neither the
// project nor the engine, so it has only the window and the page.
//   deejAi-benchmark [--size=1280x720|maximized] [--runs=5] [--label=<text>] [--output=<file.json>]
#include "BinaryData.h"
#include "TemporaryProfile.h"
#include "TimelineBenchmark.h"
#include "Version.h"
#include "WebPage.h"
#include <iostream>
#include <memory>

namespace
{
class Window final : public juce::DocumentWindow
{
  public:
    explicit Window(const deejai::Browser::Options &options)
        : DocumentWindow("deejAi", juce::Colours::darkslategrey, allButtons)
    {
        setUsingNativeTitleBar(true);
        setResizable(true, false);
        setContentOwned(new deejai::Browser(options), false);
    }

    void closeButtonPressed() override
    {
        juce::JUCEApplication::getInstance()->systemRequestedQuit();
    }
};

class Benchmark final : public juce::JUCEApplication, private juce::Timer
{
  public:
    const juce::String getApplicationName() override
    {
        return "deejAi-benchmark";
    }

    const juce::String getApplicationVersion() override
    {
        return deejai::appVersion().toString();
    }

    void initialise(const juce::String &arguments) override
    {
        benchmark = deejai::parseBenchmarkOptions(arguments);
        setApplicationReturnValue(1);
        startTimer(60000 + benchmark.runs * 30000);
        auto options =
            deejai::pageOptions(BinaryData::getNamedResource)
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
                                            complete(audioLoad.startSimulation());
                                        else
                                            complete(audioLoad.stopAndCollectStats());
                                    })
                .withNativeFunction("finishBenchmark", [this](const juce::Array<juce::var> &args, auto complete) {
                    const auto json = args.size() > 0 ? args[0].toString() : juce::String{};
                    const bool written = json.isNotEmpty() && deejai::writeBenchmarkOutput(benchmark.outputFile, json);
                    if (!written)
                        std::cerr << "Falha ao gravar relatorio JSON em: " << benchmark.outputFile.getFullPathName()
                                  << std::endl;
                    const bool passed = args.size() > 1 && static_cast<bool>(args[1]);
                    setApplicationReturnValue(written && passed ? 0 : 1);
                    complete(written);
                    juce::MessageManager::callAsync([] { quit(); });
                });
        if (!deejai::useProfile(options, profile.folder))
        {
            std::cerr << deejai::missingWebViewMessage() << std::endl;
            quit();
            return;
        }
        window = std::make_unique<Window>(options);
        deejai::applyWindowModeAndFocus(window.get(), benchmark);
        static_cast<deejai::Browser *>(window->getContentComponent())
            ->goToURL(deejai::Browser::getResourceProviderRoot());
    }

    void shutdown() override
    {
        stopTimer();
        audioLoad.stopAndCollectStats();
        window.reset();
        profile.remove();
    }

  private:
    void timerCallback() override
    {
        std::cerr << "Tempo esgotado no benchmark da linha do tempo." << std::endl;
        quit();
    }

    deejai::BenchmarkOptions benchmark;
    deejai::AudioLoadSimulator audioLoad;
    const deejai::TemporaryProfile profile{"deejAi-benchmark"};
    std::unique_ptr<Window> window;
};
} // namespace

START_JUCE_APPLICATION(Benchmark)
