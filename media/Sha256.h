#pragma once

#include <cstddef>
#include <memory>
#include <string>

struct AVSHA;

namespace deejai::media::detail
{
class Sha256
{
  public:
    // Throws std::bad_alloc.
    Sha256();

    void update(const void *data, std::size_t size) noexcept;

    // Lowercase hex. Ends the hash, so call it once.
    std::string hexDigest();

  private:
    struct Release
    {
        void operator()(AVSHA *sha) const noexcept;
    };
    std::unique_ptr<AVSHA, Release> sha_;
};
} // namespace deejai::media::detail
