#include "Input/Win32TextInputHost.h"

#include <cwchar>
#include <imm.h>
#include <new>
#include <span>
#include <utility>

#pragma comment(lib, "imm32.lib")


namespace PhantomCore
{
namespace
{
    constexpr double MillisecondsPerSecond = 1000.0;

    // The window's input context for one use; released when it ends.
    class InputContext final
    {
    public:
        explicit InputContext(const HWND window) noexcept
            : window_(window), context_(window != nullptr ? ImmGetContext(window) : nullptr)
        {
        }
        ~InputContext()
        {
            if (context_ != nullptr)
                ImmReleaseContext(window_, context_);
        }
        InputContext(const InputContext&) = delete;
        InputContext& operator=(const InputContext&) = delete;

        [[nodiscard]] HIMC Get() const noexcept
        {
            return context_;
        }

    private:
        HWND window_{};
        HIMC context_{};
    };

    // Reads the composition through IMM32 and the key state through GetKeyState.
    class ImmMessageSource final : public ITextMessageSource
    {
    public:
        explicit ImmMessageSource(const HWND window) noexcept : context_(window)
        {
        }

        [[nodiscard]] std::optional<std::wstring> CompositionString(const std::uint32_t kind) override
        {
            if (context_.Get() == nullptr)
                return std::nullopt;
            const LONG bytes = ImmGetCompositionStringW(context_.Get(), kind, nullptr, 0);
            if (bytes < 0)
                return std::nullopt;
            std::wstring text(static_cast<std::size_t>(bytes) / sizeof(wchar_t), L'\0');
            if (bytes > 0)
                ImmGetCompositionStringW(context_.Get(), kind, text.data(), static_cast<DWORD>(bytes));
            return text;
        }

        [[nodiscard]] std::optional<std::size_t> CompositionCursor() override
        {
            if (context_.Get() == nullptr)
                return std::nullopt;
            const LONG cursor = ImmGetCompositionStringW(context_.Get(), GCS_CURSORPOS, nullptr, 0);
            return cursor >= 0 ? std::optional<std::size_t>{static_cast<std::size_t>(cursor)} : std::nullopt;
        }

        [[nodiscard]] std::vector<std::uint8_t> CompositionAttributes() override
        {
            if (context_.Get() == nullptr)
                return {};
            const LONG bytes = ImmGetCompositionStringW(context_.Get(), GCS_COMPATTR, nullptr, 0);
            if (bytes <= 0)
                return {};
            std::vector<std::uint8_t> attributes(static_cast<std::size_t>(bytes));
            ImmGetCompositionStringW(context_.Get(), GCS_COMPATTR, attributes.data(), static_cast<DWORD>(bytes));
            return attributes;
        }

        [[nodiscard]] bool IsKeyDown(const std::uint16_t virtualKey) const noexcept override
        {
            constexpr SHORT downBit = static_cast<SHORT>(0x8000);
            return (GetKeyState(virtualKey) & downBit) != 0;
        }

    private:
        InputContext context_;
    };

    // The clipboard, opened for one use and closed when it ends.
    class OpenClipboardScope final
    {
    public:
        explicit OpenClipboardScope(const HWND window) noexcept : open_(OpenClipboard(window) != FALSE)
        {
        }
        ~OpenClipboardScope()
        {
            if (open_)
                CloseClipboard();
        }
        OpenClipboardScope(const OpenClipboardScope&) = delete;
        OpenClipboardScope& operator=(const OpenClipboardScope&) = delete;

        [[nodiscard]] bool IsOpen() const noexcept
        {
            return open_;
        }

    private:
        bool open_{};
    };

    // Global memory of UTF-16 text locked for one read or write, unlocked when it ends.
    class GlobalLockScope final
    {
    public:
        explicit GlobalLockScope(const HGLOBAL memory) noexcept : memory_(memory)
        {
            if (auto* const data = static_cast<wchar_t*>(GlobalLock(memory)))
                characters_ = {data, GlobalSize(memory) / sizeof(wchar_t)};
        }
        ~GlobalLockScope()
        {
            if (characters_.data() != nullptr)
                GlobalUnlock(memory_);
        }
        GlobalLockScope(const GlobalLockScope&) = delete;
        GlobalLockScope& operator=(const GlobalLockScope&) = delete;

