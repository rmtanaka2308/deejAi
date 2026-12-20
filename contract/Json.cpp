#include "Json.h"
#include "CommandExecutor.h"
#include <charconv>
#include <cmath>

namespace deejai::wire
{
namespace
{
// Reject duplicate keys, non-JSON extensions and excessive nesting before dispatch.
struct Reader
{
    std::string_view rest;
    [[noreturn]] static void fail()
    {
        throw Error{"InvalidJson", "$", "Malformed JSON"};
    }
    char peek() const
    {
        return rest.empty() ? 0 : rest.front();
    }
    bool take(char c)
    {
        if (peek() != c)
            return false;
        rest.remove_prefix(1);
        return true;
    }
    void spaces()
    {
        while (take(' ') || take('\t') || take('\n') || take('\r'))
        {
        }
    }
    unsigned hex()
    {
        unsigned code = 0;
        if (rest.size() < 4)
            fail();
        auto end = rest.data() + 4;
        auto result = std::from_chars(rest.data(), end, code, 16);
        if (result.ptr != end)
            fail();
        rest.remove_prefix(4);
        return code;
    }
    std::string string()
    {
        if (!take('"'))
            fail();
        std::string out;
        while (!take('"'))
        {
            if (static_cast<unsigned char>(peek()) < 32)
                fail();
            if (!take('\\'))
            {
                out += peek();
                rest.remove_prefix(1);
                continue;
            }
            if (take('u'))
            {
                auto cp = hex();
                if (cp >= 0xd800 && cp <= 0xdbff)
                {
                    if (!take('\\') || !take('u'))
                        fail();
                    auto low = hex();
                    if (low < 0xdc00 || low > 0xdfff)
                        fail();
                    cp = 0x10000 + ((cp - 0xd800) << 10) + (low - 0xdc00);
                }
                if (cp == 0 || (cp >= 0xdc00 && cp <= 0xdfff))
                    fail();
                out += juce::String::charToString(static_cast<juce::juce_wchar>(cp)).toStdString();
                continue;
            }
            auto pos = std::string_view("\"\\/bfnrt").find(peek());
            if (pos == std::string_view::npos)
                fail();
            out += "\"\\/\b\f\n\r\t"[pos];
            rest.remove_prefix(1);
        }
        return out;
    }
    bool digit() const
    {
        return peek() >= '0' && peek() <= '9';
    }
    void digits()
    {
        if (!digit())
            fail();
        while (digit())
            rest.remove_prefix(1);
    }
    Json number()
    {
        auto start = rest.data();
        take('-');
        if (!take('0'))
            digits();
        auto point = rest.data();
        if (take('.'))
            digits();
        auto mantissaEnd = rest.data();
        std::ptrdiff_t exponent = 0;
        // Saturate beyond the mantissa length, so a long mantissa cannot outweigh a huge exponent.
        const auto exponentLimit = mantissaEnd - start + 1000;
        if (take('e') || take('E'))
        {
            bool negative = take('-');
            if (!negative)
                take('+');
            if (!digit())
                fail();
            while (digit())
            {
                if (exponent <= exponentLimit)
                    exponent = exponent * 10 + (peek() - '0');
                rest.remove_prefix(1);
            }
            if (negative)
                exponent = -exponent;
        }
        double n = 0;
        auto result = std::from_chars(start, rest.data(), n);
        // from_chars reports both overflow and underflow as out_of_range.
        // Only the latter has magnitude below one. Keep checking the decimal
        // digits below, so an underflowed fraction still fails integer validation.
        if (result.ec == std::errc::result_out_of_range && result.ptr == rest.data())
        {
            auto first = start + (*start == '-');
            while (first != mantissaEnd && (*first == '0' || *first == '.'))
                ++first;
            const auto integerDigits = point - first + (first > point ? 1 : 0);
            if (first != mantissaEnd && integerDigits + exponent > 0)
                fail();
            n = *start == '-' ? -0.0 : 0.0;
        }
        else if (result.ec != std::errc{} || result.ptr != rest.data() || !std::isfinite(n))
            fail();
        // Inspect decimal digits too: 9007199254740990.9 rounds to an integer as a double.
        Json value(n);
        auto places = (mantissaEnd == point ? 0 : mantissaEnd - point - 1) - exponent;
        while (places > 0 && mantissaEnd > start)
        {
            char c = *--mantissaEnd;
            if (c == '.')
                continue;
            if (c > '0')
            {
                value.fractional = true;
                break;
            }
            --places;
        }
        return value;
    }
    Json read(int depth = 0)
    {
        spaces();
        if (depth > 32)
            throw Error{"TooDeep", "$", "Maximum JSON depth exceeded"};
        if (take('{'))
        {
            Object out;
            spaces();
            if (!take('}'))
            {
                do
                {
                    spaces();
                    auto key = string();
                    spaces();
                    if (!take(':'))
                        fail();
                    if (!out.emplace(std::move(key), read(depth + 1)).second)
                        fail();
                    spaces();
                } while (take(','));
                if (!take('}'))
                    fail();
            }
            return out;
        }
        if (take('['))
        {
            Array out;
            spaces();
            if (!take(']'))
            {
                do
                {
                    out.push_back(read(depth + 1));
                    spaces();
                } while (take(','));
                if (!take(']'))
                    fail();
            }
            return out;
        }
        if (peek() == '"')
            return string();
        if (rest.starts_with("true"))
        {
            rest.remove_prefix(4);
            return true;
        }
        if (rest.starts_with("false"))
        {
            rest.remove_prefix(5);
            return false;
        }
        if (rest.starts_with("null"))
        {
            rest.remove_prefix(4);
            return {};
        }
        return number();
    }
};

void quote(std::string &out, const std::string &text)
{
    out += '"';
    for (unsigned char c : text)
    {
        if (c < 32)
        {
            constexpr auto digits = "0123456789abcdef";
            out += "\\u00";
            out += digits[c / 16];
            out += digits[c % 16];
        }
        else
        {
            if (c == '"' || c == '\\')
                out += '\\';
            out += static_cast<char>(c);
        }
    }
    out += '"';
}
void writeNumber(std::string &out, double number)
{
    char buf[64];
    auto end = std::to_chars(buf, buf + 64, number).ptr;
    out.append(buf, end);
}

void write(std::string &out, const Json &v)
{
    if (v.is<Object>())
    {
        out += '{';
        for (auto &[key, item] : v.object())
        {
            if (out.back() != '{')
                out += ',';
            quote(out, key);
            out += ':';
            write(out, item);
        }
        out += '}';
    }
    else if (v.is<Array>())
    {
        out += '[';
        for (auto &item : v.array())
        {
            if (out.back() != '[')
                out += ',';
            write(out, item);
        }
        out += ']';
    }
    else if (v.is<std::string>())
        quote(out, v.str());
    else if (v.is<double>())
        writeNumber(out, v.number());
    else if (v.is<bool>())
        out += v.boolean() ? "true" : "false";
    else
        out += "null";
}

void writePretty(std::string &out, const Json &v, int indentSpaces, int depth)
{
    if (v.is<Object>())
    {
        const auto &obj = v.object();
        if (obj.empty())
        {
            out += "{}";
            return;
        }
        out += "{\n";
        bool first = true;
        for (const auto &[key, item] : obj)
        {
            if (!first)
                out += ",\n";
            first = false;
            out.append(static_cast<std::size_t>((depth + 1) * indentSpaces), ' ');
            quote(out, key);
            out += ": ";
            writePretty(out, item, indentSpaces, depth + 1);
        }
        out += '\n';
        out.append(static_cast<std::size_t>(depth * indentSpaces), ' ');
        out += '}';
    }
    else if (v.is<Array>())
    {
        const auto &arr = v.array();
        if (arr.empty())
        {
            out += "[]";
            return;
        }
        out += "[\n";
        for (std::size_t i = 0; i < arr.size(); ++i)
        {
            if (i > 0)
                out += ",\n";
            out.append(static_cast<std::size_t>((depth + 1) * indentSpaces), ' ');
            writePretty(out, arr[i], indentSpaces, depth + 1);
        }
        out += '\n';
        out.append(static_cast<std::size_t>(depth * indentSpaces), ' ');
        out += ']';
    }
    else if (v.is<std::string>())
        quote(out, v.str());
    else if (v.is<double>())
        writeNumber(out, v.number());
    else if (v.is<bool>())
        out += v.boolean() ? "true" : "false";
    else
        out += "null";
}
} // namespace
Json parse(std::string_view text)
{
    if (!internal::isValidUtf8Text(text))
        throw Error{"InvalidUtf8", "$", "Expected UTF-8 without NUL bytes"};
    Reader r{text};
    auto result = r.read();
    r.spaces();
    if (!r.rest.empty())
        Reader::fail();
    return result;
}
std::string encode(const Json &value)
{
    std::string out;
    write(out, value);
    return out;
}
std::string encodePretty(const Json &value, int indentSpaces)
{
    if (indentSpaces <= 0)
        return encode(value);
    std::string out;
    writePretty(out, value, indentSpaces, 0);
    return out;
}
} // namespace deejai::wire
