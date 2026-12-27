#include "Preferences.h"

#include "ProjectModel.h"
#include <algorithm>
#include <cmath>
#include <utility>

namespace deejai
{
namespace
{
constexpr auto volumeKey = "volumeDb", mutedKey = "muted", agentKey = "chatAgent", askFirstKey = "chatAskFirst",
               claudeName = "claude", codexName = "codex", orderWaitsKey = "queueWaitsForEditor";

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
    const auto saved = properties.getValue(agentKey);
    chat::Preferences chosen{.askFirst = properties.getBoolValue(askFirstKey)};
    if (saved == claudeName)
        chosen.agent = chat::Agent::Claude;
    else if (saved == codexName)
        chosen.agent = chat::Agent::Codex;
    return chosen;
}

void Preferences::setChat(const chat::Preferences &chosen)
{
    if (chosen.agent)
        properties.setValue(agentKey, *chosen.agent == chat::Agent::Claude ? claudeName : codexName);
    else
        properties.removeValue(agentKey);
    properties.setValue(askFirstKey, chosen.askFirst);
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
} // namespace deejai
