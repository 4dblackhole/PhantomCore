#pragma once

// Which edit a key does in a single-line field. A table lookup, so a new key is a new row.

#include "Text/TextEditBuffer.h"

#include <cstdint>
#include <optional>


namespace PhantomCore
{
// A key-down with the modifiers held. Keys are Win32 Virtual-Key values.
struct TextEditKey
{
    std::uint16_t virtualKey{};
    bool control{};
    bool shift{};
};

// The command of key; empty for a key that edits nothing (letters arrive as characters, Tab does nothing).
[[nodiscard]] std::optional<TextEditOperation> FindTextEditOperation(TextEditKey key) noexcept;

} // namespace PhantomCore
