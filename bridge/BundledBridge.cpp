#include "BundledBridge.h"

#include <juce_core/juce_core.h>

namespace deejai
{
BridgeProcessConfig bundledBridge()
{
#if JUCE_WINDOWS
    constexpr const char *nodePath = "node/node.exe";
#else
    constexpr const char *nodePath = "node/node";
#endif
    const auto program = juce::File::getSpecialLocation(juce::File::hostApplicationPath);
    BridgeProcessConfig config;
    config.nodeExecutable = program.getSiblingFile(nodePath).getFullPathName().toStdString();
    config.scriptPath = program.getSiblingFile("bridge/process.ts").getFullPathName().toStdString();
    return config;
}
} // namespace deejai
