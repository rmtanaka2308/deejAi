#include "Version.h"

namespace deejai
{
std::string Version::toString() const
{
    return std::to_string(major) + "." + std::to_string(minor) + "." + std::to_string(patch);
}

Version appVersion()
{
    return {APP_MAJOR, APP_MINOR, APP_PATCH};
}
} // namespace deejai
