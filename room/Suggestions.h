#pragma once

#include "QueueOrder.h"

#include <string>

namespace deejai::room
{
// Why the app proposes a song, in a few words for the person (RF-39). It only says what is true of the two songs, so
// it also tells when the keys clash.
std::string suggestionReason(const mix::OrderReason &reason);
} // namespace deejai::room
