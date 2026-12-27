#include "SoakRunner.h"
#include <atomic>
#include <csignal>
#include <iostream>
#include <juce_events/juce_events.h>

namespace
{
std::atomic_flag interrupted{};
}

int main(int argc, char **argv)
{
    juce::ScopedJuceInitialiser_GUI init;
    // Leave joining the audio worker and removing the temporary project to the normal shutdown path.
    std::signal(SIGINT, [](int) { interrupted.test_and_set(); });
    std::signal(SIGTERM, [](int) { interrupted.test_and_set(); });
#ifdef SIGBREAK
    std::signal(SIGBREAK, [](int) { interrupted.test_and_set(); });
#endif
    return runSoakCommand({argv + 1, argv + argc}, std::cout, [] { return interrupted.test(); });
}
