#include "CoverArt.h"

#include "PlatformFile.h"

extern "C"
{
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
}

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <fstream>
#include <string_view>

namespace deejai::media
{
namespace
{
constexpr std::size_t kMaxCoverArtBytes = 8U * 1024U * 1024U;

struct FormatContextGuard
{
    AVFormatContext *ctx = nullptr;

    ~FormatContextGuard() noexcept
    {
        if (ctx != nullptr)
            avformat_close_input(&ctx);
    }

    FormatContextGuard() = default;
    FormatContextGuard(const FormatContextGuard &) = delete;
    FormatContextGuard &operator=(const FormatContextGuard &) = delete;
};

bool isPng(const std::uint8_t *data, std::size_t size) noexcept
{
    return size >= 4 && data[0] == 0x89 && data[1] == 'P' && data[2] == 'N' && data[3] == 'G';
}

bool isWebp(const std::uint8_t *data, std::size_t size) noexcept
{
    return size >= 12 && std::memcmp(data, "RIFF", 4) == 0 && std::memcmp(data + 8, "WEBP", 4) == 0;
}

bool isJpeg(const std::uint8_t *data, std::size_t size) noexcept
{
    return size >= 2 && data[0] == 0xFF && data[1] == 0xD8;
}

std::string_view detectMimeType(AVCodecID codecId, const std::uint8_t *data, std::size_t size) noexcept
{
    if (codecId == AV_CODEC_ID_PNG || isPng(data, size))
        return "image/png";
    if (codecId == AV_CODEC_ID_WEBP || isWebp(data, size))
        return "image/webp";
    if (codecId == AV_CODEC_ID_MJPEG || isJpeg(data, size))
        return "image/jpeg";
    return {};
}
} // namespace

std::optional<CoverArt> readCoverArt(const std::filesystem::path &path)
{
    try
    {
        if (path.empty())
            return std::nullopt;

        const std::string utf8Path = detail::pathToUtf8(path);
        if (utf8Path.empty())
            return std::nullopt;

        FormatContextGuard fmt;
        if (avformat_open_input(&fmt.ctx, utf8Path.c_str(), nullptr, nullptr) < 0 || fmt.ctx == nullptr)
            return std::nullopt;

        for (unsigned int i = 0; i < fmt.ctx->nb_streams; ++i)
        {
            const AVStream *st = fmt.ctx->streams[i];
            if (st == nullptr)
                continue;
            if ((st->disposition & AV_DISPOSITION_ATTACHED_PIC) == 0)
                continue;
            if (st->attached_pic.data == nullptr || st->attached_pic.size <= 0)
                continue;

            const auto size = static_cast<std::size_t>(st->attached_pic.size);
            if (size > kMaxCoverArtBytes)
                return std::nullopt;

            const AVCodecID codecId = st->codecpar != nullptr ? st->codecpar->codec_id : AV_CODEC_ID_NONE;
            const auto mime = detectMimeType(codecId, st->attached_pic.data, size);
            if (mime.empty())
                return std::nullopt;

            const auto *first = reinterpret_cast<const std::byte *>(st->attached_pic.data);
            return CoverArt{{first, first + size}, std::string(mime)};
        }

        return std::nullopt;
    }
    catch (...)
    {
        return std::nullopt;
    }
}

std::optional<CoverArt> readCoverArtFile(const std::filesystem::path &path)
{
    try
    {
        if (path.empty())
            return std::nullopt;
        const auto nativePath = detail::toNativeLongPath(path);
        std::error_code ec;
        const auto fileSize = std::filesystem::file_size(nativePath, ec);
        if (ec || fileSize == 0 || fileSize > kMaxCoverArtBytes)
            return std::nullopt;
        std::ifstream input(nativePath, std::ios::binary);
        if (!input)
            return std::nullopt;
        std::vector<std::byte> bytes(static_cast<std::size_t>(fileSize));
        if (!input.read(reinterpret_cast<char *>(bytes.data()), static_cast<std::streamsize>(bytes.size())))
            return std::nullopt;
        const auto mime =
            detectMimeType(AV_CODEC_ID_NONE, reinterpret_cast<const std::uint8_t *>(bytes.data()), bytes.size());
        if (mime.empty())
            return std::nullopt;
        return CoverArt{std::move(bytes), std::string(mime)};
    }
    catch (...)
    {
        return std::nullopt;
    }
}
} // namespace deejai::media
