#include "Mashup.h"

namespace deejai::media
{
// Only the interface exists for now, so that the acceptance tests of #482 compile.
MashupResult renderMashup(const MashupOptions &)
{
    return {MashupStatus::Error, {}, MashupError{MashupErrorCode::InternalError, "Not implemented yet"}};
}
} // namespace deejai::media
