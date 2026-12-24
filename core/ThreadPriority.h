#pragma once

namespace deejai
{
// Makes the calling thread give way to every normal thread of the app, for heavy work that nobody is waiting for.
void lowerThreadPriority() noexcept;
} // namespace deejai
