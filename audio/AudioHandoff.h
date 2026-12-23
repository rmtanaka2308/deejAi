#pragma once
#include <atomic>
#include <memory>
#include <utility>
#include <vector>

namespace deejai
{
// Hands immutable values of any size from the message thread to the audio thread without locks.
//
// The reader announces a value and uses it only after checking that it is still the current one. The writer
// replaces the current value first and looks at the announcement afterwards. These accesses are all seq_cst,
// so they happen in one order: either the reader notices the replacement and tries again, or the writer
// notices the announcement and keeps the old value. This never waits for audio to run, so values are also
// freed while the transport is stopped or the graph is being rebuilt.
//
// One reader at a time. It may move between threads if each reading finishes before the next one starts.
template <class T> class AudioHandoff
{
    static_assert(std::atomic<const T *>::is_always_lock_free);
    // Message thread only. At most one retired value outlives a call to collect().
    std::unique_ptr<const T> owned;
    std::vector<std::unique_ptr<const T>> retired;
    std::atomic<const T *> current, reading{nullptr};

  public:
    explicit AudioHandoff(T first) : owned(std::make_unique<const T>(std::move(first))), current(owned.get())
    {
    }

    // Audio thread. Never allocates or frees. It tries again only if a value is published at this instant.
    class Reading
    {
        AudioHandoff &source;
        const T *value;

      public:
        explicit Reading(AudioHandoff &handoff) noexcept : source(handoff), value(handoff.current.load())
        {
            for (;;)
            {
                source.reading.store(value);
                const auto *latest = source.current.load();
                if (latest == value)
                    return;
                value = latest;
            }
        }
        ~Reading()
        {
            source.reading.store(nullptr);
        }
        Reading(const Reading &) = delete;
        Reading &operator=(const Reading &) = delete;

        const T &operator*() const noexcept
        {
            return *value;
        }
    };

    // Message thread, or work it is blocked on, such as an offline render.
    const T &latest() const noexcept
    {
        return *owned;
    }

    // Message thread.
    void publish(T next)
    {
        auto value = std::make_unique<const T>(std::move(next));
        retired.push_back(std::move(owned));
        owned = std::move(value);
        current.store(owned.get());
        collect();
    }

    // Message thread. Frees everything the reader is not using right now.
    void collect() noexcept
    {
        const auto *busy = reading.load();
        std::erase_if(retired, [busy](const auto &value) { return value.get() != busy; });
    }
};
} // namespace deejai
