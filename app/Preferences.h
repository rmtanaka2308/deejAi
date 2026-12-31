#pragma once

#include "Chat.h"
#include "CommandBridge.h"
#include <functional>
#include <juce_data_structures/juce_data_structures.h>
#include <string>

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

    // An agent that this version does not know is as if the person had not chosen.
    chat::Preferences chat() const;
    // It never touches the volume, and reaches the file like it.
    void setChat(const chat::Preferences &chosen);

    // Where the chat is in the page and how big. A size that makes no sense is as if the person had not chosen.
    ChatLayout chatLayout() const;
    void setChatLayout(const ChatLayout &layout);

    // Whether the automatic order of the queue waits for the open editor. It does until the person says otherwise.
    bool orderWaits() const;
    void setOrderWaits(bool on);

    // Whether the person accepted the terms of the model that separates songs. There is no way back from it.
    bool stemModelAccepted() const;
    void acceptStemModel();

    // Audio output and headphone cue preferences.
    std::string mainOutputDevice() const;
    void setMainOutputDevice(std::string device);
    std::string cueOutputDevice() const;
    void setCueOutputDevice(std::string device);
    // "mirror" (default) or "silent".
    std::string cueIdleMode() const;
    void setCueIdleMode(std::string mode);
    // Linear cue volume in [0.0, 1.0], default 0.8.
    double cueVolume() const;
    void setCueVolume(double volume);

    // Calls it now and after every change, until another one takes its place. An empty one only stops the calls.
    void applyVolumeTo(ApplyVolume apply);

  private:
    void applyVolume() const;

    juce::PropertiesFile properties;
    ApplyVolume apply;
};
} // namespace deejai
