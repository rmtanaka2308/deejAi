#pragma once
#include "Json.h"
#include "ProjectModel.h"
namespace deejai::wire
{
Json snapshot(const ProjectSnapshot &project);
// Decodes a schema-validated ProjectSnapshot JSON object back into the engine model.
ProjectSnapshot decodeSnapshot(const Json &value);
// Takes a name that the schema already checked.
TransitionType decodeTransitionType(const Json &value);
} // namespace deejai::wire
