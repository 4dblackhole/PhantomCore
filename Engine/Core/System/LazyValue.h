#pragma once

// System feature: a value derived from other state, computed on first use after that state changed.

#include <utility>

namespace PhantomCore
{
// Holds a derived value and whether it is stale. The owner calls Invalidate when what the value derives from changes;
// the next Get makes it again. Reading is const because the value is not part of the owner's logical state (it is
// the same function of the same state), so a read is not thread-safe against another read of the same owner: readers
// share the owner's thread, as for the owner's other functions.
template <class T> class LazyValue final
{
public:
    void Invalidate() noexcept
    {
        stale_ = true;
    }
    [[nodiscard]] bool IsStale() const noexcept
    {
        return stale_;
    }
    // The value. When it is stale, fill(value) makes it first: fill gets the stored value to overwrite in place, so
    // a container keeps its capacity.
    template <class Fill> const T& Get(Fill&& fill) const
    {
        if (stale_)
        {
            std::forward<Fill>(fill)(value_);
            stale_ = false;
        }
        return value_;
    }

private:
    // style-allow(mutable): lazy, the value made by the const Get after Invalidate (see the class).
    mutable T value_{};
    // style-allow(mutable): lazy, the dirty flag of value_.
    mutable bool stale_{true};
};

} // namespace PhantomCore
