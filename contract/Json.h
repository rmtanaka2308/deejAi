#pragma once
#include <concepts>
#include <map>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

namespace deejai::wire
{
struct Error
{
    std::string code, path, message;
};
struct Json;
using Object = std::map<std::string, Json>;
using Array = std::vector<Json>;

struct Json
{
    std::variant<std::monostate, bool, double, std::string, Object, Array> value;
    bool fractional = false;
    Json() = default;
    Json(bool b) : value(b)
    {
    }
    template <std::integral T> Json(T n) : value(static_cast<double>(n))
    {
    }
    Json(double n) : value(n)
    {
    }
    Json(std::string s) : value(std::move(s))
    {
    }
    Json(const char *s) : value(std::string(s))
    {
    }
    Json(Object o) : value(std::move(o))
    {
    }
    Json(Array a) : value(std::move(a))
    {
    }
    template <class T> bool is() const
    {
        return std::holds_alternative<T>(value);
    }
    bool boolean() const
    {
        return std::get<bool>(value);
    }
    double number() const
    {
        return std::get<double>(value);
    }
    const std::string &str() const
    {
        return std::get<std::string>(value);
    }
    const Array &array() const
    {
        return std::get<Array>(value);
    }
    const Object &object() const
    {
        return std::get<Object>(value);
    }
    bool has(const std::string &key) const
    {
        return is<Object>() && object().contains(key);
    }
    const Json &operator[](const std::string &key) const
    {
        return object().at(key);
    }
};
Json parse(std::string_view text);
std::string encode(const Json &value);
std::string encodePretty(const Json &value, int indentSpaces = 2);
const Json &definitions();
void validate(const Json &value, const Json &schema, const std::string &path = "");
} // namespace deejai::wire
