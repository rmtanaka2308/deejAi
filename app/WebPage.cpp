#include "WebPage.h"

#include <optional>
#include <utility>

namespace deejai
{
Browser::Options pageOptions(PageFiles files, CoverLookup cover)
{
    return Browser::Options{}
        .withNativeIntegrationEnabled()
        .withKeepPageLoadedWhenBrowserIsHidden()
        .withUserAgent("deejAi/0.1 (https://github.com/rmtanaka2308/deejAi)")
        .withResourceProvider(
            [files, cover = std::move(cover)](const juce::String &path) -> std::optional<Browser::Resource> {
                if (cover && path.startsWith("/cover/"))
                {
                    const auto id = path.fromFirstOccurrenceOf("/cover/", false, false)
                                        .upToFirstOccurrenceOf("?", false, false);
                    if (id.isEmpty())
                        return std::nullopt;
                    return cover(id);
                }
                const auto resource = [files](const char *name, const char *mime) {
                    int size = 0;
                    const auto *first = reinterpret_cast<const std::byte *>(files(name, size));
                    return Browser::Resource{{first, first + size}, mime};
                };
                if (path == "/")
                    return resource("index_html", "text/html");
                if (path == "/app.js")
                    return resource("app_js", "text/javascript");
                if (path == "/app.css")
                    return resource("app_css", "text/css");
                return std::nullopt;
            });
}

bool useProfile(Browser::Options &options, const juce::File &folder)
{
#if JUCE_WINDOWS
    options = options.withBackend(Browser::Options::Backend::webview2)
                  .withWinWebView2Options(Browser::Options::WinWebView2{}.withUserDataFolder(folder));
    return Browser::areOptionsSupported(options);
#else
    juce::ignoreUnused(options, folder);
    return true;
#endif
}

juce::String missingWebViewMessage()
{
    return juce::String::fromUTF8("O deejAi usa o Microsoft Edge WebView2 para mostrar a interface, e ele não foi "
                                  "encontrado neste computador.\n\nInstale o WebView2 Runtime e abra o deejAi de "
                                  "novo:\nhttps://developer.microsoft.com/microsoft-edge/webview2/");
}

bool isAllowedHelpUrl(const juce::String &url)
{
    // The whole address, because the start of one can belong to another site.
    return url == "https://code.claude.com/docs/en/troubleshoot-install" ||
           url == "https://learn.chatgpt.com/docs/codex/cli";
}
} // namespace deejai
