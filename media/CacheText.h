#pragma once

#include "PlatformFile.h"

#include <charconv>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

namespace deejai::media::detail
{
// The small JSON files that say what is in a cache. The writer and the reader walk the same function of the caller, so
// the layout of each file exists in one place only.
class CacheTextWriter
{
  public:
    std::string out;

    void text(std::string_view text)
    {
        out += text;
    }

    template <class T> void number(T value)
    {
        // The shortest digits that read back as the same value. The longest double takes 24.
        char buffer[32];
        out.append(buffer, std::to_chars(buffer, buffer + sizeof(buffer), value).ptr);
    }

    template <class T> void enumerator(T value)
    {
        number(static_cast<int>(value));
    }

    template <class T, class Each> void list(const std::vector<T> &items, Each each)
    {
        text("[");
        for (const auto &item : items)
        {
            if (&item != items.data())
                text(", ");
            each(item);
        }
        text("]");
    }

    template <class T, class Each> void optional(const std::optional<T> &item, Each each)
    {
        if (item)
            each(*item);
        else
            text("null");
    }
};

// Not a JSON parser: it only follows text written by CacheTextWriter, and stops at the first difference.
class CacheTextReader
{
  public:
    std::string_view rest;
    bool ok = true;

    void text(std::string_view expected)
    {
        ok = ok && rest.starts_with(expected);
        if (ok)
            rest.remove_prefix(expected.size());
    }

    // The writer has no string with a quote inside.
    void text(std::string &value)
    {
        value = rest.substr(0, rest.find('"'));
        text(std::string_view(value));
    }

    template <class T> void number(T &value)
    {
        const auto [end, error] = std::from_chars(rest.data(), rest.data() + rest.size(), value);
        ok = ok && error == std::errc{};
        if (ok)
            rest.remove_prefix(static_cast<std::size_t>(end - rest.data()));
    }

    template <class T> void enumerator(T &value)
    {
        int index = 0;
        number(index);
        value = static_cast<T>(index);
    }

    template <class T, class Each> void list(std::vector<T> &items, Each each)
    {
        text("[");
        while (ok && !rest.starts_with(']'))
        {
            if (!items.empty())
                text(", ");
            each(items.emplace_back());
        }
        text("]");
    }

    template <class T, class Each> void optional(std::optional<T> &item, Each each)
    {
        if (rest.starts_with("null"))
            text("null");
        else
            each(item.emplace());
    }
};

// Empty when it cannot be read or is larger than the limit.
inline std::optional<std::string> readSmallFile(const std::filesystem::path &path, std::uint64_t maxBytes)
{
    SourceFile file;
    std::string error;
    if (!file.open(path, error) || file.size() > maxBytes)
        return {};
    std::string text(static_cast<std::size_t>(file.size()), '\0');
    for (std::size_t position = 0; position < text.size();)
    {
        std::size_t got = 0;
        if (!file.read(text.data() + position, text.size() - position, got, error) || got == 0)
            return {};
        position += got;
    }
    return text;
}
} // namespace deejai::media::detail
