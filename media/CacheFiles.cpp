#include "CacheFiles.h"

extern "C"
{
#include <libavutil/mem.h>
#include <libavutil/murmur3.h>
}

#include <array>
#include <new>
#include <regex>
#include <system_error>

namespace deejai::media::detail
{
ContentHash::ContentHash() : state_(av_murmur3_alloc())
{
    if (!state_)
        throw std::bad_alloc();
    av_murmur3_init(state_.get());
}

void ContentHash::update(const void *data, std::size_t size) noexcept
{
    av_murmur3_update(state_.get(), static_cast<const std::uint8_t *>(data), size);
}

std::string ContentHash::hexDigest()
{
    std::array<std::uint8_t, 16> digest{};
    av_murmur3_final(state_.get(), digest.data());
    std::string text;
    for (const auto byte : digest)
        for (const int digit : {byte >> 4, byte & 15})
            text += "0123456789abcdef"[digit];
    return text;
}

void ContentHash::Release::operator()(AVMurMur3 *state) const noexcept
{
    av_free(state);
}

Pins &pins()
{
    static Pins instance;
    return instance;
}

void forEachName(const std::filesystem::path &folder,
                 const std::function<void(const std::filesystem::path &, const std::string &)> &action)
{
    std::error_code error;
    for (std::filesystem::directory_iterator it(folder, error), end; !error && it != end; it.increment(error))
        action(it->path(), pathToUtf8(it->path().filename()));
}

bool isTemporaryName(const std::string &name)
{
    static const std::regex pattern("\\.deejai-media-[0-9a-f]{32}\\.tmp");
    return std::regex_match(name, pattern);
}

std::uint64_t trimCache(std::vector<CacheItem> items, std::uint64_t limit,
                        const std::function<bool(const std::filesystem::path &)> &remove)
{
    std::ranges::sort(items, {}, [](const CacheItem &item) { return item.use.lastUse; });
    std::uint64_t total = 0;
    for (const auto &item : items)
        total += item.use.size;
    for (const auto &item : items)
    {
        if (total <= limit)
            break;
        if (!pins().contains(item.path) && remove(item.path))
            total -= item.use.size;
    }
    std::erase_if(pins().files, [](const auto &file) { return file.second.expired(); });
    return total;
}
} // namespace deejai::media::detail
