#include "Accounts.h"

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <set>

namespace deejai::chat
{
namespace
{
std::string envValue(const char *name)
{
    const char *value = std::getenv(name);
    return value && value[0] != '\0' ? std::string(value) : std::string{};
}

std::string joinHome(const std::string &home, const char *leaf)
{
    if (home.empty())
        return {};
    std::string out = home;
    if (out.back() != '/' && out.back() != '\\')
        out.push_back('/');
    return out + leaf;
}

bool isHex(char ch)
{
    return std::isxdigit(static_cast<unsigned char>(ch)) != 0;
}
} // namespace

std::vector<Account> defaultAccounts()
{
    return {
        {kDefaultClaudeAccountId, Agent::Claude, "Claude Code", kDefaultClaudeAccountColor, "", true, true},
        {kDefaultCodexAccountId, Agent::Codex, "Codex", kDefaultCodexAccountColor, "", true, true},
        {kDefaultOpenRouterAccountId, Agent::OpenRouter, "OpenRouter", kDefaultOpenRouterAccountColor, "", true, true},
    };
}

Id defaultAccountId(Agent agent)
{
    switch (agent)
    {
    case Agent::Claude:
        return kDefaultClaudeAccountId;
    case Agent::Codex:
        return kDefaultCodexAccountId;
    case Agent::OpenRouter:
        return kDefaultOpenRouterAccountId;
    }
    return {};
}

std::string trimAccountText(const std::string &text)
{
    const auto first = text.find_first_not_of(" \t\r\n");
    if (first == std::string::npos)
        return {};
    const auto last = text.find_last_not_of(" \t\r\n");
    return text.substr(first, last - first + 1);
}

std::optional<std::string> normalizeAccountColor(const std::string &color)
{
    if (color.size() != 7 || color[0] != '#')
        return std::nullopt;
    std::string out = "#";
    for (std::size_t i = 1; i < 7; ++i)
    {
        if (!isHex(color[i]))
            return std::nullopt;
        out.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(color[i]))));
    }
    return out;
}

bool isUuidString(const std::string &text)
{
    if (text.size() != 36)
        return false;
    for (std::size_t i = 0; i < 36; ++i)
    {
        if (i == 8 || i == 13 || i == 18 || i == 23)
        {
            if (text[i] != '-')
                return false;
        }
        else if (!isHex(text[i]))
        {
            return false;
        }
    }
    return true;
}

bool isAbsoluteAccountPath(const std::string &path)
{
#if defined(_WIN32)
    if (path.size() >= 3 && std::isalpha(static_cast<unsigned char>(path[0])) && path[1] == ':' &&
        (path[2] == '\\' || path[2] == '/'))
        return true;
    return path.size() >= 3 && path[0] == '\\' && path[1] == '\\';
#else
    return !path.empty() && path[0] == '/';
#endif
}

std::string normalizeFolderKey(const std::string &path)
{
    std::string out = path;
    for (char &ch : out)
        if (ch == '\\')
            ch = '/';
    while (out.size() > 1 && out.back() == '/')
    {
        if (out.size() == 3 && out[1] == ':' && std::isalpha(static_cast<unsigned char>(out[0])))
            break;
        out.pop_back();
    }
#if defined(_WIN32)
    for (char &ch : out)
        ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
#endif
    return out;
}

DefaultFolders detectDefaultFolders()
{
#if defined(_WIN32)
    const std::string home = envValue("USERPROFILE");
#else
    const std::string home = envValue("HOME");
#endif
    const std::string claudeEnv = envValue("CLAUDE_CONFIG_DIR");
    const std::string codexEnv = envValue("CODEX_HOME");
    return {
        .claude = !claudeEnv.empty() ? claudeEnv : joinHome(home, ".claude"),
        .codex = !codexEnv.empty() ? codexEnv : joinHome(home, ".codex"),
    };
}

std::optional<std::chrono::system_clock::time_point> parseIsoUtc(const std::string &text)
{
    int y = 0, mo = 0, d = 0, h = 0, mi = 0, s = 0;
    if (std::sscanf(text.c_str(), "%d-%d-%dT%d:%d:%d", &y, &mo, &d, &h, &mi, &s) != 6)
        return std::nullopt;
    if (mo < 1 || mo > 12 || d < 1 || d > 31 || h < 0 || h > 23 || mi < 0 || mi > 59 || s < 0 || s > 60)
        return std::nullopt;
    // Howard Hinnant's civil-from-days formula (UTC, locale/TZ independent).
    const std::int64_t yr = static_cast<std::int64_t>(y) - (mo <= 2 ? 1 : 0);
    const std::int64_t era = (yr >= 0 ? yr : yr - 399) / 400;
    const std::int64_t yoe = yr - era * 400;
    const std::int64_t mp = mo + (mo > 2 ? -3 : 9);
    const std::int64_t doy = (153 * mp + 2) / 5 + d - 1;
    const std::int64_t doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    const std::int64_t days = era * 146097 + doe - 719468;
    const std::int64_t secs = days * 86400 + static_cast<std::int64_t>(h) * 3600 + static_cast<std::int64_t>(mi) * 60 +
                              static_cast<std::int64_t>(s);
    return std::chrono::system_clock::time_point{std::chrono::seconds{secs}};
}

std::vector<Account> normalizeAccounts(const std::vector<Account> &input)
{
    std::vector<Account> result = defaultAccounts();
    std::set<std::string> seenIds;
    for (const auto &account : result)
        seenIds.insert(account.id);
    for (const auto &entry : input)
    {
        const auto name = trimAccountText(entry.name);
        const auto color = normalizeAccountColor(entry.color);
        if (name.empty() || !color || !isUuidString(entry.id))
            continue;
        if (const auto same = std::ranges::find(result, entry.id, &Account::id);
            same != result.end() && same->isDefault)
        {
            same->name = name;
            same->color = *color;
            same->enabled = entry.enabled;
            continue;
        }
        // OpenRouter has only the key of this computer, so only the default account.
        if (entry.isDefault || entry.agent == Agent::OpenRouter || !seenIds.insert(entry.id).second ||
            !isAbsoluteAccountPath(entry.folder))
            continue;
        result.push_back({entry.id, entry.agent, name, *color, entry.folder, entry.enabled, false});
    }
    return result;
}
} // namespace deejai::chat
