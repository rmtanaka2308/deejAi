// Opens the bridge the way the app will and prints what came of it, as one line of JSON. The test in
// app/tests/bundledBridge.test.mjs runs it from a copy of the folder of the app.
#include "BundledBridge.h"

#include <juce_core/juce_core.h>

#include <iostream>
#include <string>

int main()
{
    std::string reply;
    juce::WaitableEvent replied;
    deejai::BridgeProcess bridge(deejai::bundledBridge());
    bridge.onEvent([&](const std::string &line) {
        reply = line;
        replied.signal();
    });

    if (bridge.start() && bridge.sendLine(R"({"id":"hello","op":"ping"})") && replied.wait(10000))
    {
        bridge.stop();
        std::cout << R"({"reply":)" << reply << "}" << std::endl;
        return 0;
    }

    auto *error = new juce::DynamicObject();
    if (const auto crash = bridge.lastCrash())
    {
        error->setProperty("code", juce::String::fromUTF8(crash->code.c_str()));
        error->setProperty("message", juce::String::fromUTF8(crash->message.c_str()));
        error->setProperty("hint", juce::String::fromUTF8(crash->hint.c_str()));
    }
    auto *result = new juce::DynamicObject();
    result->setProperty("error", juce::var(error));
    std::cout << juce::JSON::toString(juce::var(result), true) << std::endl;
    return 0;
}