        [[nodiscard]] bool Locked() const noexcept
        {
            return characters_.data() != nullptr;
        }
        // The whole block; its text need not end with a null. Valid until the destructor unlocks it.
        [[nodiscard]] std::span<wchar_t> Characters() const noexcept
        {
            return characters_;
        }

    private:
        HGLOBAL memory_{};
        std::span<wchar_t> characters_; // style-allow(reference-member): memory_'s, while this lock lives
    };
}

Win32TextInputHost::Quiet::Quiet(Win32TextInputHost& host) noexcept : host_(host), previous_(host.quiet_)
{
    host_.quiet_ = true;
}

Win32TextInputHost::Quiet::~Quiet()
{
    host_.quiet_ = previous_;
}

void Win32TextInputHost::Initialize(const HWND window, InputState& input) noexcept
{
    window_ = window;
    input_ = Borrowed<InputState>(input);
    const Quiet quiet(*this);
    defaultContext_ = ImmAssociateContext(window_, nullptr);
}

std::optional<LRESULT> Win32TextInputHost::HandleMessage(const UINT message, const WPARAM wParam, const LPARAM lParam)
{
    // Messages of window creation arrive before Initialize.
    if (window_ == nullptr)
        return std::nullopt;
    if (message == WM_IME_SETCONTEXT)
    {
        // The field draws the composition itself; the IME still shows its candidate list.
        const auto shown = static_cast<LPARAM>(static_cast<ULONG_PTR>(lParam) & ~ISC_SHOWUICOMPOSITIONWINDOW);
        return DefWindowProcW(window_, message, wParam, shown);
    }
    const bool imeMessage = message == WM_IME_STARTCOMPOSITION || message == WM_IME_COMPOSITION ||
                            message == WM_IME_ENDCOMPOSITION;
    if (!active_)
        return std::nullopt;
    Record(message, wParam, lParam);
    // Handled here, so default processing neither opens its own composition window nor sends WM_IME_CHAR.
    if (imeMessage)
        return 0;
    return std::nullopt;
}

void Win32TextInputHost::OnActivateApp(const bool active) noexcept
{
    if (!active_)
        return;
    if (active)
    {
        input_->PushTextEvent({TextInputEvent::WindowActivated{}});
        return;
    }
    input_->PushTextEvent({TextInputEvent::WindowDeactivated{}});
    // Cancel at once, before the IME can commit on its own and the field would take the text twice.
    CancelImeComposition();
}

void Win32TextInputHost::Detach() noexcept
{
    // Give the window its context back, so the system releases it with the window.
    if (window_ != nullptr && !composing_)
        ImmAssociateContext(window_, defaultContext_);
    window_ = nullptr;
    defaultContext_ = nullptr;
    active_ = false;
    composing_ = false;
    if (input_ != nullptr)
        input_->SetTextRecording(false);
}

void Win32TextInputHost::Activate() noexcept
{
    if (composing_ || window_ == nullptr)
        return;
    const Quiet quiet(*this);
    ImmAssociateContext(window_, defaultContext_);
    if (!active_)
    {
        translator_.Reset();
        input_->SetTextRecording(true);
    }
    active_ = true;
    composing_ = true;
}

void Win32TextInputHost::ActivateKeys() noexcept
{
    if (window_ == nullptr)
        return;
    if (active_ && !composing_)
        return;
    if (composing_)
        CancelImeComposition();
    const Quiet quiet(*this);
    ImmAssociateContext(window_, nullptr);
    if (!active_)
    {
        translator_.Reset();
        input_->SetTextRecording(true);
    }
    active_ = true;
    composing_ = false;
}

void Win32TextInputHost::Deactivate() noexcept
{
    if (!active_)
        return;
    CancelImeComposition();
    const Quiet quiet(*this);
    ImmAssociateContext(window_, nullptr);
    input_->SetTextRecording(false);
    active_ = false;
    composing_ = false;
}

void Win32TextInputHost::CancelComposition() noexcept
{
    if (active_)
        CancelImeComposition();
}

void Win32TextInputHost::SetCompositionArea(const TextInputArea caret) noexcept
{
    if (!active_)
        return;
    const Quiet quiet(*this);
    const InputContext context(window_);
    if (context.Get() == nullptr)
        return;
    const LONG right = caret.x + static_cast<LONG>(caret.width);
    const LONG bottom = caret.y + static_cast<LONG>(caret.height);
    COMPOSITIONFORM composition{};
    composition.dwStyle = CFS_POINT;
    composition.ptCurrentPos = {caret.x, caret.y};
    ImmSetCompositionWindow(context.Get(), &composition);
    CANDIDATEFORM candidate{};
    candidate.dwIndex = 0;
    candidate.dwStyle = CFS_EXCLUDE;
    candidate.ptCurrentPos = {caret.x, bottom};
    candidate.rcArea = {caret.x, caret.y, right, bottom};
    ImmSetCandidateWindow(context.Get(), &candidate);
}

std::optional<std::wstring> Win32TextInputHost::ReadClipboardText()
{
    const OpenClipboardScope clipboard(window_);
    if (!clipboard.IsOpen())
        return std::nullopt;
    const HANDLE data = GetClipboardData(CF_UNICODETEXT);
    if (data == nullptr)
        return std::nullopt;
    const GlobalLockScope locked(data);
    if (!locked.Locked())
        return std::nullopt;
    // The terminating null may be missing; never read past the block.
    const std::span<const wchar_t> text = locked.Characters();
    return std::wstring(text.data(), wcsnlen(text.data(), text.size()));
}

bool Win32TextInputHost::WriteClipboardText(const std::wstring_view text) noexcept
{
    const OpenClipboardScope clipboard(window_);
    if (!clipboard.IsOpen() || EmptyClipboard() == FALSE)
        return false;
    const HGLOBAL memory = GlobalAlloc(GMEM_MOVEABLE, (text.size() + 1) * sizeof(wchar_t));
    if (memory == nullptr)
        return false;
    {
        const GlobalLockScope locked(memory);
        if (!locked.Locked())
        {
            GlobalFree(memory);
            return false;
        }
        const std::span<wchar_t> target = locked.Characters();
        text.copy(target.data(), text.size());
        target[text.size()] = L'\0';
    }
    // On success the clipboard owns the memory.
    if (SetClipboardData(CF_UNICODETEXT, memory) == nullptr)
    {
        GlobalFree(memory);
        return false;
    }
    return true;
}

std::optional<double> Win32TextInputHost::CaretBlinkSeconds() const noexcept
{
    const UINT milliseconds = GetCaretBlinkTime();
    if (milliseconds == INFINITE)
        return std::nullopt;
    if (milliseconds == 0)
        return DefaultCaretBlinkSeconds;
    return static_cast<double>(milliseconds) / MillisecondsPerSecond;
}

DoubleClickSettings Win32TextInputHost::DoubleClick() const noexcept
{
    DoubleClickSettings settings{};
    settings.seconds = static_cast<double>(GetDoubleClickTime()) / MillisecondsPerSecond;
    // In the window's own scale: its pixels are physical (Per-Monitor V2).
    const UINT dpi = window_ != nullptr ? GetDpiForWindow(window_) : GetDpiForSystem();
    settings.width = static_cast<std::uint32_t>(GetSystemMetricsForDpi(SM_CXDOUBLECLK, dpi));
    settings.height = static_cast<std::uint32_t>(GetSystemMetricsForDpi(SM_CYDOUBLECLK, dpi));
    return settings;
}

bool Win32TextInputHost::Recording() const noexcept
{
    return active_ && !quiet_;
}

void Win32TextInputHost::Record(const UINT message, const WPARAM wParam, const LPARAM lParam)
{
    if (!Recording())
        return;
    // Never unwind through the window procedure: as for Raw Input, PumpMessages reports the failure.
    try
    {
        translated_.clear();
        ImmMessageSource source(window_);
        translator_.Translate(message, static_cast<std::uintptr_t>(wParam), static_cast<std::intptr_t>(lParam), source,
                              translated_);
    }
    catch (const std::bad_alloc&) // style-allow(catch): out of memory inside the window procedure
    {
        input_->eventStorageFailed_ = true;
        return;
    }
    for (auto& event : translated_)
        input_->PushTextEvent(std::move(event));
}

void Win32TextInputHost::CancelImeComposition() noexcept
{
    const Quiet quiet(*this);
    const InputContext context(window_);
    if (context.Get() != nullptr)
        ImmNotifyIME(context.Get(), NI_COMPOSITIONSTR, CPS_CANCEL, 0);
}

} // namespace PhantomCore
