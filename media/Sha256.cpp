#include "Sha256.h"

extern "C"
{
#include <libavutil/mem.h>
#include <libavutil/sha.h>
}

#include <array>
#include <cstdint>
#include <new>

namespace deejai::media::detail
{
void Sha256::Release::operator()(AVSHA *sha) const noexcept
{
    av_free(sha);
}

Sha256::Sha256() : sha_(av_sha_alloc())
{
    // av_sha_init only fails for a digest size that does not exist.
    if (!sha_ || av_sha_init(sha_.get(), 256) < 0)
        throw std::bad_alloc();
}

void Sha256::update(const void *data, std::size_t size) noexcept
{
    av_sha_update(sha_.get(), static_cast<const std::uint8_t *>(data), size);
}

std::string Sha256::hexDigest()
{
    std::array<std::uint8_t, 32> digest{};
    av_sha_final(sha_.get(), digest.data());

    static constexpr char kHex[] = "0123456789abcdef";
    std::string hex;
    hex.reserve(2 * digest.size());
    for (const std::uint8_t byte : digest)
    {
        hex.push_back(kHex[byte >> 4U]);
        hex.push_back(kHex[byte & 0xFU]);
    }
    return hex;
}
} // namespace deejai::media::detail
