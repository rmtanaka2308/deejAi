#pragma once

#include "ChatControl.h"

#include <chrono>
#include <optional>
#include <string>
#include <vector>

namespace deejai::chat
{
struct DefaultFolders
{
    std::string claude{};
    std::string codex{};
};

std::vector<Account> defaultAccounts();
Id defaultAccountId(Agent agent);
std::string trimAccountText(const std::string &text);
// Lowercase #rrggbb when valid, or nullopt otherwise.
std::optional<std::string> normalizeAccountColor(const std::string &color);
bool isUuidString(const std::string &text);
bool isAbsoluteAccountPath(const std::string &path);
// Normalized comparison key: forward slashes, no trailing slash (except root), lowercase on Windows.
std::string normalizeFolderKey(const std::string &path);
// Known default folders from startup env vars (CLAUDE_CONFIG_DIR / CODEX_HOME) or home directory.
DefaultFolders detectDefaultFolders();
// Parses an ISO 8601 UTC timestamp such as "2026-12-26T21:30:00Z".
std::optional<std::chrono::system_clock::time_point> parseIsoUtc(const std::string &text);
// Ensures both built-in default accounts exist and removes invalid or duplicate entries.
std::vector<Account> normalizeAccounts(const std::vector<Account> &input);
} // namespace deejai::chat
