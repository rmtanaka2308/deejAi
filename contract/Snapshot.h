#pragma once
#include "Json.h"
#include "ProjectChanges.h"
#include "ProjectModel.h"
#include <optional>
namespace deejai::wire
{
Json snapshot(const ProjectSnapshot &project);
Json changes(const ProjectChanges &changes);
// Decodes a schema-validated ProjectSnapshot JSON object back into the engine model.
ProjectSnapshot decodeSnapshot(const Json &value);
const char *transitionTypeName(TransitionType type);
// Takes a name that the schema already checked.
TransitionType decodeTransitionType(const Json &value);
// Nothing when the object does not have the field.
std::optional<Id> optionalId(const Json &object, const char *field);
// The `chosenTransition` of a queue entry or of a command, which may be absent.
std::optional<ChosenTransition> decodeChosenTransition(const Json &object);
} // namespace deejai::wire
