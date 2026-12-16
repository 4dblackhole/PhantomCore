#pragma once

#include <concepts>
#include <cstddef>
#include <mutex>
#include <source_location>
#include <string>
#include <string_view>
#include <type_traits>
#include <typeinfo>

// A pointer kept past one call to an object someone else owns (a member, a stored callback's target) is a borrow,
// and a borrow must end before its owner destroys the object. Borrowed<T> is that pointer. In builds that check
// borrows (Debug by default, and QA) it registers with the object's BorrowAnchor, and an object that is destroyed while a
// Borrowed still points at it stops the process at once, naming the object and where each borrow was made. Other
// builds keep only the pointer: no size, no work.
//
// The switch is PHANTOMCORE_CHECK_BORROWS (1 or 0). The engine library and everything that includes PhantomCore.h
// must agree on it; the linker refuses a mix (detect_mismatch "PhantomCoreBorrowChecks").
#if !defined(PHANTOMCORE_CHECK_BORROWS)
#if defined(_DEBUG)
#define PHANTOMCORE_CHECK_BORROWS 1
#else
#define PHANTOMCORE_CHECK_BORROWS 0
#endif
#endif

#if PHANTOMCORE_CHECK_BORROWS
#pragma detect_mismatch("PhantomCoreBorrowChecks", "1")
#else
#pragma detect_mismatch("PhantomCoreBorrowChecks", "0")
#endif

namespace PhantomCore
{
class BorrowAnchor;
template <class T> class Borrowed;

namespace borrow_detail
{
#if PHANTOMCORE_CHECK_BORROWS
// One live Borrowed, linked into the anchor of the object it points at. Only that anchor's lock touches the links.
struct BorrowRecord
{
    // Neighbours in the anchor's list (not owned): records of other live Borrowed, which unlink before they end.
    BorrowRecord* previous{};
    BorrowRecord* next{}; // Not owned, as previous.
    // Where the borrow was first made; a copy keeps it.
    std::source_location where;
    // Appends the borrowed object's type (and name, when it has one) for a failure report.
    void (*describe)(const BorrowRecord&, std::string&){};
};

// Hands the report to the program's ReportContractFailure (Contract/ContractFailure.h), as FailContract does, then calls
// std::terminate (a crash dump service writes its dump). A game forwards it to ReportContractFailureToCrashDump.
[[noreturn]] void FailBorrowCheck(std::string_view report) noexcept;
#else
struct BorrowRecord
{
};
#endif
} // namespace borrow_detail

// Lends an object to Borrowed pointers. An object that can be borrowed holds one as a member, declared last so that
// it is destroyed (and checked) first while the rest of the object, such as its name, is still there, and returns
// it from `const BorrowAnchor& Borrows() const noexcept`. A copy (or move) of the object is a new object: its
// anchor starts with no borrows and the source keeps its own; assigning to the object keeps the borrows it has.
// A failure report reads the object's Name() when it has one: keep that name in the class that holds the anchor or
// a base. Without borrow checks the anchor is empty; declare it [[msvc::no_unique_address]] so that it takes no space.
class BorrowAnchor final
{
public:
    BorrowAnchor() noexcept = default;
#if PHANTOMCORE_CHECK_BORROWS
    BorrowAnchor(const BorrowAnchor&) noexcept
    {
    }
    BorrowAnchor& operator=(const BorrowAnchor&) noexcept
    {
        return *this;
    }
    // Stops the process when a Borrowed still points at the object.
    ~BorrowAnchor();
    // The Borrowed pointing at the object now.
    [[nodiscard]] std::size_t Count() const noexcept;
#else
    BorrowAnchor(const BorrowAnchor&) noexcept = default;
    BorrowAnchor& operator=(const BorrowAnchor&) noexcept = default;
    ~BorrowAnchor() = default;
    // Borrows are not counted without borrow checks.
    [[nodiscard]] std::size_t Count() const noexcept
    {
        return 0;
    }
#endif

private:
    template <class T> friend class Borrowed;

#if PHANTOMCORE_CHECK_BORROWS
    void Link(borrow_detail::BorrowRecord& record) const noexcept;
    void Unlink(borrow_detail::BorrowRecord& record) const noexcept;

