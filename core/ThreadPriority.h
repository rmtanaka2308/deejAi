#pragma once

namespace deejai
{
// Makes the calling thread give way to every normal thread of the app, for heavy work that nobody is waiting for.
void lowerThreadPriority() noexcept;

// While it lives, the disk serves every other thread before this one, so copying gigabytes does not hold the app back.
// Only on Windows; elsewhere it does nothing.
class BackgroundDisk
{
  public:
    BackgroundDisk() noexcept;
    ~BackgroundDisk();
    BackgroundDisk(const BackgroundDisk &) = delete;
    BackgroundDisk &operator=(const BackgroundDisk &) = delete;
};
} // namespace deejai
