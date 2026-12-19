#pragma once

#include "ProjectModel.h"
#include "StorageTypes.h"

#include <optional>
#include <string>
#include <string_view>

namespace deejai::storage
{
struct SerializeResult
{
    bool ok = false;
    std::string jsonText;
    std::optional<StorageError> error;

    explicit operator bool() const noexcept
    {
        return ok;
    }
};

struct DeserializeResult
{
    bool ok = false;
    ProjectSnapshot snapshot;
    std::optional<StorageError> error;

    explicit operator bool() const noexcept
    {
        return ok;
    }
};

// Serializes `snapshot` into pretty-printed, key-sorted UTF-8 JSON using the
// shared contract encoder and schema validator. Refuses any value that cannot
// be represented losslessly in JSON (e.g., integers outside [-(2^53-1), 2^53-1]
// or non-finite doubles) without rounding.
SerializeResult serializeProject(const ProjectSnapshot &snapshot);

// Parses, version-checks, migrates (when older versions exist in the future),
// schema-validates (rejecting unknown fields), and decodes a projeto.json payload
// into a ProjectSnapshot. Semantic model invariants are checked by
// CommandBus::fromSnapshot().
DeserializeResult deserializeProject(std::string_view text);
} // namespace deejai::storage
