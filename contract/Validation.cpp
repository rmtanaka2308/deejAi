#include "ContractData.h"
#include "Json.h"
#include <algorithm>
namespace deejai::wire
{
const Json &definitions()
{
    static const Json schema = parse(std::string_view(ContractData::v1_schema_json, ContractData::v1_schema_jsonSize));
    return schema["$defs"];
}
namespace
{
const Json &resolve(const Json &schema)
{
    return schema.has("$ref") ? definitions()[schema["$ref"].str().substr(8)] : schema;
}
std::string field(const std::string &path, const std::string &key)
{
    return path.empty() ? key : path + "." + key;
}
bool equal(const Json &a, const Json &b)
{
    return (a.is<std::string>() && b.is<std::string>() && a.str() == b.str()) ||
           (a.is<bool>() && b.is<bool>() && a.boolean() == b.boolean()) ||
           (a.is<double>() && b.is<double>() && a.number() == b.number());
}
void checkObject(const Json &v, const Json &s, const std::string &path)
{
    if (!v.is<Object>())
        throw Error{"WrongType", path, "Expected object"};
    if (s.has("required"))
        for (auto &k : s["required"].array())
            if (!v.has(k.str()))
                throw Error{"MissingField", field(path, k.str()), "Required field is missing"};
    for (auto &[k, item] : v.object())
    {
        auto p = field(path, k);
        if (s.has("properties") && s["properties"].has(k))
            validate(item, s["properties"][k], p);
        else if (s["additionalProperties"].is<Object>())
            validate(item, s["additionalProperties"], p);
        else
            throw Error{"UnknownField", p, "Unknown field"};
    }
}
// All unions use distinct constant tags. Select one branch to retain precise field errors.
void checkUnion(const Json &v, const Array &branches, const std::string &path)
{
    if (!v.is<Object>())
        throw Error{"WrongType", path, "Expected object"};
    auto &props = resolve(branches.front())["properties"];
    std::string key = props.has("op") ? "op" : props.has("kind") ? "kind" : "ok";
    auto p = field(path, key);
    if (!v.has(key))
        throw Error{"MissingField", p, "Missing discriminator"};
    if (key == "ok" ? !v[key].is<bool>() : !v[key].is<std::string>())
        throw Error{"WrongType", p, "Invalid discriminator type"};
    for (auto &branch : branches)
    {
        auto &s = resolve(branch);
        if (equal(v[key], s["properties"][key]["const"]))
            return checkObject(v, s, path);
    }
    throw Error{key == "op" ? "UnknownOperation" : "UnknownCommand", p, "Unknown " + key};
}
} // namespace
void validate(const Json &v, const Json &schema, const std::string &path)
{
    auto &s = resolve(schema);
    if (s.has("oneOf"))
        return checkUnion(v, s["oneOf"].array(), path);
    if (s.has("const"))
    {
        if (!equal(v, s["const"]))
            throw Error{"InvalidValue", path, "Unexpected constant"};
        return;
    }
    auto &type = s["type"].str();
    if (type == "object")
        return checkObject(v, s, path);
    if (type == "array")
    {
        if (!v.is<Array>())
            throw Error{"WrongType", path, "Expected array"};
        auto size = v.array().size();
        if (s.has("prefixItems") && (size != s["prefixItems"].array().size() || size != s["minItems"].number() ||
                                     size != s["maxItems"].number()))
            throw Error{"InvalidValue", path, "Invalid tuple length"};
        for (std::size_t i = 0; i < size; ++i)
            validate(v.array()[i], s.has("items") ? s["items"] : s["prefixItems"].array()[i],
                     path + "[" + std::to_string(i) + "]");
        return;
    }
    if ((type == "integer" && (!v.is<double>() || v.fractional)) || (type == "number" && !v.is<double>()) ||
        (type == "string" && !v.is<std::string>()) || (type == "boolean" && !v.is<bool>()))
        throw Error{"WrongType", path, "Expected " + type};
    if ((s.has("minimum") && v.number() < s["minimum"].number()) ||
        (s.has("maximum") && v.number() > s["maximum"].number()))
        throw Error{"OutOfRange", path, "Number outside allowed range"};
    if (s.has("enum") && std::none_of(s["enum"].array().begin(), s["enum"].array().end(),
                                      [&](const auto &item) { return equal(v, item); }))
        throw Error{"InvalidValue", path, "Expected one of " + encode(s["enum"])};
}
} // namespace deejai::wire
