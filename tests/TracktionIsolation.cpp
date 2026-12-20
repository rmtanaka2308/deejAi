#include "AudioVersion.h"

#if __has_include(<tracktion_engine/tracktion_engine.h>)
#error "Tracktion headers must be private to audio and probes"
#endif
