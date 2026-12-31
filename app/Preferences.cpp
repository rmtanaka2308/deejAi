#include "Preferences.h"

#include "Accounts.h"
#include "ProjectModel.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdlib>
#include <utility>

namespace deejai
{
namespace
{
constexpr auto volumeKey = "volumeDb", mutedKey = "muted", agentKey = "chatAgent", askFirstKey = "chatAskFirst",
               claudeName = "claude", codexName = "codex", openRouterName = "openrouter",
               orderWaitsKey = "queueWaitsForEditor", placeKey = "chatPlace", heightKey = "chatHeight",
               widthKey = "chatWidth", sideName = "side", stemModelKey = "stemModelAccepted",
               accountsKey = "chatAccounts", mainOutputDeviceKey = "mainOutputDevice",
               cueOutputDeviceKey = "cueOutputDevice", cueIdleModeKey = "cueIdleMode", cueVolumeKey = "cueVolume";
constexpr double kDefaultCueVolume = 0.8;
constexpr int kAccountsVersion = 1;

// Where the choice of each agent is kept.
struct ModelKeys
{
    const char *id, *name, *effort;
};
constexpr ModelKeys claudeKeys{"chatClaudeModel", "chatClaudeModelName", "chatClaudeEffort"},
    codexKeys{"chatCodexModel", "chatCodexModelName", "chatCodexEffort"},
    openRouterKeys{"chatOpenRouterModel", "chatOpenRouterModelName", "chatOpenRouterEffort"};
constexpr std::array<std::pair<const char *, chat::Effort>, 5> efforts{{
    {"low", chat::Effort::Low},
    {"medium", chat::Effort::Medium},
    {"high", chat::Effort::High},
    {"xhigh", chat::Effort::VeryHigh},
    {"max", chat::Effort::Max},
}};

chat::Preferences::Choice readChoice(const juce::PropertiesFile &properties, const ModelKeys &keys)
{
    chat::Preferences::Choice choice;
    if (const auto id = properties.getValue(keys.id); id.isNotEmpty())
        choice.model = chat::ChosenModel{id.toStdString(), properties.getValue(keys.name, id).toStdString()};
    // A level that this version does not know is as none.
    const auto saved = properties.getValue(keys.effort);
    for (const auto &[name, effort] : efforts)
        if (saved == name)
            choice.effort = effort;
    return choice;
}

void writeChoice(juce::PropertiesFile &properties, const ModelKeys &keys, const chat::Preferences::Choice &choice)
{
    for (const auto *key : {keys.id, keys.name, keys.effort})
        properties.removeValue(key);
    if (choice.model)
    {
        properties.setValue(keys.id, juce::String::fromUTF8(choice.model->id.c_str()));
        properties.setValue(keys.name, juce::String::fromUTF8(choice.model->name.c_str()));
    }
    for (const auto &[name, effort] : efforts)
        if (choice.effort == effort)
            properties.setValue(keys.effort, name);
}

const char *nameOf(chat::Agent agent)
{
    switch (agent)
    {
    case chat::Agent::Claude:
        return claudeName;
    case chat::Agent::Codex:
        return codexName;
    case chat::Agent::OpenRouter:
        return openRouterName;
    }
    return "";
}

std::optional<chat::Agent> parseAgentName(const juce::String &name)
{
    if (name == claudeName)
        return chat::Agent::Claude;
    if (name == codexName)
        return chat::Agent::Codex;
    if (name == openRouterName)
        return chat::Agent::OpenRouter;
    return std::nullopt;
}

void readAccounts(const juce::PropertiesFile &properties, chat::Preferences &chosen)
{
    const auto raw = properties.getValue(accountsKey);
    if (raw.isEmpty())
        return;
    const auto parsed = juce::JSON::parse(raw);
    const auto *root = parsed.getDynamicObject();
    if (root == nullptr)
        return;
    const auto version = root->getProperty("version");
    if ((!version.isInt() && !version.isInt64()) || static_cast<int>(version) != kAccountsVersion)
        return;
    const auto *entries = root->getProperty("accounts").getArray();
    if (entries == nullptr)
        return;

    std::vector<chat::Account> loaded;
    std::map<Id, chat::Preferences::Choice> choices;
    for (const auto &entryVar : *entries)
    {
        const auto *obj = entryVar.getDynamicObject();
        if (obj == nullptr)
            continue;
        const auto agent = parseAgentName(obj->getProperty("agent").toString());
        if (!agent)
            continue;
        const auto id = obj->getProperty("id").toString().toStdString();
        const auto name = obj->getProperty("name").toString().toStdString();
        const auto color = obj->getProperty("color").toString().toStdString();
        const auto folder = obj->getProperty("folder").toString().toStdString();
        const bool enabled = !obj->hasProperty("enabled") || static_cast<bool>(obj->getProperty("enabled"));
        const bool isDefault = static_cast<bool>(obj->getProperty("isDefault"));
        loaded.push_back({id, *agent, name, color, folder, enabled, isDefault});

        chat::Preferences::Choice choice;
        if (const auto *model = obj->getProperty("model").getDynamicObject())
        {
            const auto modelId = model->getProperty("id").toString().toStdString();
            const auto modelName = model->getProperty("name").toString().toStdString();
            if (!modelId.empty())
                choice.model = chat::ChosenModel{modelId, modelName.empty() ? modelId : modelName};
        }
        const auto effortText = obj->getProperty("effort").toString();
        for (const auto &[effortName, effort] : efforts)
            if (effortText == effortName)
                choice.effort = effort;
        if (choice.model || choice.effort)
            choices[id] = std::move(choice);
    }

    chosen.accounts = chat::normalizeAccounts(loaded);
    const auto exists = [&](const Id &id) {
        return std::ranges::any_of(chosen.accounts, [&](const chat::Account &acc) { return acc.id == id; });
    };
    if (const auto active = root->getProperty("activeAccountId").toString().toStdString(); exists(active))
        chosen.activeAccountId = active;
    if (const auto lastClaude = root->getProperty("lastClaudeAccountId").toString().toStdString(); exists(lastClaude))
        chosen.lastClaudeAccountId = lastClaude;
    if (const auto lastCodex = root->getProperty("lastCodexAccountId").toString().toStdString(); exists(lastCodex))
        chosen.lastCodexAccountId = lastCodex;
    for (auto &[id, choice] : choices)
        if (exists(id))
            chosen.accountChoices[id] = std::move(choice);
}

void writeAccounts(juce::PropertiesFile &properties, const chat::Preferences &chosen)
{
    if (chosen.accounts.empty() && !chosen.activeAccountId && chosen.accountChoices.empty() &&
        !chosen.lastClaudeAccountId && !chosen.lastCodexAccountId)
    {
        properties.removeValue(accountsKey);
        return;
    }
    auto *root = new juce::DynamicObject();
    root->setProperty("version", kAccountsVersion);
    if (chosen.activeAccountId)
        root->setProperty("activeAccountId", juce::String::fromUTF8(chosen.activeAccountId->c_str()));
    if (chosen.lastClaudeAccountId)
        root->setProperty("lastClaudeAccountId", juce::String::fromUTF8(chosen.lastClaudeAccountId->c_str()));
    if (chosen.lastCodexAccountId)
        root->setProperty("lastCodexAccountId", juce::String::fromUTF8(chosen.lastCodexAccountId->c_str()));

    juce::Array<juce::var> entries;
    const auto accounts = chosen.accounts.empty() ? chat::defaultAccounts() : chat::normalizeAccounts(chosen.accounts);
    for (const auto &acc : accounts)
    {
        auto *obj = new juce::DynamicObject();
        obj->setProperty("id", juce::String::fromUTF8(acc.id.c_str()));
        obj->setProperty("agent", nameOf(acc.agent));
        obj->setProperty("name", juce::String::fromUTF8(acc.name.c_str()));
        obj->setProperty("color", juce::String::fromUTF8(acc.color.c_str()));
        obj->setProperty("folder", juce::String::fromUTF8(acc.folder.c_str()));
        obj->setProperty("enabled", acc.enabled);
        obj->setProperty("isDefault", acc.isDefault);
        if (const auto found = chosen.accountChoices.find(acc.id); found != chosen.accountChoices.end())
        {
            if (found->second.model)
            {
                auto *model = new juce::DynamicObject();
                model->setProperty("id", juce::String::fromUTF8(found->second.model->id.c_str()));
                model->setProperty("name", juce::String::fromUTF8(found->second.model->name.c_str()));
                obj->setProperty("model", juce::var(model));
            }
            for (const auto &[effortName, effort] : efforts)
                if (found->second.effort == effort)
                    obj->setProperty("effort", effortName);
        }
        entries.add(juce::var(obj));
    }
    root->setProperty("accounts", entries);
    properties.setValue(accountsKey, juce::JSON::toString(juce::var(root), true));
}

juce::PropertiesFile::Options fileOptions()
{
    juce::PropertiesFile::Options options;
    // Each change starts the wait again, so a drag is written once, after it stops.
    options.millisecondsBeforeSaving = 500;
    return options;
}
} // namespace

Preferences::Preferences(const juce::File &file) : properties(file, fileOptions())
{
}

double Preferences::volumeDb() const
{
    // The file may be damaged, or edited by hand.
    const double saved = properties.getDoubleValue(volumeKey);
    return std::isfinite(saved) && saved >= kMinVolumeDb && saved <= 0 ? saved : 0;
}

bool Preferences::muted() const
{
    return properties.getBoolValue(mutedKey);
}

void Preferences::setVolumeDb(double volumeDb)
{
    properties.setValue(volumeKey, std::clamp(volumeDb, kMinVolumeDb, 0.0));
    applyVolume();
}

void Preferences::setMuted(bool muted)
{
    properties.setValue(mutedKey, muted);
    applyVolume();
}

chat::Preferences Preferences::chat() const
{
    chat::Preferences chosen{.agent = parseAgentName(properties.getValue(agentKey)),
                             .askFirst = properties.getBoolValue(askFirstKey),
                             .claude = readChoice(properties, claudeKeys),
                             .codex = readChoice(properties, codexKeys),
                             .openRouter = readChoice(properties, openRouterKeys)};
    readAccounts(properties, chosen);
    return chosen;
}

void Preferences::setChat(const chat::Preferences &chosen)
{
    if (chosen.agent)
        properties.setValue(agentKey, nameOf(*chosen.agent));
    else
        properties.removeValue(agentKey);
    properties.setValue(askFirstKey, chosen.askFirst);
    writeChoice(properties, claudeKeys, chosen.claude);
    writeChoice(properties, codexKeys, chosen.codex);
    writeChoice(properties, openRouterKeys, chosen.openRouter);
    writeAccounts(properties, chosen);
}

ChatLayout Preferences::chatLayout() const
{
    const auto size = [&](const char *key) {
        const int saved = properties.getIntValue(key);
        // The limits of ChatSize in the contract, or the page would refuse the whole chat.
        return saved >= 1 && saved <= 10000 ? std::optional(saved) : std::nullopt;
    };
    return {.beside = properties.getValue(placeKey) == sideName, .height = size(heightKey), .width = size(widthKey)};
}

void Preferences::setChatLayout(const ChatLayout &layout)
{
    const auto keep = [&](const char *key, const std::optional<int> &size) {
        if (size)
            properties.setValue(key, *size);
        else
            properties.removeValue(key);
    };
    properties.setValue(placeKey, layout.beside ? sideName : "bottom");
    keep(heightKey, layout.height);
    keep(widthKey, layout.width);
}

bool Preferences::orderWaits() const
{
    // Anything but the "no" that this writes is as if the person had not chosen.
    return properties.getValue(orderWaitsKey) != "0";
}

void Preferences::setOrderWaits(bool on)
{
    properties.setValue(orderWaitsKey, on);
}

void Preferences::applyVolumeTo(ApplyVolume next)
{
    apply = std::move(next);
    applyVolume();
}

void Preferences::applyVolume() const
{
    if (apply)
        apply(volumeDb(), muted());
}

bool Preferences::stemModelAccepted() const
{
    return properties.getBoolValue(stemModelKey);
}

void Preferences::acceptStemModel()
{
    properties.setValue(stemModelKey, true);
}

std::string Preferences::mainOutputDevice() const
{
    return properties.getValue(mainOutputDeviceKey).toStdString();
}

void Preferences::setMainOutputDevice(std::string device)
{
    if (device.empty())
        properties.removeValue(mainOutputDeviceKey);
    else
        properties.setValue(mainOutputDeviceKey, juce::String::fromUTF8(device.c_str()));
}

std::string Preferences::cueOutputDevice() const
{
    return properties.getValue(cueOutputDeviceKey).toStdString();
}

void Preferences::setCueOutputDevice(std::string device)
{
    if (device.empty())
        properties.removeValue(cueOutputDeviceKey);
    else
        properties.setValue(cueOutputDeviceKey, juce::String::fromUTF8(device.c_str()));
}

std::string Preferences::cueIdleMode() const
{
    return properties.getValue(cueIdleModeKey) == "silent" ? "silent" : "mirror";
}

void Preferences::setCueIdleMode(std::string mode)
{
    properties.setValue(cueIdleModeKey, mode == "silent" ? "silent" : "mirror");
}

double Preferences::cueVolume() const
{
    if (!properties.containsKey(cueVolumeKey))
        return kDefaultCueVolume;
    const auto raw = properties.getValue(cueVolumeKey).trim();
    if (raw.isEmpty())
        return kDefaultCueVolume;
    const auto utf8 = raw.toStdString();
    char *end = nullptr;
    const double saved = std::strtod(utf8.c_str(), &end);
    if (end != utf8.c_str() + utf8.size() || !std::isfinite(saved) || saved < 0.0 || saved > 1.0)
        return kDefaultCueVolume;
    return saved;
}

void Preferences::setCueVolume(double volume)
{
    const double clamped = std::isfinite(volume) ? std::clamp(volume, 0.0, 1.0) : kDefaultCueVolume;
    properties.setValue(cueVolumeKey, clamped);
}
} // namespace deejai
