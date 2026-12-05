#include "Text/TextEditBuffer.h"

#include "Text/TextBoundaries.h"

#include <algorithm>
#include <iterator>
#include <utility>


namespace PhantomCore
{
namespace
{
    constexpr wchar_t FirstPrintableUnit = 0x20;
    constexpr wchar_t DeleteCharacter = 0x7F;
    constexpr char32_t LastBasicPlane = 0xFFFF;
    constexpr char32_t SupplementaryBase = 0x10000;
    constexpr unsigned SurrogateShift = 10;
    constexpr char32_t LowSurrogateMask = 0x3FF;
    constexpr wchar_t HighSurrogateFirst = 0xD800;
    constexpr wchar_t LowSurrogateFirst = 0xDC00;

    [[nodiscard]] bool IsControlUnit(const wchar_t unit) noexcept
    {
        return unit < FirstPrintableUnit || unit == DeleteCharacter;
    }

    // text without line breaks, tabs or other control characters; joined, not replaced by spaces.
    [[nodiscard]] std::wstring Clean(const std::wstring_view text)
    {
        std::wstring clean;
        clean.reserve(text.size());
        std::ranges::copy_if(text, std::back_inserter(clean), [](const wchar_t unit) { return !IsControlUnit(unit); });
        return clean;
    }

