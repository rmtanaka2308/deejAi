#pragma once

#include <mutex>

namespace deejai::media::detail
{
// libkeyfinder only protects plan creation. FFTW also requires exclusive access during destruction.
inline std::mutex fftwMutex;
} // namespace deejai::media::detail
