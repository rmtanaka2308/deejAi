#include "AudioVersion.h"
#include <tracktion_engine/tracktion_engine.h>

namespace deejai
{
std::string tracktionVersion()
{
    return tracktion::Engine::getVersion().toStdString();
}
} // namespace deejai
