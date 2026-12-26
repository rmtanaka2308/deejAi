#include "Preferences.h"

#include "ProjectModel.h"
#include <algorithm>
#include <cmath>
#include <utility>

namespace deejai
{
namespace
{
constexpr auto volumeKey = "volumeDb", mutedKey = "muted";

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

// Not kept yet: only what the acceptance tests need to compile (#77).
chat::Preferences Preferences::chat() const
{
    return {};
}

void Preferences::setChat(const chat::Preferences &)
{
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
