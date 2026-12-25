#pragma once

#include "BridgeProcess.h"

namespace deejai
{
// The Node and the bridge that go with the app, in the folder of the program that is running: node/ and
// bridge/. Never the Node of the computer nor the source folder, so what was tested is what runs.
// If a file is missing, BridgeProcess::start() returns false and lastCrash() says which one.
BridgeProcessConfig bundledBridge();
} // namespace deejai
