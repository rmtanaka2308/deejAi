// Acceptance tests for external help URLs allowed from the setup guide (RF-10, RF-11, #456).
#include "WebPage.h"

#include <catch2/catch_test_macros.hpp>
#include <string>
#include <string_view>

TEST_CASE("Only official setup help pages are allowed to open in the external browser", "[web_page][setup]")
{
    CHECK(deejai::isAllowedHelpUrl("https://code.claude.com/docs/en/troubleshoot-install"));
    CHECK(deejai::isAllowedHelpUrl("https://learn.chatgpt.com/docs/codex/cli"));

    CHECK_FALSE(deejai::isAllowedHelpUrl(""));
    CHECK_FALSE(deejai::isAllowedHelpUrl("http://code.claude.com/docs/en/troubleshoot-install"));
    CHECK_FALSE(deejai::isAllowedHelpUrl("https://example.com"));
    CHECK_FALSE(deejai::isAllowedHelpUrl("https://code.claude.com"));
    CHECK_FALSE(deejai::isAllowedHelpUrl("https://code.claude.com/docs/en/other"));
    CHECK_FALSE(deejai::isAllowedHelpUrl("https://code.claude.com.exemplo.com"));
    CHECK_FALSE(deejai::isAllowedHelpUrl("https://code.claude.com.exemplo.com/docs/en/troubleshoot-install"));
    CHECK_FALSE(deejai::isAllowedHelpUrl("https://code.claude.com@exemplo.com/docs/en/troubleshoot-install"));
    CHECK_FALSE(deejai::isAllowedHelpUrl("https://exemplo.com/https://code.claude.com/docs/en/troubleshoot-install"));
    CHECK_FALSE(deejai::isAllowedHelpUrl("https://learn.chatgpt.com:8443/docs/codex/cli"));
    CHECK_FALSE(deejai::isAllowedHelpUrl("https://learn.chatgpt.com/docs/codex/cli/../../other"));
    CHECK_FALSE(deejai::isAllowedHelpUrl("https://code.claude.com/docs/en/troubleshoot-install.evil.com"));
    CHECK_FALSE(deejai::isAllowedHelpUrl("https://code.claude.com/docs/en/troubleshoot-install?redirect=evil"));
    CHECK_FALSE(deejai::isAllowedHelpUrl("file:///C:/Windows/win.ini"));
    CHECK_FALSE(deejai::isAllowedHelpUrl("javascript:alert(1)"));
}

TEST_CASE("pageOptions forwards /audio/* requests including query string to AudioRoute", "[web_page][audio]")
{
    static constexpr const char kHtml[] = "<html></html>";
    const auto fakeFiles = [](const char *name, int &size) -> const char * {
        if (std::string_view(name) == "index_html")
        {
            size = static_cast<int>(sizeof(kHtml) - 1);
            return kHtml;
        }
        size = 0;
        return nullptr;
    };

    juce::String receivedPath;
    auto options =
        deejai::pageOptions(fakeFiles, {}, [&](const juce::String &path) -> std::optional<deejai::Browser::Resource> {
            receivedPath = path;
            const std::string body = R"({"ok":true})";
            const auto *first = reinterpret_cast<const std::byte *>(body.data());
            return deejai::Browser::Resource{{first, first + body.size()}, "application/json"};
        });

    const auto &provider = options.getResourceProvider();
    REQUIRE(provider != nullptr);

    const auto audioResp = provider("/audio/config?cue=Headphones&vol=0.5");
    REQUIRE(audioResp.has_value());
    CHECK(receivedPath == "/audio/config?cue=Headphones&vol=0.5");
    CHECK(audioResp->mimeType == "application/json");

    // Non-/audio/* paths still resolve normally and do not hit AudioRoute.
    receivedPath.clear();
    const auto rootResp = provider("/");
    REQUIRE(rootResp.has_value());
    CHECK(receivedPath.isEmpty());
    CHECK(rootResp->mimeType == "text/html");
}
