#include "ProjectCodec.h"

#include "Json.h"
#include "Snapshot.h"

#include <cmath>
#include <limits>
#include <vector>

namespace deejai::storage
{
namespace
{
bool isSafeJsonInteger(std::int64_t value) noexcept
{
    return value >= -kMaxSafeJsonInteger && value <= kMaxSafeJsonInteger;
}

std::optional<StorageError> checkEffectsRepresentable(const std::vector<Effect> &effects, const std::string &basePath)
{
    for (std::size_t i = 0; i < effects.size(); ++i)
    {
        for (const auto &[name, val] : effects[i].params)
        {
            if (!std::isfinite(val))
                return StorageError{StorageErrorCode::UnrepresentableValue,
                                    basePath + "[" + std::to_string(i) + "].params." + name,
                                    "Non-finite effect parameter cannot be represented in JSON"};
        }
    }
    return std::nullopt;
}

std::optional<StorageError> checkAutomationRepresentable(const std::vector<AutomationCurve> &curves,
                                                         const std::string &basePath)
{
    for (std::size_t i = 0; i < curves.size(); ++i)
    {
        for (const auto &point : curves[i].points)
        {
            if (!std::isfinite(point.beat) || !std::isfinite(point.value))
                return StorageError{StorageErrorCode::UnrepresentableValue,
                                    basePath + "[" + std::to_string(i) + "].points",
                                    "Non-finite automation point cannot be represented in JSON"};
        }
    }
    return std::nullopt;
}

std::optional<StorageError> checkRepresentableInJson(const ProjectSnapshot &snapshot)
{
    if (!std::isfinite(snapshot.tempo.bpm))
        return StorageError{StorageErrorCode::UnrepresentableValue, "tempo.bpm",
                            "Non-finite BPM cannot be represented in JSON"};

    for (std::size_t i = 0; i < snapshot.media.size(); ++i)
    {
        if (!isSafeJsonInteger(snapshot.media[i].durationSamples))
            return StorageError{StorageErrorCode::UnrepresentableValue,
                                "media[" + std::to_string(i) + "].durationSamples",
                                "durationSamples exceeds lossless JSON integer range (2^53 - 1)"};
        if (const auto &recipe = snapshot.media[i].mashup)
        {
            const std::string mp = "media[" + std::to_string(i) + "].mashup";
            for (const auto *excerpt : {&recipe->voice, &recipe->base})
                if (!isSafeJsonInteger(excerpt->startSample) || !isSafeJsonInteger(excerpt->endSample))
                    return StorageError{StorageErrorCode::UnrepresentableValue, mp,
                                        "Excerpt exceeds lossless JSON integer range (2^53 - 1)"};
            for (const double value : {recipe->voiceSpeed, recipe->voiceVolumeDb, recipe->baseVolumeDb})
                if (!std::isfinite(value))
                    return StorageError{StorageErrorCode::UnrepresentableValue, mp,
                                        "Non-finite speed or volume cannot be represented in JSON"};
        }
    }

    for (std::size_t i = 0; i < snapshot.tracks.size(); ++i)
    {
        const auto &t = snapshot.tracks[i];
        const std::string tp = "tracks[" + std::to_string(i) + "]";
        if (!std::isfinite(t.mixer.volumeDb))
            return StorageError{StorageErrorCode::UnrepresentableValue, tp + ".mixer.volumeDb",
                                "Non-finite volumeDb cannot be represented in JSON"};
        if (!std::isfinite(t.mixer.pan))
            return StorageError{StorageErrorCode::UnrepresentableValue, tp + ".mixer.pan",
                                "Non-finite pan cannot be represented in JSON"};
        if (auto err = checkEffectsRepresentable(t.effects, tp + ".effects"))
            return err;
        if (auto err = checkAutomationRepresentable(t.automation, tp + ".automation"))
            return err;

        for (std::size_t c = 0; c < t.clips.size(); ++c)
        {
            const auto &clip = t.clips[c];
            const std::string cp = tp + ".clips[" + std::to_string(c) + "]";
            if (!std::isfinite(clip.startBeat))
                return StorageError{StorageErrorCode::UnrepresentableValue, cp + ".startBeat",
                                    "Non-finite startBeat cannot be represented in JSON"};
            if (!isSafeJsonInteger(clip.lengthSamples))
                return StorageError{StorageErrorCode::UnrepresentableValue, cp + ".lengthSamples",
                                    "lengthSamples exceeds lossless JSON integer range (2^53 - 1)"};
            if (!isSafeJsonInteger(clip.sourceOffsetSamples))
                return StorageError{StorageErrorCode::UnrepresentableValue, cp + ".sourceOffsetSamples",
                                    "sourceOffsetSamples exceeds lossless JSON integer range (2^53 - 1)"};
            if (!std::isfinite(clip.fadeInBeats))
                return StorageError{StorageErrorCode::UnrepresentableValue, cp + ".fadeInBeats",
                                    "Non-finite fadeInBeats cannot be represented in JSON"};
            if (!std::isfinite(clip.fadeOutBeats))
                return StorageError{StorageErrorCode::UnrepresentableValue, cp + ".fadeOutBeats",
                                    "Non-finite fadeOutBeats cannot be represented in JSON"};
            if (!std::isfinite(clip.speed))
                return StorageError{StorageErrorCode::UnrepresentableValue, cp + ".stretch.speed",
                                    "Non-finite speed cannot be represented in JSON"};
            for (const auto &[stem, points] : clip.stemLevels)
            {
                const std::string sp = cp + ".stemLevels." + stem;
                for (const auto &point : points)
                {
                    if (!isSafeJsonInteger(point.sample) || !std::isfinite(point.db))
                        return StorageError{StorageErrorCode::UnrepresentableValue, sp,
                                            "Stem level point cannot be represented in JSON"};
                }
            }
        }
    }

    for (std::size_t i = 0; i < snapshot.buses.size(); ++i)
    {
        const auto &b = snapshot.buses[i];
        const std::string bp = "buses[" + std::to_string(i) + "]";
        if (!std::isfinite(b.mixer.volumeDb))
            return StorageError{StorageErrorCode::UnrepresentableValue, bp + ".mixer.volumeDb",
                                "Non-finite volumeDb cannot be represented in JSON"};
        if (!std::isfinite(b.mixer.pan))
            return StorageError{StorageErrorCode::UnrepresentableValue, bp + ".mixer.pan",
                                "Non-finite pan cannot be represented in JSON"};
        if (auto err = checkEffectsRepresentable(b.effects, bp + ".effects"))
            return err;
    }

    if (!std::isfinite(snapshot.master.volumeDb))
        return StorageError{StorageErrorCode::UnrepresentableValue, "master.volumeDb",
                            "Non-finite master volumeDb cannot be represented in JSON"};
    if (auto err = checkEffectsRepresentable(snapshot.master.effects, "master.effects"))
        return err;
    if (auto err = checkAutomationRepresentable(snapshot.master.automation, "master.automation"))
        return err;

    for (std::size_t i = 0; i < snapshot.transitions.size(); ++i)
    {
        if (!std::isfinite(snapshot.transitions[i].lengthBeats))
            return StorageError{StorageErrorCode::UnrepresentableValue,
                                "transitions[" + std::to_string(i) + "].lengthBeats",
                                "Non-finite lengthBeats cannot be represented in JSON"};
    }

    for (std::size_t i = 0; i < snapshot.queue.size(); ++i)
    {
        const auto &choice = snapshot.queue[i].chosenTransition;
        if (choice && !std::isfinite(choice->beats))
            return StorageError{StorageErrorCode::UnrepresentableValue,
                                "queue[" + std::to_string(i) + "].chosenTransition.beats",
                                "Non-finite beats cannot be represented in JSON"};
    }

    return std::nullopt;
}

// Chained migration step: transforms a project JSON object from `fromVersion`
// to `fromVersion + 1`. Currently empty because formatVersion 1 is the initial
// format; future format versions add one step per increment (1->2, 2->3, ...).
using MigrationStep = std::optional<StorageError> (*)(wire::Json &root);

struct MigrationEntry
{
    int fromVersion = 0;
    MigrationStep step = nullptr;
};

const std::vector<MigrationEntry> &migrationChain()
{
    static const std::vector<MigrationEntry> kMigrations{};
    return kMigrations;
}

std::optional<StorageError> migrateToCurrentVersion(wire::Json &root, int currentVersion)
{
    int version = currentVersion;
    while (version < kFormatVersion)
    {
        MigrationStep found = nullptr;
        for (const auto &entry : migrationChain())
        {
            if (entry.fromVersion == version)
            {
                found = entry.step;
                break;
            }
        }
        if (found == nullptr)
            return StorageError{StorageErrorCode::InvalidFormatVersion, "formatVersion",
                                "No migration available from formatVersion " + std::to_string(version) + " to " +
                                    std::to_string(kFormatVersion)};
        if (auto err = found(root))
            return err;
        ++version;
    }
    return std::nullopt;
}

StorageError mapWireError(const wire::Error &err)
{
    if (err.code == "InvalidUtf8")
        return {StorageErrorCode::InvalidUtf8, err.path, err.message};
    if (err.code == "InvalidJson" || err.code == "TooDeep")
        return {StorageErrorCode::InvalidJson, err.path, err.message};
    if (err.code == "UnknownField")
        return {StorageErrorCode::UnknownField, err.path, err.message};
    return {StorageErrorCode::SchemaViolation, err.path, err.message};
}
} // namespace

SerializeResult serializeProject(const ProjectSnapshot &snapshot)
{
    if (auto err = checkRepresentableInJson(snapshot))
        return {false, {}, std::move(err)};

    try
    {
        const auto json = wire::snapshot(snapshot);
        wire::validate(json, wire::definitions()["ProjectSnapshot"]);
        std::string encoded = wire::encodePretty(json, 2);
        encoded += '\n';
        if (encoded.size() > kMaxProjectFileBytes)
        {
            return {false,
                    {},
                    StorageError{StorageErrorCode::FileTooLarge, "$", "Serialized project exceeds 64 MiB limit"}};
        }
        return {true, std::move(encoded), std::nullopt};
    }
    catch (const wire::Error &e)
    {
        return {false, {}, mapWireError(e)};
    }
}

DeserializeResult deserializeProject(std::string_view text)
{
    if (text.empty())
        return {false, {}, StorageError{StorageErrorCode::EmptyFile, "$", "Project file is empty"}};
    if (text.size() > kMaxProjectFileBytes)
        return {false, {}, StorageError{StorageErrorCode::FileTooLarge, "$", "Project file exceeds 64 MiB limit"}};

    try
    {
        wire::Json json = wire::parse(text);
        if (!json.is<wire::Object>())
            return {false, {}, StorageError{StorageErrorCode::SchemaViolation, "$", "Project root must be an object"}};

        // Check formatVersion before v1 schema validation so a newer file with new
        // fields reports UnsupportedFormatVersion instead of UnknownField.
        if (!json.has("formatVersion"))
            return {
                false, {}, StorageError{StorageErrorCode::SchemaViolation, "formatVersion", "Missing formatVersion"}};

        const auto &verJson = json["formatVersion"];
        if (!verJson.is<double>() || verJson.fractional || !std::isfinite(verJson.number()))
            return {false,
                    {},
                    StorageError{StorageErrorCode::InvalidFormatVersion, "formatVersion",
                                 "formatVersion must be a positive integer"}};

        const double verDouble = verJson.number();
        if (verDouble < 1.0)
            return {false,
                    {},
                    StorageError{StorageErrorCode::InvalidFormatVersion, "formatVersion",
                                 "formatVersion must be at least 1"}};
        if (verDouble > static_cast<double>(std::numeric_limits<int>::max()))
            return {false,
                    {},
                    StorageError{StorageErrorCode::UnsupportedFormatVersion, "formatVersion",
                                 "Project formatVersion is newer than supported version " +
                                     std::to_string(kFormatVersion)}};

        const int version = static_cast<int>(verDouble);
        if (version > kFormatVersion)
            return {false,
                    {},
                    StorageError{StorageErrorCode::UnsupportedFormatVersion, "formatVersion",
                                 "Project formatVersion " + std::to_string(version) +
                                     " is newer than supported version " + std::to_string(kFormatVersion)}};

        if (version < kFormatVersion)
        {
            if (auto err = migrateToCurrentVersion(json, version))
                return {false, {}, std::move(err)};
        }

        wire::validate(json, wire::definitions()["ProjectSnapshot"]);
        auto snap = wire::decodeSnapshot(json);
        return {true, std::move(snap), std::nullopt};
    }
    catch (const wire::Error &e)
    {
        return {false, {}, mapWireError(e)};
    }
}
} // namespace deejai::storage
