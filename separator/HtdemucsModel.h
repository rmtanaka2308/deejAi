#pragma once

#include "Checkpoint.h"
#include "Separation.h"

#include <filesystem>
#include <map>
#include <memory>
#include <string>

namespace deejai::separator
{
// htdemucs of Demucs v4 on the processor, with up to four threads. The graph is inside the program and has no weights
// (see model/README.md): their names in it are those of the checkpoint after "model.". The weights can be freed as
// soon as this returns. Opening and running it throw std::bad_alloc when the memory runs out.
std::unique_ptr<SegmentModel> makeHtdemucs(const std::map<std::string, Tensor> &weights);

// The same with the official file. Throws ModelUnavailable when it is missing or is any other file.
std::unique_ptr<SegmentModel> openHtdemucs(const std::filesystem::path &weights);
} // namespace deejai::separator
