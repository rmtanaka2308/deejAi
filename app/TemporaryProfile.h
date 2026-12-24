#pragma once

#include <juce_core/juce_core.h>

namespace deejai
{
// A WebView2 profile for one run of a test program, so it never shares one with an app the person may have open.
class TemporaryProfile
{
  public:
    explicit TemporaryProfile(const juce::String &name)
        : folder(juce::File::getSpecialLocation(juce::File::tempDirectory).getNonexistentChildFile(name, {}, false))
    {
        // WebView2 creates it when the window opens, and WebKitGTK never does.
        folder.createDirectory();
    }

    // Call after closing the window. WebView2 processes release the profile shortly after that.
    void remove() const
    {
        for (int attempt = 0; attempt < 20 && folder.exists(); ++attempt)
            if (!folder.deleteRecursively())
                juce::Thread::sleep(100);
    }

    const juce::File folder;
};
} // namespace deejai
