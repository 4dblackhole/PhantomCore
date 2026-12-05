#include "Visual2D/Controls/MarqueeText.h"

#include "Visual2D/Visual2DWidgets.h"

#include <algorithm>
#include <cmath>
#include <utility>


namespace PhantomCore
{
namespace
{
    constexpr wchar_t FirstHighSurrogate = 0xD800, LastHighSurrogate = 0xDBFF;
    constexpr wchar_t FirstLowSurrogate = 0xDC00, LastLowSurrogate = 0xDFFF;

    // Characters, a surrogate pair counting once; at least one.
    [[nodiscard]] std::size_t CountCharacters(const std::wstring_view text) noexcept
    {
        std::size_t count = 0;
        for (std::size_t index = 0; index < text.size(); ++index)
        {
            const bool high = text[index] >= FirstHighSurrogate && text[index] <= LastHighSurrogate;
            if (high && index + 1 < text.size())
            {
                const wchar_t next = text[index + 1];
                if (next >= FirstLowSurrogate && next <= LastLowSurrogate)
                    ++index;
            }
            ++count;
        }
        return std::max<std::size_t>(count, 1);
    }

    [[nodiscard]] MarqueeStyle Checked(MarqueeStyle style) noexcept
    {
        if (!std::isfinite(style.secondsPerCharacter) || style.secondsPerCharacter <= 0.0)
            style.secondsPerCharacter = MarqueeStyle{}.secondsPerCharacter;
        style.secondsPerCharacter =
            std::max(style.secondsPerCharacter, MarqueeTextComponent::MinimumSecondsPerCharacter);
        if (!std::isfinite(style.pauseSeconds))
            style.pauseSeconds = MarqueeStyle{}.pauseSeconds;
        style.pauseSeconds = std::max(style.pauseSeconds, 0.0);
        return style;
    }
}

MarqueeTextComponent::MarqueeTextComponent(std::wstring text, const MarqueeStyle style)
    : text_(std::move(text)), style_(Checked(style)), characters_(CountCharacters(text_))
{
}

void MarqueeTextComponent::SetText(std::wstring text)
{
    if (text_ == text)
        return;
    text_ = std::move(text);
    characters_ = CountCharacters(text_);
    elapsedSeconds_ = 0.0;
    offset_ = 0.0;
    textDirty_ = true;
}

std::wstring_view MarqueeTextComponent::Text() const noexcept
{
    return text_;
}

double MarqueeTextComponent::Offset() const noexcept
{
    return offset_;
}

void MarqueeTextComponent::ShowText(TextVisualComponent& visual)
{
    visual.SetText(text_);
    visual.SetTextOffset({});
    visual.SetRepeatOffset(std::nullopt);
    textDirty_ = false;
}

void MarqueeTextComponent::Update(const double elapsedSeconds)
{
    auto* visual = Owner().GetComponent<TextVisualComponent>();
    if (visual == nullptr || !std::isfinite(elapsedSeconds))
        return;
    // New text shows before the previous text's measurement is read, so an old width cannot move a new string.
    if (textDirty_)
        ShowText(*visual);
    Owner().SetClipRect(visual->ContentBounds());
    const auto measured = visual->MeasuredSize();
    if (!measured.has_value() || measured->width <= visual->ContentBounds().width)
    {
        elapsedSeconds_ = 0.0;
        offset_ = 0.0;
        visual->SetTextOffset({});
        visual->SetRepeatOffset(std::nullopt);
        return;
    }
    const double averageWidth = measured->width / static_cast<double>(characters_);
    const double period = measured->width + averageWidth * static_cast<double>(style_.gapCharacters);
    const double previous = elapsedSeconds_;
    elapsedSeconds_ += std::max(elapsedSeconds, 0.0);
    // Only the part of this update past the pause moves the text.
    const double moving =
        std::max(elapsedSeconds_ - style_.pauseSeconds, 0.0) - std::max(previous - style_.pauseSeconds, 0.0);
    offset_ += moving * averageWidth / style_.secondsPerCharacter;
    if (offset_ >= period)
    {
        offset_ = std::fmod(offset_, period);
        elapsedSeconds_ = 0.0;
    }
    visual->SetTextOffset({-static_cast<float>(offset_), 0.0F});
    visual->SetRepeatOffset(Point{static_cast<float>(period), 0.0F});
}

Visual2DNode& CreateMarqueeText(Visual2DNode& parent, const Rect bounds, std::wstring text, const MarqueeStyle style,
                                std::string name)
{
    Visual2DNode& node = CreateLabel(parent, bounds, L"", std::move(name));
    node.AddComponent<MarqueeTextComponent>(std::move(text), style).Update(0.0);
    return node;
}

} // namespace PhantomCore
