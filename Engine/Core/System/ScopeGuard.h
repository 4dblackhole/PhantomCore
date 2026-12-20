#pragma once

// System feature: undoing a step that did not finish, on every way out of a scope.

#include <concepts>
#include <type_traits>
#include <utility>

namespace PhantomCore
{
// Runs its undo action when the scope ends, unless Dismiss was called first. A function arms one before a step that
// leaves half-made state when it fails (an exception or an early return) and dismisses it once the step succeeded:
//
//     ScopeGuard undo{[&]() noexcept { Shutdown(); }};
//     ...steps that may throw...
//     undo.Dismiss();
//
// The action runs from a destructor, possibly while an exception unwinds, so it must not throw.
template <std::invocable Undo> class [[nodiscard]] ScopeGuard final
{
public:
    static_assert(std::is_nothrow_invocable_v<Undo&>, "The undo action runs from a destructor and must be noexcept.");

    explicit ScopeGuard(Undo undo) noexcept(std::is_nothrow_move_constructible_v<Undo>) : undo_(std::move(undo))
    {
    }
    ScopeGuard(const ScopeGuard&) = delete;
    ScopeGuard& operator=(const ScopeGuard&) = delete;
    ScopeGuard(ScopeGuard&&) = delete;
    ScopeGuard& operator=(ScopeGuard&&) = delete;
    ~ScopeGuard()
    {
        if (armed_)
            undo_();
    }

    // The step succeeded: the scope ends without the undo action.
    void Dismiss() noexcept
    {
        armed_ = false;
    }

private:
    Undo undo_;
    bool armed_{true};
};

} // namespace PhantomCore
