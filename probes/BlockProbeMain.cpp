#include "BlockProbe.h"
#include <iostream>
#include <juce_events/juce_events.h>

int main(int argc, char **argv)
{
    juce::ScopedJuceInitialiser_GUI init;
    return runProbeCommand({argv + 1, argv + argc}, std::cout);
}
