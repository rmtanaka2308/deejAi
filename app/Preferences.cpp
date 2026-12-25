#include "Preferences.h"

namespace deejai
{
// Not implemented yet (#284): it always has the values of a new installation, and never saves nor applies them.
Preferences::Preferences(const juce::File &)
{
}

double Preferences::volumeDb() const
{
    return 0;
}

bool Preferences::muted() const
{
    return false;
}

void Preferences::setVolumeDb(double)
{
}

void Preferences::setMuted(bool)
{
}

void Preferences::applyVolumeTo(ApplyVolume)
{
}
} // namespace deejai
