#pragma once

#include <functional>
#include <juce_data_structures/juce_data_structures.h>

namespace deejai
{
// What the person chose for the app itself, kept in one file from one run to the next. It never touches the project.
// Message thread only.
class Preferences
{
  public:
    using ApplyVolume = std::function<void(double volumeDb, bool muted)>;

    // A file that is missing or damaged gives 0 dB, not muted.
    explicit Preferences(const juce::File &file);

    double volumeDb() const;
    bool muted() const;
    // Each one keeps the other. They reach the file a little after the last change, or when this is destroyed.
    void setVolumeDb(double volumeDb);
    void setMuted(bool muted);

    // Calls it now and after every change, until another one takes its place. An empty one only stops the calls.
    void applyVolumeTo(ApplyVolume apply);

  private:
    void applyVolume() const;

    juce::PropertiesFile properties;
    ApplyVolume apply;
};
} // namespace deejai