    void AppendCodePoint(std::wstring& text, const char32_t codePoint)
    {
        if (codePoint <= LastBasicPlane)
        {
            text.push_back(static_cast<wchar_t>(codePoint));
            return;
        }
        const char32_t offset = codePoint - SupplementaryBase;
        text.push_back(static_cast<wchar_t>(HighSurrogateFirst + (offset >> SurrogateShift)));
        text.push_back(static_cast<wchar_t>(LowSurrogateFirst + (offset & LowSurrogateMask)));
    }
}

void TextEditResult::Merge(TextEditResult next)
{
    textChanged = textChanged || next.textChanged;
    caretMoved = caretMoved || next.caretMoved;
    submitted = submitted || next.submitted;
    canceled = canceled || next.canceled;
    if (next.clipboardWrite.has_value())
        clipboardWrite = std::move(next.clipboardWrite);
}

TextEditBuffer::TextEditBuffer(TextFieldRules rules) : rules_(std::move(rules))
{
}

const std::wstring& TextEditBuffer::Text() const noexcept
{
    return text_;
}

std::size_t TextEditBuffer::Caret() const noexcept
{
    return caret_;
}

std::size_t TextEditBuffer::Anchor() const noexcept
{
    return anchor_;
}

bool TextEditBuffer::HasSelection() const noexcept
{
    return caret_ != anchor_;
}

std::size_t TextEditBuffer::SelectionStart() const noexcept
{
    return std::min(caret_, anchor_);
}

std::size_t TextEditBuffer::SelectionEnd() const noexcept
{
    return std::max(caret_, anchor_);
}

const std::optional<TextComposition>& TextEditBuffer::Composition() const noexcept
{
    return composition_;
}

const TextFieldRules& TextEditBuffer::Rules() const noexcept
{
    return rules_;
}

void TextEditBuffer::BuildShownText(std::wstring& shown) const
{
    shown.assign(text_);
    if (composition_.has_value())
        shown.insert(caret_, composition_->text);
}

std::size_t TextEditBuffer::ShownCaret() const noexcept
{
    return caret_ + (composition_.has_value() ? composition_->cursor : 0);
}

bool TextEditBuffer::SetText(const std::wstring_view text)
{
    std::wstring clean = Clean(text);
    clean.resize(FitCodePoints(clean, rules_.maxLength));
    const bool changed = clean != text_;
    text_ = std::move(clean);
    caret_ = anchor_ = text_.size();
    composition_.reset();
    return changed;
}

void TextEditBuffer::SetRules(TextFieldRules rules)
{
    rules_ = std::move(rules);
    text_.resize(FitCodePoints(text_, rules_.maxLength));
    caret_ = std::min(caret_, text_.size());
    anchor_ = std::min(anchor_, text_.size());
}

bool TextEditBuffer::PlaceCaret(const std::size_t index, const bool extendSelection) noexcept
{
    const std::size_t clamped = std::min(index, text_.size());
    // A caret never stands between the halves of a surrogate pair.
    const bool insidePair = clamped > 0 && clamped < text_.size() && IsHighSurrogate(text_[clamped - 1]) &&
                            IsLowSurrogate(text_[clamped]);
    return MoveTo(insidePair ? clamped - 1 : clamped, extendSelection).caretMoved;
}

bool TextEditBuffer::Select(const std::size_t anchor, const std::size_t caret) noexcept
{
    const bool anchorMoved = PlaceCaret(anchor, false);
    return PlaceCaret(caret, true) || anchorMoved;
}

TextEditResult TextEditBuffer::InsertCharacter(const char32_t codePoint)
{
    std::wstring typed;
    AppendCodePoint(typed, codePoint);
    return Replace(Clean(typed), false);
}

TextEditResult TextEditBuffer::UpdateComposition(TextComposition composition)
{
    TextEditResult result;
    if (composition.text.empty())
    {
        result.caretMoved = composition_.has_value();
        composition_.reset();
        return result;
    }
    if (!composition_.has_value() && HasSelection())
        result = Erase(caret_, caret_);
    // The shown text (committed text and composition) stays within maxLength, so it is what the renderer draws.
    const std::size_t room = rules_.maxLength > text_.size() ? rules_.maxLength - text_.size() : 0;
    composition.text.resize(FitCodePoints(composition.text, room));
    if (composition.text.empty())
    {
        result.caretMoved = result.caretMoved || composition_.has_value();
        composition_.reset();
        return result;
    }
    const std::size_t length = composition.text.size();
    composition.cursor = std::min(composition.cursor, length);
    composition.targetEnd = std::min(composition.targetEnd, length);
    composition.targetBegin = std::min(composition.targetBegin, composition.targetEnd);
    composition_ = std::move(composition);
    result.caretMoved = true;
    return result;
}

TextEditResult TextEditBuffer::CommitComposition(const std::wstring_view text)
{
    TextEditResult result;
    result.caretMoved = composition_.has_value();
    composition_.reset();
    result.Merge(Replace(Clean(text), true));
    return result;
}

TextEditResult TextEditBuffer::CommitPendingComposition()
{
    if (!composition_.has_value())
        return {};
    const std::wstring text = std::move(composition_->text);
    return CommitComposition(text);
}

TextEditResult TextEditBuffer::CancelComposition() noexcept
{
    TextEditResult result;
    result.caretMoved = composition_.has_value();
    composition_.reset();
    return result;
}

TextEditResult TextEditBuffer::Paste(const std::wstring_view text)
{
    return Replace(Clean(text), true);
}

TextEditResult TextEditBuffer::MoveLeft(const TextEditContext& context)
{
    if (HasSelection())
        return MoveTo(SelectionStart(), false);
    return MoveTo(PreviousCaretBoundary(text_, context.caretStops, caret_), false);
}

TextEditResult TextEditBuffer::SelectLeft(const TextEditContext& context)
{
    return MoveTo(PreviousCaretBoundary(text_, context.caretStops, caret_), true);
}

TextEditResult TextEditBuffer::MoveRight(const TextEditContext& context)
{
    if (HasSelection())
        return MoveTo(SelectionEnd(), false);
    return MoveTo(NextCaretBoundary(text_, context.caretStops, caret_), false);
}

TextEditResult TextEditBuffer::SelectRight(const TextEditContext& context)
{
    return MoveTo(NextCaretBoundary(text_, context.caretStops, caret_), true);
}

TextEditResult TextEditBuffer::MoveWordLeft(const TextEditContext&)
{
    return MoveTo(PreviousWordStop(text_, caret_), false);
}

TextEditResult TextEditBuffer::SelectWordLeft(const TextEditContext&)
{
    return MoveTo(PreviousWordStop(text_, caret_), true);
}

TextEditResult TextEditBuffer::MoveWordRight(const TextEditContext&)
{
    return MoveTo(NextWordStop(text_, caret_), false);
}

TextEditResult TextEditBuffer::SelectWordRight(const TextEditContext&)
{
    return MoveTo(NextWordStop(text_, caret_), true);
}

TextEditResult TextEditBuffer::MoveHome(const TextEditContext&)
{
    return MoveTo(0, false);
}

TextEditResult TextEditBuffer::SelectHome(const TextEditContext&)
{
    return MoveTo(0, true);
}

TextEditResult TextEditBuffer::MoveEnd(const TextEditContext&)
{
    return MoveTo(text_.size(), false);
}

TextEditResult TextEditBuffer::SelectEnd(const TextEditContext&)
{
    return MoveTo(text_.size(), true);
}

TextEditResult TextEditBuffer::SelectAll(const TextEditContext&)
{
    TextEditResult result;
    result.caretMoved = anchor_ != 0 || caret_ != text_.size();
    anchor_ = 0;
    caret_ = text_.size();
    return result;
}

TextEditResult TextEditBuffer::DeleteBackward(const TextEditContext& context)
{
    return Erase(PreviousCaretBoundary(text_, context.caretStops, caret_), caret_);
}

TextEditResult TextEditBuffer::DeleteForward(const TextEditContext& context)
{
    return Erase(caret_, NextCaretBoundary(text_, context.caretStops, caret_));
}

TextEditResult TextEditBuffer::DeleteWordBackward(const TextEditContext&)
{
    return Erase(PreviousWordStop(text_, caret_), caret_);
}

TextEditResult TextEditBuffer::DeleteWordForward(const TextEditContext&)
{
    return Erase(caret_, NextWordStop(text_, caret_));
}

TextEditResult TextEditBuffer::Copy(const TextEditContext&)
{
    TextEditResult result;
    if (HasSelection())
        result.clipboardWrite = std::wstring(Selected());
    return result;
}

TextEditResult TextEditBuffer::Cut(const TextEditContext&)
{
    if (!HasSelection())
        return {};
    TextEditResult result;
    result.clipboardWrite = std::wstring(Selected());
    result.Merge(Erase(caret_, caret_));
    return result;
}

TextEditResult TextEditBuffer::PasteClipboard(const TextEditContext& context)
{
    if (!context.readClipboard)
        return {};
    const std::optional<std::wstring> text = context.readClipboard();
    return text.has_value() ? Paste(*text) : TextEditResult{};
}

TextEditResult TextEditBuffer::Submit(const TextEditContext&)
{
    TextEditResult result;
    result.submitted = true;
    return result;
}

TextEditResult TextEditBuffer::Cancel(const TextEditContext&)
{
    TextEditResult result;
    result.canceled = true;
    return result;
}

TextEditResult TextEditBuffer::MoveTo(const std::size_t caret, const bool extendSelection) noexcept
{
    const std::size_t anchor = extendSelection ? anchor_ : caret;
    TextEditResult result;
    result.caretMoved = caret != caret_ || anchor != anchor_;
    caret_ = caret;
    anchor_ = anchor;
    return result;
}

TextEditResult TextEditBuffer::Erase(const std::size_t from, const std::size_t to)
{
    const std::size_t begin = HasSelection() ? SelectionStart() : std::min(from, to);
    const std::size_t end = HasSelection() ? SelectionEnd() : std::max(from, to);
    TextEditResult result;
    if (begin == end)
        return result;
    text_.erase(begin, end - begin);
    caret_ = anchor_ = begin;
    result.textChanged = true;
    result.caretMoved = true;
    return result;
}

TextEditResult TextEditBuffer::Replace(const std::wstring_view clean, const bool cut)
{
    if (clean.empty() || !Allowed(clean))
        return {};
    const std::size_t kept = text_.size() - (SelectionEnd() - SelectionStart());
    const std::size_t room = rules_.maxLength > kept ? rules_.maxLength - kept : 0;
    const std::size_t length = cut ? FitCodePoints(clean, room) : (clean.size() <= room ? clean.size() : 0);
    if (length == 0)
        return {};
    TextEditResult result = Erase(caret_, caret_);
    text_.insert(caret_, clean.substr(0, length));
    caret_ += length;
    anchor_ = caret_;
    result.textChanged = true;
    result.caretMoved = true;
    return result;
}

bool TextEditBuffer::Allowed(const std::wstring_view text) const
{
    if (!rules_.allowedCharacters.has_value())
        return true;
    for (std::size_t index = 0; index < text.size(); index = NextCodePointBoundary(text, index))
    {
        if (rules_.allowedCharacters->find(CodePointAt(text, index)) == std::u32string::npos)
            return false;
    }
    return true;
}

std::wstring_view TextEditBuffer::Selected() const noexcept
{
    return std::wstring_view(text_).substr(SelectionStart(), SelectionEnd() - SelectionStart());
}

} // namespace PhantomCore
