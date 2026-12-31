#include "WebPage.h"

#include <atomic>
#include <cstring>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <unordered_map>
#include <utility>

namespace deejai
{
namespace
{
// Minimal local loopback server on 127.0.0.1:43821 for Spotify OAuth PKCE callbacks (#269).
struct SpotifyLoopback
{
    static constexpr int kPort = 43821;
    std::mutex mutex;
    std::unordered_map<std::string, std::pair<std::string, std::string>> results; // state -> {code, error}
    std::atomic<bool> listening{false};

    bool ensureListening()
    {
        bool expected = false;
        if (!listening.compare_exchange_strong(expected, true))
            return true;
        auto server = std::make_shared<juce::StreamingSocket>();
        if (!server->createListener(kPort, "127.0.0.1"))
        {
            listening.store(false);
            return false;
        }
        std::thread([this, server] {
            const auto deadline = juce::Time::getMillisecondCounterHiRes() + 180000.0;
            while (juce::Time::getMillisecondCounterHiRes() < deadline)
            {
                if (server->waitUntilReady(true, 500) <= 0)
                    continue;
                std::unique_ptr<juce::StreamingSocket> client(server->waitForNextConnection());
                if (!client)
                    continue;
                char buf[4096]{};
                const int n = client->read(buf, sizeof(buf) - 1, false);
                if (n <= 0)
                    continue;
                const auto req = juce::String::fromUTF8(buf, n);
                const auto firstLine = req.upToFirstOccurrenceOf("\r\n", false, false);
                const auto target = firstLine.fromFirstOccurrenceOf(" ", false, false)
                                        .upToFirstOccurrenceOf(" ", false, false);
                const auto query = target.fromFirstOccurrenceOf("?", false, false);
                const auto param = [&](const juce::String &name) {
                    const auto key = name + "=";
                    for (const auto &part : juce::StringArray::fromTokens(query, "&", ""))
                        if (part.startsWith(key))
                            return juce::URL::removeEscapeChars(part.substring(key.length()));
                    return juce::String{};
                };
                const auto state = param("state").toStdString();
                const auto code = param("code").toStdString();
                const auto err = param("error").toStdString();
                if (!state.empty() && (!code.empty() || !err.empty()))
                {
                    std::scoped_lock lock(mutex);
                    results[state] = {code, err};
                }
                const char *html =
                    "HTTP/1.1 200 OK\r\nContent-Type: text/html; charset=utf-8\r\nConnection: close\r\n\r\n"
                    "<!doctype html><html lang=\"pt-BR\"><body style=\"font-family:sans-serif;background:#111;color:#eee;"
                    "display:grid;place-items:center;height:100vh;margin:0\">"
                    "<div><h2>Spotify conectado!</h2><p>Pode fechar esta aba e voltar para o deejAi.</p></div>"
                    "</body></html>";
                client->write(html, static_cast<int>(std::strlen(html)));
                client->close();
                if (!state.empty() && (!code.empty() || !err.empty()))
                    break;
            }
            server->close();
            listening.store(false);
        }).detach();
        return true;
    }

    Browser::Resource jsonResponse(const std::string &body) const
    {
        const auto *first = reinterpret_cast<const std::byte *>(body.data());
        return Browser::Resource{{first, first + body.size()}, "application/json"};
    }

    std::optional<Browser::Resource> handle(const juce::String &path)
    {
        const auto query = path.fromFirstOccurrenceOf("?", false, false);
        auto state = query.fromFirstOccurrenceOf("state=", false, false).upToFirstOccurrenceOf("&", false, false);
        state = juce::URL::removeEscapeChars(state);
        if (path.startsWith("/spotify/oauth/start"))
            return ensureListening() ? std::optional(jsonResponse(R"({"ok":true})")) : std::nullopt;
        if (path.startsWith("/spotify/oauth/code"))
        {
            std::scoped_lock lock(mutex);
            if (const auto it = results.find(state.toStdString()); it != results.end())
            {
                const auto [code, err] = it->second;
                results.erase(it);
                if (!err.empty())
                    return jsonResponse(R"({"error":")" + err + R"("})");
                return jsonResponse(R"({"code":")" + code + R"("})");
            }
            return jsonResponse(R"({"pending":true})");
        }
        return std::nullopt;
    }
};
} // namespace

Browser::Options pageOptions(PageFiles files, CoverLookup cover, AudioRoute audio)
{
    auto spotify = std::make_shared<SpotifyLoopback>();
    return Browser::Options{}
        .withNativeIntegrationEnabled()
        .withKeepPageLoadedWhenBrowserIsHidden()
        .withUserAgent("deejAi/0.1 (https://github.com/rmtanaka2308/deejAi)")
        .withResourceProvider(
            [files, cover = std::move(cover), audio = std::move(audio),
             spotify](const juce::String &path) -> std::optional<Browser::Resource> {
                if (audio && path.startsWith("/audio/"))
                    return audio(path);
                if (path.startsWith("/spotify/oauth/"))
                    return spotify->handle(path);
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
                const auto cleanPath = path.upToFirstOccurrenceOf("?", false, false);
                if (cleanPath == "/")
                    return resource("index_html", "text/html");
                if (cleanPath == "/app.js")
                    return resource("app_js", "text/javascript");
                if (cleanPath == "/app.css")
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
           url == "https://learn.chatgpt.com/docs/codex/cli" ||
           url == "https://developer.spotify.com/dashboard" ||
           url.startsWith("https://accounts.spotify.com/authorize?");
}
} // namespace deejai
