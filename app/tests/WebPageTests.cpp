// Acceptance tests for external help URLs allowed from the setup guide (RF-10, RF-11, #456).
#include "WebPage.h"

#include <catch2/catch_test_macros.hpp>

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