    struct State
    {
        std::mutex lock;
        // The newest live Borrowed (not owned); each unlinks itself before it ends.
        borrow_detail::BorrowRecord* first{};
        std::size_t count{};
    };
    // A const object is borrowed too (Borrowed<const T>): the borrow list is bookkeeping about the object, not part
    // of its value, the way Rust's RefCell keeps its borrow count.
    // style-allow(mutable): registering a borrow does not change the object's logical state (see above).
    mutable State state_;
#endif
};

// An object Borrowed can point at: it returns its BorrowAnchor.
template <class T>
concept Lendable = requires(const T& target) {
    { target.Borrows() } noexcept -> std::same_as<const BorrowAnchor&>;
};

// A borrowed pointer to an object that has a BorrowAnchor; empty by default. It reads like T*: ->, *, Get, and a
// test for empty. Copies borrow too, and keep where the first borrow was made. Moving is copying (as for T*): the
// source still borrows until it is reset or destroyed. Without borrow checks it is exactly a T*.
// T may be incomplete where a Borrowed<T> member is declared; it must be complete (and Lendable) where one is made.
template <class T> class Borrowed final : private borrow_detail::BorrowRecord
{
public:
    Borrowed() noexcept = default;
    // Borrows target until this Borrowed is reset, reassigned or destroyed. where names the borrow in a failure.
    Borrowed(T& target, [[maybe_unused]] const std::source_location where = std::source_location::current()) noexcept
        : target_(&target)
    {
        static_assert(Lendable<std::remove_cv_t<T>>, "Borrowed<T> needs T::Borrows() returning its BorrowAnchor.");
#if PHANTOMCORE_CHECK_BORROWS
        Link(where);
#endif
    }
    // Borrows target when it is not null and is empty otherwise: for a pointer that may be null, such as one an
    // Initialize lends. Explicit, so a raw pointer never becomes a borrow unseen.
    explicit Borrowed(T* target,
                      [[maybe_unused]] const std::source_location where = std::source_location::current()) noexcept
        : target_(target)
    {
        static_assert(Lendable<std::remove_cv_t<T>>, "Borrowed<T> needs T::Borrows() returning its BorrowAnchor.");
#if PHANTOMCORE_CHECK_BORROWS
        if (target_ != nullptr)
            Link(where);
#endif
    }
    // A borrow of a derived object as its base, or of a T as a const T.
    template <class U>
        requires(!std::same_as<U, T> && std::convertible_to<U*, T*>)
    Borrowed(const Borrowed<U>& other) noexcept : target_(other.target_)
    {
#if PHANTOMCORE_CHECK_BORROWS
        if (target_ != nullptr)
            Link(other.where);
#endif
    }

#if PHANTOMCORE_CHECK_BORROWS
    Borrowed(const Borrowed& other) noexcept : target_(other.target_)
    {
        if (target_ != nullptr)
            Link(other.where);
    }
    Borrowed& operator=(const Borrowed& other) noexcept
    {
        if (this == &other)
            return *this;
        Unlink();
        target_ = other.target_;
        if (target_ != nullptr)
            Link(other.where);
        return *this;
    }
    ~Borrowed()
    {
        Unlink();
    }
#else
    Borrowed(const Borrowed&) noexcept = default;
    Borrowed& operator=(const Borrowed&) noexcept = default;
    ~Borrowed() = default;
#endif

    // Ends the borrow; this Borrowed is then empty.
    void Reset() noexcept
    {
#if PHANTOMCORE_CHECK_BORROWS
        Unlink();
#endif
        target_ = nullptr;
    }

    // The object; null when empty.
    [[nodiscard]] T* Get() const noexcept
    {
        return target_;
    }
    // The object; an empty Borrowed stops the process in checked builds.
    [[nodiscard]] T* operator->() const noexcept
    {
        return &Target();
    }
    [[nodiscard]] T& operator*() const noexcept
    {
        return Target();
    }
    [[nodiscard]] explicit operator bool() const noexcept
    {
        return target_ != nullptr;
    }

    friend bool operator==(const Borrowed& left, const Borrowed& right) noexcept
    {
        return left.target_ == right.target_;
    }
    friend bool operator==(const Borrowed& left, const std::remove_cv_t<T>* right) noexcept
    {
        return left.target_ == right;
    }

private:
    template <class U> friend class Borrowed;

    [[nodiscard]] T& Target() const noexcept
    {
#if PHANTOMCORE_CHECK_BORROWS
        if (target_ == nullptr)
            borrow_detail::FailBorrowCheck(std::string("PhantomCore: an empty Borrowed<") + typeid(T).name() +
                                           "> was dereferenced.");
#endif
        return *target_;
    }

#if PHANTOMCORE_CHECK_BORROWS
    void Link(const std::source_location from) noexcept
    {
        where = from;
        describe = &Describe;
        target_->Borrows().Link(*this);
    }
    void Unlink() noexcept
    {
        if (target_ != nullptr)
            target_->Borrows().Unlink(*this);
    }
    static void Describe(const borrow_detail::BorrowRecord& record, std::string& text)
    {
        const auto& self = static_cast<const Borrowed&>(record);
        text += typeid(T).name();
        if constexpr (requires { std::string_view(self.target_->Name()); })
        {
            text += " \"";
            text += std::string_view(self.target_->Name());
            text += '"';
        }
    }
#endif

    // Not owned: the object's owner destroys it, after every Borrowed has let go (checked builds stop otherwise).
    T* target_{};
};

} // namespace PhantomCore
