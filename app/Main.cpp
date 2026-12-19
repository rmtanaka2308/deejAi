#include "BinaryData.h"
#include "Version.h"
#include <juce_gui_extra/juce_gui_extra.h>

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

class AppBrowser final : public Browser
{
  public:
    using Browser::Browser;

  private:
    bool pageAboutToLoad(const juce::String &url) override
    {
        return url == getResourceProviderRoot();
    }
    void newWindowAttemptingToLoad(const juce::String &) override
    {
    }
};

class Window final : public juce::DocumentWindow
{
  public:
    explicit Window(Browser::Options options) : DocumentWindow("deejAi", juce::Colours::darkslategrey, allButtons)
    {
        setUsingNativeTitleBar(true);
        setContentOwned(new AppBrowser(options), false);
        centreWithSize(640, 400);
        setVisible(true);
        browser().goToURL(Browser::getResourceProviderRoot());
    }

    Browser &browser()
    {
        return *static_cast<AppBrowser *>(getContentComponent());
    }
    void closeButtonPressed() override
    {
        juce::JUCEApplication::getInstance()->systemRequestedQuit();
    }
};

class Application final : public juce::JUCEApplication, private juce::Timer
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
        selfTest = arguments.trim() == "--self-test";
        if (selfTest)
        {
            setApplicationReturnValue(1);
            startTimer(30000);
        }
        auto options =
            Browser::Options{}
                .withNativeIntegrationEnabled()
                .withResourceProvider(resourceFor)
                .withNativeFunction("getVersion",
                                    [this](const auto &, auto complete) {
                                        complete(getApplicationVersion());
                                        window->browser().emitEventIfBrowserIsVisible("engineStatus", readyMessage);
                                    })
                .withEventListener("interfaceReady", [this](const juce::var &payload) {
                    if (selfTest && payload["version"].toString() == getApplicationVersion() &&
                        payload["status"].toString() == readyMessage)
                    {
                        setApplicationReturnValue(0);
                        quit();
                    }
                });
#if JUCE_WINDOWS
        const auto data = juce::File::getSpecialLocation(juce::File::userApplicationDataDirectory)
                              .getChildFile("deejAi")
                              .getChildFile("WebView2");
        options = options.withBackend(Browser::Options::Backend::webview2)
                      .withWinWebView2Options(Browser::Options::WinWebView2{}.withUserDataFolder(data));
        if (!Browser::areOptionsSupported(options))
        {
            setApplicationReturnValue(1);
            quit();
            return;
        }
#endif
        window = std::make_unique<Window>(options);
    }

    void shutdown() override
    {
        stopTimer();
        window.reset();
    }

  private:
    void timerCallback() override
    {
        quit();
    }
    bool selfTest = false;
    std::unique_ptr<Window> window;
};
} // namespace

START_JUCE_APPLICATION(Application)
