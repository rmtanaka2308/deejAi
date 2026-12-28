#include "App.h"
#include "BinaryData.h"

namespace
{
class DeejAi final : public deejai::App
{
  public:
    DeejAi() : App(BinaryData::getNamedResource)
    {
    }
};
int  probe=0;
} // namespace

START_JUCE_APPLICATION(DeejAi)
