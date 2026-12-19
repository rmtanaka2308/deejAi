#include "BinaryData.h"
#include "Version.h"
#include <iostream>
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
                                        if (window != nullptr)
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
        // The profile is a disposable cache, so it must not roam. The self-test gets its own
        // folder to avoid sharing a profile with an app the user may have open.
        if (selfTest)
            selfTestData = juce::File::getSpecialLocation(juce::File::tempDirectory)
                               .getNonexistentChildFile("deejAi-self-test", {}, false);
        const auto data = selfTest ? selfTestData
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
        window = std::make_unique<Window>(options);
    }

    void shutdown() override
    {
        stopTimer();
        messageBox.close();
        window.reset();
        // WebView2 processes release the profile shortly after the window closes.
        for (int attempt = 0; attempt < 20 && selfTestData.exists(); ++attempt)
            if (!selfTestData.deleteRecursively())
                juce::Thread::sleep(100);
    }

  private:
    void reportMissingWebView()
    {
        setApplicationReturnValue(1);
        const juce::String title = juce::String::fromUTF8("Falta um componente do Windows");
        const juce::String message =
            juce::String::fromUTF8("O deejAi usa o Microsoft Edge WebView2 para mostrar a interface, e ele não foi "
                                   "encontrado neste computador.\n\nInstale o WebView2 Runtime e abra o deejAi de "
                                   "novo:\nhttps://developer.microsoft.com/microsoft-edge/webview2/");
        if (selfTest)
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
        quit();
    }
    bool selfTest = false;
    juce::File selfTestData;
    juce::ScopedMessageBox messageBox;
    std::unique_ptr<Window> window;
};
} // namespace

START_JUCE_APPLICATION(Application)
