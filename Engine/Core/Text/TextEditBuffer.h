#pragma once

// The state and edits of one single-line text field: committed text, caret and selection, the IME's composition
// and the field's rules. Pure: the clipboard is read through the context and written through the result.

#include "Text/CaretGeometry.h"
#include "Text/TextBoundaries.h"

#include <cstddef>
#include <functional>
#include <optional>
#include <span>
#include <string>
#include <string_view>


namespace PhantomCore
{
// The IME's composition shown at the caret. cursor and the target (the part being converted, empty when
// targetBegin == targetEnd) are UTF-16 indices into text.
struct TextComposition
{
    std::wstring text;
    std::size_t cursor{};
    std::size_t targetBegin{};
    std::size_t targetEnd{};
};

struct TextFieldRules
{
    // UTF-16 units the committed text may hold; a text field allows no more than a renderer draws.
    std::size_t maxLength{MaximumDrawnTextUnits};
    // The only characters text may contain (a number field passes its digits); empty allows all.
    std::optional<std::u32string> allowedCharacters;
};

// What one edit did. The field turns it into actions, a clipboard write and caret blinking.
struct TextEditResult
{
    bool textChanged{};
    // The caret, the selection or the composition moved.
    bool caretMoved{};
    bool submitted{};
    bool canceled{};
    // Text a copy or cut puts on the clipboard.
    std::optional<std::wstring> clipboardWrite;

    // This result followed by next.
    void Merge(TextEditResult next);
};

// What a key command may consult. caretStops are the renderer's stops for the shown text (or none yet); the
// reader gives the clipboard's text or empty when it cannot.
struct TextEditContext
{
    std::span<const CaretStop> caretStops;
    std::function<std::optional<std::wstring>()> readClipboard;
};

class TextEditBuffer final
{
public:
    explicit TextEditBuffer(TextFieldRules rules = {});

    [[nodiscard]] const std::wstring& Text() const noexcept;
    [[nodiscard]] std::size_t Caret() const noexcept;
    [[nodiscard]] std::size_t Anchor() const noexcept;
    [[nodiscard]] bool HasSelection() const noexcept;
    [[nodiscard]] std::size_t SelectionStart() const noexcept;
    [[nodiscard]] std::size_t SelectionEnd() const noexcept;
    [[nodiscard]] const std::optional<TextComposition>& Composition() const noexcept;
    [[nodiscard]] const TextFieldRules& Rules() const noexcept;
    // The text as shown: the committed text with the composition at the caret. Reuses shown's capacity.
    void BuildShownText(std::wstring& shown) const;
    // The caret in the shown text: inside the composition while there is one.
    [[nodiscard]] std::size_t ShownCaret() const noexcept;

    // Replaces the text, dropping control characters and what passes maxLength (not checked against the allowed
    // characters: the owner gives what it wants shown). The caret goes to the end; a composition is dropped.
    bool SetText(std::wstring_view text);
    // New rules cut the text to the new maxLength.
    void SetRules(TextFieldRules rules);

    // Mouse placement; index is in the committed text and snaps to a code point boundary.
    bool PlaceCaret(std::size_t index, bool extendSelection) noexcept;
    bool Select(std::size_t anchor, std::size_t caret) noexcept;

    // A typed character replaces the selection; it is refused when it is not allowed or the field is full.
    TextEditResult InsertCharacter(char32_t codePoint);
    // Starting a composition deletes the selection first. Empty text ends the composition. What passes maxLength
    // with the committed text is not shown (a full field shows no composition).
    TextEditResult UpdateComposition(TextComposition composition);
    // The IME's result replaces the composition; what passes maxLength is dropped, a disallowed result entirely.
    TextEditResult CommitComposition(std::wstring_view text);
    // Commits the field's own copy of the composition (focus lost, a click, the window left the front).
    TextEditResult CommitPendingComposition();
    TextEditResult CancelComposition() noexcept;
    // Drops line breaks, tabs and other control characters, refuses the whole text when a character is not
    // allowed, and keeps what fits maxLength.
    TextEditResult Paste(std::wstring_view text);

    // Key commands (see FindTextEditOperation). Each assumes no composition; the field commits it first.
    TextEditResult MoveLeft(const TextEditContext& context);
    TextEditResult SelectLeft(const TextEditContext& context);
    TextEditResult MoveRight(const TextEditContext& context);
    TextEditResult SelectRight(const TextEditContext& context);
    TextEditResult MoveWordLeft(const TextEditContext& context);
    TextEditResult SelectWordLeft(const TextEditContext& context);
    TextEditResult MoveWordRight(const TextEditContext& context);
    TextEditResult SelectWordRight(const TextEditContext& context);
    TextEditResult MoveHome(const TextEditContext& context);
    TextEditResult SelectHome(const TextEditContext& context);
    TextEditResult MoveEnd(const TextEditContext& context);
    TextEditResult SelectEnd(const TextEditContext& context);
    TextEditResult SelectAll(const TextEditContext& context);
    TextEditResult DeleteBackward(const TextEditContext& context);
    TextEditResult DeleteForward(const TextEditContext& context);
    TextEditResult DeleteWordBackward(const TextEditContext& context);
    TextEditResult DeleteWordForward(const TextEditContext& context);
    TextEditResult Copy(const TextEditContext& context);
    TextEditResult Cut(const TextEditContext& context);
    TextEditResult PasteClipboard(const TextEditContext& context);
    TextEditResult Submit(const TextEditContext& context);
    TextEditResult Cancel(const TextEditContext& context);

private:
    // Moves the caret to caret; keeps the anchor when extending, else collapses the selection there.
    [[nodiscard]] TextEditResult MoveTo(std::size_t caret, bool extendSelection) noexcept;
    // Deletes the selection, or else [from, to) around the caret.
    [[nodiscard]] TextEditResult Erase(std::size_t from, std::size_t to);
    // Replaces the selection with clean text. Too long text is cut when cut is set and else refused.
    [[nodiscard]] TextEditResult Replace(std::wstring_view clean, bool cut);
    [[nodiscard]] bool Allowed(std::wstring_view text) const;
    [[nodiscard]] std::wstring_view Selected() const noexcept;

    std::wstring text_;
    std::size_t caret_{};
    std::size_t anchor_{};
    std::optional<TextComposition> composition_;
    TextFieldRules rules_;
};

// A key command of TextEditBuffer.
using TextEditOperation = TextEditResult (TextEditBuffer::*)(const TextEditContext&);

} // namespace PhantomCore
