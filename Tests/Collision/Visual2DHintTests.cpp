#include "Visual2DHintTests.h"
#include "../App/InputStateTestAccess.h"
#include "PhantomCore.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <iostream>
#include <limits>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

using namespace PhantomCore;

namespace
{
    int failures = 0;

    void Check(const bool condition, const std::string_view description)
    {
        if (!condition)
        {
            ++failures;
            std::cerr << "FAILED: " << description << '\n';
        }
    }

    constexpr std::uint16_t KeyEscape = 0x1B, KeyEnd = 0x23, KeyHome = 0x24, KeyUp = 0x26, KeyDown = 0x28;

    [[nodiscard]] Point CenterOf(const Visual2DNode& node)
    {
        const Rect bounds = node.BoundsInCanvas();
        return {bounds.x + bounds.width * 0.5F, bounds.y + bounds.height * 0.5F};
    }

    [[nodiscard]] std::size_t CountType(const std::vector<Action>& actions, const ActionType type)
    {
        return static_cast<std::size_t>(
            std::ranges::count_if(actions, [type](const Action& action) { return action.Type() == type; }));
    }

    // The first action of type; actions also hold the focus moves of the keyboard router.
    [[nodiscard]] const Action* FirstOf(const std::vector<Action>& actions, const ActionType type)
    {
        const auto found =
            std::ranges::find_if(actions, [type](const Action& action) { return action.Type() == type; });
        return found != actions.end() ? &*found : nullptr;
    }

    [[nodiscard]] std::size_t CountNamed(const Visual2DNode& node, const std::string_view name)
    {
        std::size_t count = node.Name() == name ? 1 : 0;
        for (const auto& child : node.Children())
            count += CountNamed(*child, name);
        return count;
    }

    [[nodiscard]] const Visual2DNode* FindNamed(const Visual2DNode& node, const std::string_view name)
    {
        if (node.Name() == name)
            return &node;
        for (const auto& child : node.Children())
        {
            if (const Visual2DNode* found = FindNamed(*child, name))
                return found;
        }
        return nullptr;
    }

    // A 1280x720 Canvas with its routers, driven one Update at a time.
    struct Screen
    {
        Visual2DCanvas canvas{Size{1280.0F, 720.0F}, CanvasScaleMode::Fixed};
        Visual2DInputRouter pointer;
        Visual2DKeyboardRouter keyboard;

        void Pointer(const Point at, const bool down, const bool pressed, const bool released)
        {
            PointerInput input;
            input.position = at;
            input.leftButtonDown = down;
            input.leftButtonPressed = pressed;
            input.leftButtonReleased = released;
            pointer.Process(canvas, input);
            const KeyboardCanvas entry{&canvas, &pointer, {}};
            static_cast<void>(keyboard.Process({&entry, 1}, {}));
            canvas.Update(0.0);
        }
        void Click(const Point at)
        {
            Pointer(at, true, true, false);
            Pointer(at, false, false, true);
        }
        void Key(const std::uint16_t key)
        {
            const std::vector<TextInputEvent> events{{TextInputEvent::EditKey{key, false, false, false}}};
            const KeyboardCanvas entry{&canvas, &pointer, {}};
            static_cast<void>(keyboard.Process({&entry, 1}, {events, nullptr}));
            canvas.Update(0.0);
        }
    };

    [[nodiscard]] TooltipContent Hint(std::wstring label)
    {
        TooltipContent content;
        content.label = std::move(label);
        return content;
    }

    // The hint times of a game; a style without them shows its hints at once.
    [[nodiscard]] TooltipStyle Timed()
    {
        TooltipStyle style;
        style.delaySeconds = 0.5;
        style.warmSeconds = 0.3;
        style.warmDelaySeconds = 0.06;
        return style;
    }

    // One Update of a Scene with hints: the pointer at a place (none outside the window), then the hints.
    void Rest(Screen& screen, Tooltip& tip, const double seconds, const std::optional<Point> at,
              const InputState& input = {}, const bool enabled = true)
    {
        PointerInput pointer;
        pointer.available = at.has_value();
        pointer.position = at.value_or(Point{});
        pointer.elapsedSeconds = seconds;
        screen.pointer.Process(screen.canvas, pointer);
        tip.Update(input, screen.pointer, enabled);
    }
    void Rest(Screen& screen, Tooltip& tip, const double seconds, const Visual2DNode& on, const InputState& input = {},
              const bool enabled = true)
    {
        Rest(screen, tip, seconds, CenterOf(on), input, enabled);
    }

    void TestTooltipTiming()
    {
        Screen screen;
        Visual2DNode& alpha = CreateButton(screen.canvas.Root(), {-100, 0, 80, 30}, L"A", "Alpha");
        Visual2DNode& beta = CreateButton(screen.canvas.Root(), {0, 0, 80, 30}, L"B", "Beta");
        Tooltip tip(screen.canvas, Timed());
        tip.Set(alpha, Hint(L"Alpha"));
        tip.Set(beta, Hint(L"Beta"));
        Rest(screen, tip, 0.3, alpha);
        Rest(screen, tip, 0.1, std::nullopt);
        Rest(screen, tip, 0.4, alpha);
        Check(!tip.IsShown(), "Leaving before half a second and coming back starts the wait again");
        Rest(screen, tip, 0.11, alpha);
        Check(tip.ShownTarget() == alpha.Id(), "After half a second on a control its hint shows");
        Rest(screen, tip, 0.0, beta);
        Rest(screen, tip, 0.07, beta);
        Check(tip.ShownTarget() == beta.Id(), "Moving straight to the next control shows its hint at once");

        // A press, a wheel turn and a key each hide the hint, and it stays hidden on that control.
        for (int kind = 0; kind < 3; ++kind)
        {
            InputState input;
            if (kind == 0)
                InputStateTestAccess::Press(input, 1);
            else if (kind == 1)
                InputStateTestAccess::Wheel(input, 1);
            else
                InputStateTestAccess::Key(input, true, 1);
            Rest(screen, tip, 0.0, beta, input);
            Check(!tip.IsShown(), "A press, the wheel or a key hides the hint");
            Rest(screen, tip, 1.0, beta);
            Check(!tip.IsShown(), "A dismissed hint stays hidden on the same control");
            Rest(screen, tip, 0.0, alpha);
            Rest(screen, tip, 0.6, alpha);
            Rest(screen, tip, 0.0, beta);
            Rest(screen, tip, 0.07, beta);
            Check(tip.ShownTarget() == beta.Id(), "Coming back from another control shows the hint again");
        }
        Rest(screen, tip, 0.0, beta, {}, false);
        Check(!tip.IsShown(), "A covered screen shows no hint");
    }

    void TestTooltipPlacement()
    {
        Screen screen;
        Tooltip tip(screen.canvas, Timed());
        const auto showOn = [&](const Visual2DNode& node) {
            Rest(screen, tip, 0.0, std::nullopt);
            Rest(screen, tip, 1.0, node);
            return tip.PlateBounds().value_or(Rect{});
        };
        Visual2DNode& middle = CreateButton(screen.canvas.Root(), {-40, 0, 80, 30}, L"", "Middle");
        tip.Set(middle, Hint(L"Middle"));
        const Rect under = showOn(middle);
        Check(under.y + under.height <= 0.0F, "A hint sits under its control");
        Visual2DNode& bottom = CreateButton(screen.canvas.Root(), {-40, -355, 80, 20}, L"", "Bottom");
        tip.Set(bottom, Hint(L"Bottom"));
        const Rect flipped = showOn(bottom);
        Check(flipped.y >= -335.0F, "At the bottom edge the hint goes above its control");
        Visual2DNode& corner = CreateButton(screen.canvas.Root(), {560, 300, 80, 20}, L"", "Corner");
        tip.Set(corner, Hint(L"A hint near the right edge of the screen"));
        const Rect kept = showOn(corner);
        Check(kept.x + kept.width <= 632.0F && kept.y + kept.height <= 300.0F, "A hint stays on screen at the edge");

        TooltipContent beside = Hint(L"Beside");
        beside.side = TooltipSide::Right;
        tip.Set(middle, beside);
        const Rect right = showOn(middle);
        Check(right.x >= 48.0F && right.y < 30.0F && right.y + right.height > 0.0F, "A right-side hint sits beside");
        tip.Set(corner, [] {
            TooltipContent content = Hint(L"No room");
            content.side = TooltipSide::Right;
            return content;
        }());
        const Rect fallback = showOn(corner);
        Check(fallback.y + fallback.height <= 300.0F, "Without room on the right the hint goes under its control");

        // A long label alone breaks into lines within the plate's width.
        TooltipContent longText = Hint(L"A very long name that cannot fit on one line of the plate and so breaks");
        tip.Set(middle, longText);
        const Rect wrapped = showOn(middle);
        const TooltipStyle style{};
        const Visual2DNode* label = FindNamed(screen.canvas.Root(), "Tooltip.Label");
        const std::wstring_view shown = label != nullptr ? label->GetComponent<TextVisualComponent>()->Text() : L"";
        const bool broken = shown.find(L'\n') != std::wstring_view::npos;
        Check(broken && wrapped.width <= style.regular.maximumWidth, "A long label breaks into lines within the plate");
        Check(wrapped.height >= style.regular.lineHeight * 2.0F, "The plate grows with the label's lines");

        // Key chips: the game splits the shortcut; the tooltip draws the chips and the joins.
        TooltipContent keys = Hint(L"Options");
        keys.keys = {{L"Ctrl"}, {L"O", TooltipJoin::Chord}, {L"F1", TooltipJoin::Alternative}};
        tip.Set(middle, keys);
        static_cast<void>(showOn(middle));
        const std::size_t chips = CountNamed(screen.canvas.Root(), "Tooltip.Key");
        Check(chips == 3 && CountNamed(screen.canvas.Root(), "Tooltip.Join") == 2,
              "A shortcut shows a chip per key and the joins between them");
        std::vector<float> joinWidths;
        if (const Visual2DNode* plateRoot = FindNamed(screen.canvas.Root(), "Tooltip"))
            for (const auto& child : plateRoot->Children())
                if (child->Name() == "Tooltip.Join")
                    joinWidths.push_back(child->NodeSize().width);
        Check(joinWidths == std::vector<float>{style.chordJoinWidth, style.alternativeJoinWidth},
              "A chord's join and an alternative's join keep their fixed widths");

        // A style whose arrow is larger than the plate keeps the arrow inside it (no inverted range).
        TooltipStyle tight = Timed();
        tight.arrowSize = 40.0F;
        tight.paddingX = tight.paddingY = 0.0F;
        Tooltip small(screen.canvas, tight);
        small.Set(middle, Hint(L"x"));
        Rest(screen, small, 0.0, std::nullopt);
        Rest(screen, small, 1.0, middle);
        Check(small.IsShown(), "A hint whose arrow is larger than its plate still shows");
        small.Hide();

        // The plate takes no pointer: a control under it still gets the pointer.
        TooltipContent plain = Hint(L"Middle");
        tip.Set(middle, plain);
        const Rect plate = showOn(middle);
        Visual2DNode& covered = CreateButton(screen.canvas.Root(), {plate.x, plate.y, plate.width, plate.height}, L"",
                                             "Covered");
        screen.Pointer({plate.x + plate.width * 0.5F, plate.y + plate.height * 0.5F}, false, false, false);
        Check(screen.pointer.HoveredNode() == covered.Id(), "The hint takes no pointer");

        // The hint goes with its control.
        static_cast<void>(showOn(middle));
        static_cast<void>(screen.canvas.Root().RemoveChild(middle.Id()));
        screen.canvas.Update(0.0);
        Rest(screen, tip, 0.0, std::nullopt);
        Check(!tip.IsShown() && screen.canvas.Overlays().OpenCount() == 0, "A removed control's hint closes");
        static_cast<void>(showOn(bottom));
        screen.canvas.Overlays().CloseAll();
        Rest(screen, tip, 0.0, bottom);
        Check(!tip.IsShown(), "Closing every overlay hides the hint");
        Rest(screen, tip, 0.1, bottom);
        Check(tip.IsShown(), "The hint comes back on the same control after the short delay");
    }

    // Lines inside a control that keeps the pointer (a card's title), ancestor lookup and the plate's exact size.
    void TestTooltipLines()
    {
        Screen screen;
        Visual2DCanvas& canvas = screen.canvas;
        Tooltip tip(canvas, Timed());
        Visual2DNode& card = CreateButton(canvas.Root(), {-200, 0, 300, 60}, L"", "Card");
        Visual2DNode& title = CreateLabel(card, {20, 30, 200, 20}, L"Title", "Title");
        Visual2DNode& other = CreateButton(canvas.Root(), {200, 0, 80, 40}, L"", "Other");
        Visual2DNode& child = CreateButton(other, {0, 0, 10, 10}, L"", "Child");
        tip.SetLine(title, Hint(L"Title - Alias"));
        const Point overTitle{-150, 40}, belowTitle{-150, 10};
        Rest(screen, tip, 0.6, std::nullopt);
        Check(!tip.IsShown(), "A line hint needs the pointer");
        Rest(screen, tip, 0.6, overTitle);
        Check(tip.ShownTarget() == title.Id(), "Resting on the line inside the pointed card shows its hint");
        Rest(screen, tip, 0.016, belowTitle);
        Check(!tip.IsShown(), "Leaving the line hides its hint while the card stays pointed");
        Visual2DNode& cover = CreateButton(canvas.Root(), {-200, 0, 300, 60}, L"", "Cover");
        screen.pointer.InvalidateHitTest();
        Rest(screen, tip, 0.6, overTitle);
        Check(screen.pointer.HoveredNode() == cover.Id() && !tip.IsShown(),
              "A line shows nothing when the pointed control does not hold it");
        static_cast<void>(canvas.Root().RemoveChild(cover.Id()));
        screen.pointer.InvalidateHitTest();
        tip.Clear();
        Rest(screen, tip, 0.6, overTitle);
        Check(!tip.IsShown() && tip.HintCount() == 0, "Clearing forgets every hint");

        tip.Set(other, Hint(L"Other"));
        Rest(screen, tip, 0.0, std::nullopt);
        Rest(screen, tip, 0.6, child);
        Check(tip.ShownTarget() == other.Id(), "A pointed child shows its nearest hinted ancestor's hint");
        const TooltipStyle style{};
        const Rect plate = tip.PlateBounds().value_or(Rect{});
        const Rect target = other.BoundsInCanvas();
        const float oneLine = style.paddingY * 2.0F + style.regular.lineHeight;
        Check(std::abs(plate.y + plate.height - (target.y - style.offset)) < 0.01F && plate.height == oneLine,
              "The plate sits the offset under its control and is one line high");
        tip.Set(other, Hint(L"Blue Hour Sketch of a Very Long Morning Over the Harbour and the Quiet Sea"));
        const Rect grown = tip.PlateBounds().value_or(Rect{});
        const Visual2DNode* label = FindNamed(canvas.Root(), "Tooltip.Label");
        const std::wstring_view shown = label != nullptr ? label->GetComponent<TextVisualComponent>()->Text() : L"";
        const auto lines = static_cast<float>(std::ranges::count(shown, L'\n') + 1);
        Check(lines >= 2.0F && grown.width <= style.regular.maximumWidth,
              "A new hint on a shown control shows at once, broken into lines");
        Check(grown.height == style.paddingY * 2.0F + style.regular.lineHeight * lines, "The plate grows a line each");
    }

    // The plate's bands in creation order.
    [[nodiscard]] std::vector<const Visual2DNode*> Bands(const Visual2DNode& root)
    {
        std::vector<const Visual2DNode*> bands;
        if (const Visual2DNode* plate = FindNamed(root, "Tooltip"))
            for (const auto& child : plate->Children())
                if (child->Name() == "Tooltip.Band")
                    bands.push_back(child.get());
        return bands;
    }

    [[nodiscard]] Color FillOf(const Visual2DNode& band)
    {
        const auto* sprite = band.GetComponent<SpriteVisualComponent>();
        return sprite != nullptr ? sprite->Style().normal : Color{};
    }

    [[nodiscard]] const TextVisualComponent* BandText(const Visual2DNode& band)
    {
        const Visual2DNode* text = FindNamed(band, "Text");
        return text != nullptr ? text->GetComponent<TextVisualComponent>() : nullptr;
    }

    [[nodiscard]] bool SameColor(const Color left, const Color right) noexcept
    {
        const bool rgb = left.red == right.red && left.green == right.green;
        return rgb && left.blue == right.blue && left.alpha == right.alpha;
    }

    // Coloured bands: their count, order, fills and text, alone and under a label, and the plate at the edges.
    void TestTooltipBands()
    {
        Screen screen;
        Tooltip tip(screen.canvas, Timed());
        const TooltipStyle style{};
        const auto showOn = [&](const Visual2DNode& node) {
            Rest(screen, tip, 0.0, std::nullopt);
            Rest(screen, tip, 1.0, node);
            return tip.PlateBounds().value_or(Rect{});
        };
        const std::vector<Color> fills{{1, 1, 1, 1}, {0, 1, 1, 1}, {0, 1, 0, 1}, {1, 0.75F, 0, 1}, {0.25F, 0, 1, 1}};
        const Color white{1, 1, 1, 1};
        TooltipContent stack;
        for (std::size_t index = 0; index < fills.size(); ++index)
            stack.bands.push_back({L"±" + std::to_wstring(index + 1) + L" ms", fills[index]});
        stack.bands.back().textColor = white;
        Check(!stack.Empty() && TooltipContent{}.Empty(), "Bands alone are content; nothing at all is empty");

        Visual2DNode& middle = CreateButton(screen.canvas.Root(), {-40, 0, 80, 30}, L"", "Middle");
        tip.Set(middle, stack);
        const Rect plate = showOn(middle);
        const auto bands = Bands(screen.canvas.Root());
        Check(bands.size() == fills.size(), "A plate shows a band per entry");
        bool ordered = bands.size() == fills.size();
        for (std::size_t index = 0; ordered && index < bands.size(); ++index)
        {
            const auto* text = BandText(*bands[index]);
            const std::wstring expected = L"±" + std::to_wstring(index + 1) + L" ms";
            ordered = SameColor(FillOf(*bands[index]), fills[index]) && text != nullptr && text->Text() == expected;
            // Each band sits right under the one before it, as wide as the plate's inside.
            const Rect bounds = bands[index]->Bounds();
            const float top = plate.height - style.paddingY - style.bandHeight * static_cast<float>(index);
            ordered = ordered && std::abs(bounds.y + bounds.height - top) < 0.01F;
            ordered = ordered && std::abs(bounds.width - (plate.width - style.paddingX * 2.0F)) < 0.01F;
        }
        Check(ordered, "Bands keep their order, fills and text from the top down, touching, plate-wide");
        const auto* first = bands.empty() ? nullptr : BandText(*bands.front());
        const auto* last = bands.empty() ? nullptr : BandText(*bands.back());
        Check(first != nullptr && SameColor(first->TextColor(), style.band.color),
              "A band takes the style's text colour");
        Check(last != nullptr && SameColor(last->TextColor(), white), "A band's own text colour replaces the style's");
        const float bandsOnly = style.paddingY * 2.0F + style.bandHeight * static_cast<float>(fills.size());
        Check(std::abs(plate.height - bandsOnly) < 0.01F, "Bands alone: padding, the bands, padding");
        const float narrowest = style.bandMinimumWidth + style.paddingX * 2.0F;
        Check(plate.width >= narrowest && plate.width <= style.regular.maximumWidth,
              "The plate is at least a band's narrowest width and at most the widest plate");
        Check(FindNamed(screen.canvas.Root(), "Tooltip.Label") == nullptr, "Bands alone show no label");

        // Under a label: the label's row on top, then the bands.
        TooltipContent mixed = stack;
        mixed.label = L"Windows";
        tip.Set(middle, mixed);
        const Rect both = showOn(middle);
        const float labelled = style.paddingY * 3.0F + style.regular.lineHeight + style.bandHeight * 5.0F;
        Check(std::abs(both.height - labelled) < 0.01F, "A label adds its row and padding above the bands");
        const Visual2DNode* label = FindNamed(screen.canvas.Root(), "Tooltip.Label");
        const auto mixedBands = Bands(screen.canvas.Root());
        const bool above = label != nullptr && !mixedBands.empty() &&
                           label->Bounds().y >= mixedBands.front()->Bounds().y + style.bandHeight - 0.01F;
        Check(above && mixedBands.size() == 5, "The label sits above the first band");

        // A label alone keeps its old plate: one line and the padding.
        tip.Set(middle, Hint(L"Plain"));
        const Rect plain = showOn(middle);
        Check(plain.height == style.paddingY * 2.0F + style.regular.lineHeight && Bands(screen.canvas.Root()).empty(),
              "A label without bands is unchanged");

        // At the bottom edge a tall stack goes above its control; at the right edge it stays on screen.
        Visual2DNode& bottom = CreateButton(screen.canvas.Root(), {-40, -355, 80, 20}, L"", "Bottom");
        tip.Set(bottom, stack);
        const Rect flipped = showOn(bottom);
        Check(flipped.y >= -335.0F && flipped.y + flipped.height <= 360.0F - style.margin,
              "At the bottom edge the bands go above their control");
        Visual2DNode& corner = CreateButton(screen.canvas.Root(), {580, 300, 50, 20}, L"", "Corner");
        tip.Set(corner, stack);
        const Rect kept = showOn(corner);
        Check(kept.x + kept.width <= 640.0F - style.margin + 0.01F && kept.y + kept.height <= 300.0F,
              "At the right edge the bands stay on screen");

        // Under key chips: the chips sit the padding under the plate's top, the bands under the chips' row.
        TooltipContent keyed = stack;
        keyed.label = L"Keys";
        keyed.keys = {{L"Ctrl"}, {L"O", TooltipJoin::Chord}};
        tip.Set(middle, keyed);
        const Rect keyedPlate = showOn(middle);
        const float keyRow = style.keyHeight + style.paddingY * 2.0F;
        Check(std::abs(keyedPlate.height - (keyRow + style.bandHeight * 5.0F + style.paddingY)) < 0.01F,
              "Key chips and bands: the chips' row, the bands, the padding");
        const Visual2DNode* chip = FindNamed(screen.canvas.Root(), "Tooltip.Key");
        const auto keyedBands = Bands(screen.canvas.Root());
        const float chipBottom = keyedPlate.height - style.paddingY - style.keyHeight;
        const float firstBandBottom = keyedPlate.height - keyRow - style.bandHeight;
        const bool chipPlaced = chip != nullptr && std::abs(chip->Bounds().y - chipBottom) < 0.01F;
        const bool bandsUnder =
            !keyedBands.empty() && std::abs(keyedBands.front()->Bounds().y - firstBandBottom) < 0.01F;
        Check(chipPlaced && bandsUnder, "Key chips keep the padding under the top and the bands start under their row");

        // Beside a note: the note shares the label's row.
        TooltipContent noted = stack;
        noted.label = L"Name";
        noted.note = L"note";
        tip.Set(middle, noted);
        const Rect notedPlate = showOn(middle);
        const Visual2DNode* note = FindNamed(screen.canvas.Root(), "Tooltip.Note");
        const Visual2DNode* name = FindNamed(screen.canvas.Root(), "Tooltip.Label");
        const bool sameRow = note != nullptr && name != nullptr && note->Bounds().y == name->Bounds().y;
        Check(sameRow && std::abs(notedPlate.height - labelled) < 0.01F,
              "A note sits in the label's row above the bands");

        // A large hint: its label row is large, the bands keep the style's band height.
        TooltipContent large = mixed;
        large.large = true;
        tip.Set(middle, large);
        const Rect largePlate = showOn(middle);
        const float largeHeight = style.paddingY * 3.0F + style.large.lineHeight + style.bandHeight * 5.0F;
        const auto largeBands = Bands(screen.canvas.Root());
        Check(std::abs(largePlate.height - largeHeight) < 0.01F && !largeBands.empty() &&
                  largeBands.front()->Bounds().height == style.bandHeight,
              "A large hint has a large label row and bands of the band height");

        // A band wider than the widest plate: the plate stops at its widest and the band fills its inside.
        TooltipContent wide;
        wide.bands = {{std::wstring(100, L'w'), fills[0]}};
        tip.Set(middle, wide);
        const Rect widePlate = showOn(middle);
        const auto wideBands = Bands(screen.canvas.Root());
        const float inside = style.regular.maximumWidth - style.paddingX * 2.0F;
        Check(widePlate.width == style.regular.maximumWidth && wideBands.size() == 1 &&
                  std::abs(wideBands.front()->Bounds().width - inside) < 0.01F,
              "A band wider than the widest plate keeps the plate at its widest");

        // The same content again leaves the shown plate as it is; new content rebuilds it.
        tip.Set(middle, stack);
        static_cast<void>(showOn(middle));
        const Visual2DNode* before = FindNamed(screen.canvas.Root(), "Tooltip");
        const NodeId plateId = before != nullptr ? before->Id() : NodeId{};
        tip.Set(middle, stack);
        const Visual2DNode* again = FindNamed(screen.canvas.Root(), "Tooltip");
        Check(again != nullptr && again->Id() == plateId, "Setting the same content keeps the shown plate");
        TooltipContent changed = stack;
        changed.bands.back().textColor.reset();
        tip.Set(middle, changed);
        const Visual2DNode* rebuilt = FindNamed(screen.canvas.Root(), "Tooltip");
        Check(rebuilt != nullptr && rebuilt->Id() != plateId,
              "A changed text colour is new content and rebuilds the plate");

        // Replacing the content of a shown control rebuilds its bands; removing it leaves none.
        static_cast<void>(showOn(corner));
        TooltipContent fewer;
        fewer.bands = {{L"one", fills[0]}, {L"two", fills[1]}};
        tip.Set(corner, fewer);
        Check(Bands(screen.canvas.Root()).size() == 2, "New bands on a shown control replace the old ones at once");
        tip.Set(corner, {});
        Check(!tip.IsShown() && CountNamed(screen.canvas.Root(), "Tooltip.Band") == 0, "Removed bands leave nothing");
    }

    void TestPopupMenu()
    {
        Screen screen;
        Visual2DNode& owner = CreatePanel(screen.canvas.Root(), {-50, 0, 100, 40}, "Card");
        Visual2DNode& under = CreateButton(screen.canvas.Root(), {-600, -340, 100, 40}, L"", "Under");
        auto& overlays = screen.canvas.Overlays();
        PopupMenuStyle style;
        style.list.edgeThickness = 0.0F;
        style.list.cornerRadius = 4.0F;
        style.list.ruleGap = 9.0F;
        const std::vector<PopupMenuItem> items{{L"New"}, {L"Edit"}, {L"Delete", true}, {L"Open folder"}};
        Check(OpenPopupMenu(overlays, owner, {0, 0}, {}, style) == 0, "A menu without items does not open");

        const OverlayId corner = OpenPopupMenu(overlays, owner, {630, -350}, items, style);
        const Visual2DNode* content = overlays.Content(corner);
        const Rect box = content != nullptr ? content->BoundsInCanvas() : Rect{};
        Check(content != nullptr && box.x + box.width <= 640.0F && box.x < 630.0F,
              "In a corner the menu opens to the left");
        Check(box.y >= -360.0F && box.y + box.height <= 360.0F, "In a corner the menu opens upward, on screen");
        const auto* list = content != nullptr ? content->GetComponent<PopupListComponent>() : nullptr;
        const auto* panel = content != nullptr ? content->GetComponent<SpriteVisualComponent>() : nullptr;
        Check(panel != nullptr && panel->CornerRadius() == 4.0F, "The menu panel takes the style's corner radius");
        const float tall = 4.0F * style.list.rowHeight + style.list.ruleGap + style.list.padding * 2.0F;
        Check(std::abs(box.height - tall) < 0.01F, "A group adds its gap above the row that starts it");
        Check(list != nullptr && !list->Active().has_value() && !list->Chosen().has_value(),
              "A menu has no chosen or pointed row at first");
        screen.Pointer({0, 0}, false, false, false);
        screen.Key(KeyDown);
        Check(list != nullptr && list->Active() == std::size_t{0}, "Down points at the first item");
        // Rows of a new group have a rule; the first row never does.
        std::size_t rules = 0;
        for (std::vector<const Visual2DNode*> stack{content}; !stack.empty();)
        {
            const Visual2DNode* node = stack.back();
            stack.pop_back();
            if (!node->IsVisible())
                continue;
            if (node->Name() == "Rule")
                ++rules;
            for (const auto& child : node->Children())
                stack.push_back(child.get());
        }
        Check(rules == 1, "The item that starts a group has a rule above it");
        screen.Key(KeyEscape);
        auto actions = screen.canvas.TakeActions();
        const Action* dismissed = FirstOf(actions, ActionType::Dismissed);
        const bool fromOwner = dismissed != nullptr && dismissed->source == owner.Id();
        Check(!overlays.IsOpen(corner) && CountType(actions, ActionType::Dismissed) == 1 && fromOwner,
              "Escape closes the menu with Dismissed from its owner");

        const OverlayId chosen = OpenPopupMenu(overlays, owner, {0, 0}, items, style);
        const Rect menu = overlays.Content(chosen)->BoundsInCanvas();
        const float rowHeight = style.list.rowHeight;
        screen.Click({menu.x + 20.0F, menu.y + menu.height - style.list.padding - rowHeight * 1.5F});
        actions = screen.canvas.TakeActions();
        const Action* picked = FirstOf(actions, ActionType::SelectionChanged);
        const bool second = picked != nullptr && picked->SelectedIndex() == std::size_t{1};
        Check(!overlays.IsOpen(chosen) && second && picked->source == owner.Id(),
              "A click on an item reports its index from the owner and closes the menu");

        const OverlayId outside = OpenPopupMenu(overlays, owner, {0, 0}, items, style);
        screen.Click(CenterOf(under));
        actions = screen.canvas.TakeActions();
        Check(!overlays.IsOpen(outside) && CountType(actions, ActionType::Dismissed) == 1 &&
                  CountType(actions, ActionType::Clicked) == 0,
              "A press outside closes the menu and does not press what lies under it");

        const OverlayId replaced = OpenPopupMenu(overlays, owner, {0, 0}, items, style);
        const OverlayId next = OpenPopupMenu(overlays, owner, {100, 0}, items, style);
        Check(!overlays.IsOpen(replaced) && overlays.IsOpen(next), "Opening a menu closes the one already open");
        overlays.CloseAll();
        Check(!overlays.IsOpen(next), "Closing every overlay (an alert opening) closes the menu");
        static_cast<void>(screen.canvas.TakeActions());

        // A wheel turn outside the menu scrolls the list below it and leaves the menu open.
        Visual2DNode& below =
            CreateScrollView(screen.canvas.Root(), {300, -300, 200, 200}, ScrollAxis::Vertical, "List");
        auto& view = *below.GetComponent<ScrollViewComponent>();
        view.SetContentLength(2000.0F);
        const OverlayId wheeled = OpenPopupMenu(overlays, owner, {0, 0}, items, style);
        PointerInput wheel;
        wheel.position = CenterOf(below);
        wheel.wheelDelta = -1.0F;
        screen.pointer.Process(screen.canvas, wheel);
        Check(overlays.IsOpen(wheeled) && view.Offset() > 0.0F, "The wheel outside a menu scrolls what lies below it");
        overlays.CloseAll();
        static_cast<void>(screen.canvas.TakeActions());

        // List items are estimated at 0.58 of the text size per narrow character, as before the shared estimate.
        PopupListStyle listStyle;
        auto widthList =
            CreatePopupList(screen.canvas.Root().NodeIds(), listStyle, {L"aaaaaaaaaa"}, std::nullopt, owner.Id());
        const float expected = 10.0F * 0.58F * listStyle.item.size + listStyle.textLeft + listStyle.textRight;
        Check(std::abs(widthList->GetComponent<PopupListComponent>()->PreferredWidth(0.0F) - expected) < 0.01F,
              "A list's width estimate is unchanged");

        // Items with a key at their right end, a check and a disabled one (an editor's File menu).
        std::vector<PopupMenuItem> marked{{L"Save", false, L"Ctrl+S"}, {L"Undo", false, L"Ctrl+Z", false, false},
                                          {L"Realtime", true, L"", true}, {L"Score"}};
        const OverlayId keyed = OpenPopupMenu(overlays, owner, {0, 0}, marked, style);
        const Visual2DNode* keyedContent = overlays.Content(keyed);
        auto* keyedList = keyedContent != nullptr ? keyedContent->GetComponent<PopupListComponent>() : nullptr;
        std::size_t details = 0, checks = 0;
        for (std::vector<const Visual2DNode*> stack{keyedContent}; !stack.empty() && stack.back() != nullptr;)
        {
            const Visual2DNode* node = stack.back();
            stack.pop_back();
            if (!node->IsVisible())
                continue;
            if (node->Name() == "Detail")
                ++details;
            checks += node->Name() == "Check.Long" ? 1 : 0;
            for (const auto& child : node->Children())
                stack.push_back(child.get());
        }
        Check(details == 2 && checks == 1, "Items show their keys and the checked one its check");
        const float plainWidth = CreatePopupList(screen.canvas.Root().NodeIds(), style.list, {L"Save", L"Undo", L"Realtime", L"Score"},
                                                 std::nullopt, owner.Id())
                                     ->GetComponent<PopupListComponent>()
                                     ->PreferredWidth(0.0F);
        Check(keyedList != nullptr && keyedList->PreferredWidth(0.0F) > plainWidth, "Keys make a menu wider");
        const PopupListStyle doubled = style.list.Scaled(2.0F);
        Check(doubled.detail.size == style.list.detail.size * 2.0F && doubled.detailGap == style.list.detailGap * 2.0F,
              "A scaled list scales its keys and their gap");
        screen.Pointer({0, 0}, false, false, false);
        screen.Key(KeyDown);
        screen.Key(KeyDown);
        Check(keyedList != nullptr && keyedList->Active() == std::size_t{2}, "The keys pass over a disabled item");
        screen.Key(KeyUp);
        Check(keyedList != nullptr && keyedList->Active() == std::size_t{0}, "both ways");
        const Rect keyedBox = keyedContent != nullptr ? keyedContent->BoundsInCanvas() : Rect{};
        screen.Click({keyedBox.x + 20.0F, keyedBox.y + keyedBox.height - style.list.padding - style.list.rowHeight * 1.5F});
        Check(overlays.IsOpen(keyed) && CountType(screen.canvas.TakeActions(), ActionType::SelectionChanged) == 0,
              "A click on a disabled item chooses nothing and leaves the menu open");
        overlays.CloseAll();
        static_cast<void>(screen.canvas.TakeActions());

        // Home and End stop at the nearest enabled item when the ends are disabled.
        std::vector<PopupMenuItem> ends{{L"Undo", false, L"", false, false}, {L"Save"}, {L"Load"},
                                        {L"Redo", false, L"", false, false}};
        const OverlayId fenced = OpenPopupMenu(overlays, owner, {0, 0}, ends, style);
        const Visual2DNode* fencedContent = overlays.Content(fenced);
        auto* fencedList = fencedContent != nullptr ? fencedContent->GetComponent<PopupListComponent>() : nullptr;
        screen.Key(KeyHome);
        Check(fencedList != nullptr && fencedList->Active() == std::size_t{1}, "Home stops at the first enabled item");
        screen.Key(KeyEnd);
        Check(fencedList != nullptr && fencedList->Active() == std::size_t{2}, "End stops at the last enabled item");
        overlays.CloseAll();

        // A menu at its widest cuts a long item before its key.
        PopupMenuStyle narrow = style;
        narrow.list.maximumWidth = 160.0F;
        std::vector<PopupMenuItem> longer{{L"Open the folder of the pattern file", false, L"Ctrl+O"}};
        const OverlayId cutMenu = OpenPopupMenu(overlays, owner, {0, 0}, longer, narrow);
        screen.canvas.Update(0.0);
        const Visual2DNode* label = nullptr;
        const Visual2DNode* key = nullptr;
        for (std::vector<const Visual2DNode*> stack{overlays.Content(cutMenu)}; !stack.empty() && stack.back() != nullptr;)
        {
            const Visual2DNode* node = stack.back();
            stack.pop_back();
            label = node->Name() == "Label" && node->IsVisible() ? node : label;
            key = node->Name() == "Detail" && node->IsVisible() ? node : key;
            for (const auto& child : node->Children())
                stack.push_back(child.get());
        }
        const auto* labelText = label != nullptr ? label->GetComponent<TextVisualComponent>() : nullptr;
        Check(labelText != nullptr && labelText->Text().ends_with(L"\u2026"), "A long item is cut with an ellipsis");
        if (labelText != nullptr && key != nullptr)
        {
            const float keyWidth = EstimateTextWidth(L"Ctrl+O", narrow.list.detail.size, {1.0F, 0.3F, 0.58F});
            const float keyLeft = key->Bounds().x + key->Bounds().width - keyWidth;
            const float textRight = label->Bounds().x + label->Bounds().width;
            Check(textRight <= keyLeft - narrow.list.detailGap + 0.01F, "The item's room ends a gap before its key");
            Check(EstimateTextWidth(labelText->Text(), labelText->FontSize(), {1.0F, 0.3F, 0.58F}) <= label->Bounds().width + 0.01F,
                  "The cut text fits its room");
        }
        overlays.CloseAll();
        static_cast<void>(screen.canvas.TakeActions());

        // Short stress: a hundred opens and closes of a marked menu leave nothing behind.
        const std::size_t before = overlays.OpenCount();
        for (int round = 0; round < 100; ++round)
        {
            static_cast<void>(OpenPopupMenu(overlays, owner, {0, 0}, marked, style));
            screen.canvas.Update(0.0);
            overlays.CloseAll();
        }
        screen.canvas.Update(0.0);
        Check(overlays.OpenCount() == before, "A hundred menus opened and closed leave none open");
        static_cast<void>(screen.canvas.TakeActions());

        const OverlayId orphan = OpenPopupMenu(overlays, owner, {0, 0}, items, style);
        static_cast<void>(screen.canvas.Root().RemoveChild(owner.Id()));
        screen.canvas.Update(0.0);
        Check(!overlays.IsOpen(orphan), "A menu closes when its owner leaves");
    }

    void TestMarquee()
    {
        Visual2DCanvas canvas;
        const std::wstring unicode = L"\U0001F600ABCDEFGH";
        Visual2DNode& label = CreateMarqueeText(canvas.Root(), {0, 0, 100, 30}, unicode);
        auto& marquee = *label.GetComponent<MarqueeTextComponent>();
        marquee.Update(0.0);
        const auto initial = canvas.BuildDrawList();
        const auto* text = std::get_if<TextPacket>(&initial.back().content);
        Check(text != nullptr && text->text->value == unicode && marquee.Offset() == 0.0,
              "Fitting or unmeasured text stays");
        if (text == nullptr)
            return;
        text->measurement->size = Size{180, 20};
        marquee.Update(0.9);
        Check(marquee.Offset() == 0.0, "The text waits a second before it moves");
        marquee.Update(0.4);
        const auto moved = canvas.BuildDrawList();
        const auto* first = std::get_if<TextPacket>(&moved.front().content);
        const auto* second = std::get_if<TextPacket>(&moved.back().content);
        const bool shared = first != nullptr && second != nullptr && first->text == second->text;
        Check(moved.size() == 2 && shared && first->textOffset.x < 0.0F && second->textOffset.x > 0.0F,
              "Wide text moves left and a shared second copy follows");
        Check(shared && first->text->value == unicode, "Scrolling keeps the Unicode text whole");
        label.SetSize({300, 30});
        marquee.Update(0.0);
        const auto resized = canvas.BuildDrawList();
        Check(resized.size() == 1 && marquee.Offset() == 0.0 && label.ClipRect().has_value(),
              "Text that fits after a resize stops");
        marquee.SetText(L"Short");
        marquee.Update(0.0);
        const auto after = canvas.BuildDrawList();
        const auto* replaced = std::get_if<TextPacket>(&after.back().content);
        Check(replaced != nullptr && replaced->text->value == L"Short", "New text replaces the old");
        Visual2DNode& bare = CreatePanel(canvas.Root(), {}, "Bare");
        bare.AddComponent<MarqueeTextComponent>(L"x", MarqueeStyle{-1.0}).Update(1.0);
        Check(true, "A marquee without text or with a bad pace does nothing harmful");
    }

    void TestWrap()
    {
        Check(WrapText(L"aaa bbb ccc", 10.0F, 42.0F) == L"aaa bbb\nccc", "Latin breaks after a space");
        Check(WrapText(L"\u3042\u3044\u3046\u3048\u304A", 10.0F, 25.0F) == L"\u3042\u3044\n\u3046\u3048\n\u304A",
              "Kana breaks after any character");
        Check(WrapText(L"\uAC00\uB098\uB2E4 \uB77C\uB9C8\uBC14", 10.0F, 45.0F) == L"\uAC00\uB098\uB2E4\n\uB77C\uB9C8\uBC14",
              "Hangul words stay whole");
        Check(WrapText(L"ab\ncd", 10.0F, 100.0F) == L"ab\ncd", "Breaks in the text stay");
        Check(WrapText(L"abcdefgh", 10.0F, 25.0F) == L"abcd\nefgh", "A word wider than a line breaks inside it");
        // A surrogate pair is one character: one width, never split by a forced break.
        Check(EstimateTextWidth(L"\U0001F600", 10.0F) == 10.0F, "An emoji is one wide character");
        const std::wstring emojiWord = WrapText(L"ab\U0001F600\U0001F600\U0001F600cd", 10.0F, 25.0F);
        bool pairsWhole = true;
        for (std::size_t index = 0; index < emojiWord.size(); ++index)
        {
            const bool high = emojiWord[index] >= 0xD800 && emojiWord[index] <= 0xDBFF;
            const bool next = index + 1 < emojiWord.size();
            const bool paired = next && emojiWord[index + 1] >= 0xDC00 && emojiWord[index + 1] <= 0xDFFF;
            pairsWhole = pairsWhole && (!high || paired);
        }
        Check(pairsWhole && emojiWord.find(L'\n') != std::wstring::npos,
              "A long word with emoji breaks between characters");
        Check(EstimateTextWidth(L"a \uAC00", 10.0F) == 6.0F + 3.0F + 10.0F, "Widths are estimated per glyph");
        // Lone halves count as one wide character each, like a pair; a pair after a lone high half is still one.
        const std::wstring lone{static_cast<wchar_t>(0xD83D), L'a', static_cast<wchar_t>(0xDE00)};
        Check(EstimateTextWidth(lone, 10.0F) == 10.0F + 6.0F + 10.0F, "Lone surrogates are one wide character each");
        const std::wstring highThenPair{static_cast<wchar_t>(0xD83D), static_cast<wchar_t>(0xD83D),
                                        static_cast<wchar_t>(0xDE00)};
        Check(EstimateTextWidth(highThenPair, 10.0F) == 20.0F, "A lone high half then a pair are two characters");
        // Shortening: whole when it fits, else whole characters and an ellipsis within the width.
        Check(ShortenText(L"abc", 10.0F, 18.0F) == L"abc", "Text that fits stays whole");
        const std::wstring cut = ShortenText(L"abcdefgh", 10.0F, 34.0F);
        Check(cut == L"abcd\u2026" && EstimateTextWidth(cut, 10.0F) <= 34.0F, "Long text keeps what fits and an ellipsis");
        Check(ShortenText(L"ab cdef", 10.0F, 25.0F) == L"ab\u2026", "A space before the ellipsis goes");
        Check(ShortenText(L"\U0001F600\U0001F600", 10.0F, 15.0F) == L"\u2026", "A pair is never cut in half");
    }

    // A pointer at rest costs no search, and the hint still follows its control. Only what comes under the pointer needs
    // the hit test.
    void TestTooltipLooksOnlyAfterChanges()
    {
        Screen screen;
        Tooltip tip(screen.canvas, Timed());
        Visual2DNode& card = CreateButton(screen.canvas.Root(), {-200, 0, 300, 60}, L"", "Card");
        Visual2DNode& title = CreateLabel(card, {20, 30, 200, 20}, L"Title", "Title");
        Visual2DNode& alpha = CreateButton(screen.canvas.Root(), {200, 0, 80, 30}, L"A", "Alpha");
        tip.SetLine(title, Hint(L"Title - Alias"));
        tip.Set(alpha, Hint(L"Alpha"));
        const Point overTitle{-150, 40}, belowTitle{-150, 10};

        // On a control without a hint (the card below its title).
        Rest(screen, tip, 0.1, belowTitle);
        const Rect titleBounds{20, 30, 200, 20};
        title.SetBounds({20, 0, 200, 20});
        Rest(screen, tip, 5.0, belowTitle);
        Check(!tip.IsShown(), "Over a control without a hint the pointer at rest looks for none");
        screen.pointer.InvalidateHitTest();
        Rest(screen, tip, 0.6, belowTitle);
        Check(tip.ShownTarget() == title.Id(), "A line moved under the pointer shows its hint after the hit test");
        title.SetBounds(titleBounds);

        // While it waits.
        Rest(screen, tip, 1.0, std::nullopt);
        Rest(screen, tip, 0.1, overTitle);
        title.SetBounds({20, 32, 200, 20});
        Rest(screen, tip, 0.41, overTitle);
        Check(tip.ShownTarget() == title.Id(), "A line that moves under the pointer keeps its hint's wait");
        title.SetBounds({20, 5, 200, 20});
        Rest(screen, tip, 0.0, overTitle);
        Check(!tip.IsShown(), "A line that moves away from the pointer takes its hint at once");
        title.SetBounds(titleBounds);
        screen.pointer.InvalidateHitTest();
        Rest(screen, tip, 1.0, overTitle);
        title.SetVisible(false);
        Rest(screen, tip, 0.0, overTitle);
        Check(!tip.IsShown(), "A line hidden under the pointer takes its hint at once");
        title.SetVisible(true);
        title.SetBounds(titleBounds);

        // While it shows.
        Rest(screen, tip, 1.0, std::nullopt);
        Rest(screen, tip, 0.6, alpha);
        const Point overAlpha = CenterOf(alpha);
        const Rect placed = tip.PlateBounds().value_or(Rect{});
        alpha.SetBounds({200, 10, 80, 30});
        Rest(screen, tip, 0.0, overAlpha);
        Check(tip.PlateBounds().value_or(Rect{}).y == placed.y + 10.0F, "A shown hint follows its control at once");
        alpha.SetBounds({200, 100, 80, 30});
        screen.pointer.InvalidateHitTest();
        Rest(screen, tip, 0.0, overAlpha);
        Check(!tip.IsShown(), "A control scrolled away from the pointer takes its hint with it");

        // Hints given, changed and taken away under a pointer at rest, and a cover that comes and goes.
        const Point overCard{50, 10};
        Rest(screen, tip, 1.0, overCard);
        tip.Set(card, Hint(L"Card"));
        Rest(screen, tip, 0.0, overCard);
        Rest(screen, tip, 0.5, overCard);
        Check(tip.ShownTarget() == card.Id(), "A hint given under the pointer shows after its time");
        tip.Set(card, {});
        Rest(screen, tip, 0.0, overCard);
        Check(!tip.IsShown(), "A hint taken away closes");
        tip.Set(card, Hint(L"Card"));
        Rest(screen, tip, 1.0, overCard, {}, false);
        Check(!tip.IsShown(), "A covered control shows no hint");
        Rest(screen, tip, 0.4, overCard);
        const bool waits = !tip.IsShown();
        Rest(screen, tip, 0.11, overCard);
        Check(waits && tip.IsShown(), "Uncovered, the hint waits its full time again");

        // The control removed while its hint waits and while it shows, without a word to the router.
        Rest(screen, tip, 1.0, std::nullopt);
        Visual2DNode& gone = CreateButton(screen.canvas.Root(), {200, -200, 80, 30}, L"", "Gone");
        tip.Set(gone, Hint(L"Gone"));
        const Point overGone = CenterOf(gone);
        Rest(screen, tip, 0.4, overGone);
        static_cast<void>(screen.canvas.Root().RemoveChild(gone.Id()));
        Rest(screen, tip, 1.0, overGone);
        Check(!tip.IsShown(), "A control removed while its hint waits shows none");
        Visual2DNode& next = CreateButton(screen.canvas.Root(), {200, -200, 80, 30}, L"", "Next");
        tip.Set(next, Hint(L"Next"));
        screen.pointer.InvalidateHitTest();
        Rest(screen, tip, 0.6, overGone);
        const bool shown = tip.ShownTarget() == next.Id();
        static_cast<void>(screen.canvas.Root().RemoveChild(next.Id()));
        Rest(screen, tip, 0.0, overGone);
        Check(shown && !tip.IsShown(), "A control removed under its shown hint closes it");
    }

    // The node's receiver: a button's own, or a new one.
    [[nodiscard]] PointerReceiverComponent& ReceiverOf(Visual2DNode& node)
    {
        auto* receiver = node.GetComponent<PointerReceiverComponent>();
        return receiver != nullptr ? *receiver : node.AddComponent<PointerReceiverComponent>();
    }

    // What the pointer's stays told, in order.
    struct Dwells
    {
        std::vector<NodeId> told;

        // A node that hears its stays; seconds as SetDwellSeconds takes them.
        PointerReceiverComponent& Listen(Visual2DNode& node, const std::optional<double> seconds)
        {
            PointerReceiverComponent& receiver = ReceiverOf(node);
            receiver.SetHandler(
                [this](Visual2DNode& owner, const PointerEvent& event, std::vector<Action>&) {
                    if (event.Type() == PointerEventType::Dwell)
                        told.push_back(owner.Id());
                });
            receiver.SetDwellSeconds(seconds);
            return receiver;
        }
        // What was told since the last call.
        [[nodiscard]] std::vector<NodeId> Take()
        {
            return std::exchange(told, {});
        }
    };

    // A component of its own with a time, beside a node's PointerReceiverComponent (a node has one of each type).
    class SecondListener final : public Visual2DComponent
    {
    public:
        SecondListener(Dwells& dwells, const double seconds) : dwells_(dwells), seconds_(seconds)
        {
        }
        void OnPointerDwell(const PointerEvent&, std::vector<Action>&) override
        {
            dwells_.told.push_back(Owner().Id());
        }
        [[nodiscard]] std::optional<double> DwellSeconds() const noexcept override
        {
            return seconds_;
        }

    private:
        Dwells& dwells_;
        double seconds_;
    };

    void Stay(Screen& screen, const double seconds, const std::optional<Point> at)
    {
        PointerInput pointer;
        pointer.available = at.has_value();
        pointer.position = at.value_or(Point{});
        pointer.elapsedSeconds = seconds;
        screen.pointer.Process(screen.canvas, pointer);
    }

    // Times: the boundary, once per stay, parents and children at their own times, and the times that mean at once.
    void TestDwellTimes()
    {
        Dwells dwells;
        Screen screen;
        Visual2DNode& bar = CreateButton(screen.canvas.Root(), {-200, -100, 200, 200}, L"", "Bar");
        Visual2DNode& one = CreateButton(bar, {0, 100, 200, 100}, L"", "One");
        Visual2DNode& two = CreateButton(bar, {0, 0, 200, 100}, L"", "Two");
        static_cast<void>(dwells.Listen(bar, 0.25));
        PointerReceiverComponent& receiver = dwells.Listen(one, 0.5);
        const Point overOne = CenterOf(one), overTwo = CenterOf(two), outside{300, 0};
        using Told = std::vector<NodeId>;

        Stay(screen, 0.0, overOne);
        Stay(screen, 0.249, overOne);
        Check(dwells.Take().empty(), "Before its time a stay tells nothing");
        Stay(screen, 0.002, overOne);
        Check(dwells.Take() == Told{bar.Id()}, "At its time the parent hears the stay, the child not yet");
        Stay(screen, 0.25, overOne);
        Check(dwells.Take() == Told{one.Id()}, "The child hears the stay at its own time");
        for (int update = 0; update < 100; ++update)
            Stay(screen, 1.0, overOne);
        Check(dwells.Take().empty(), "A stay is told once however long it lasts");
        Stay(screen, 0.0, outside);
        Stay(screen, 0.0, overOne);
        Stay(screen, 10.0, overOne);
        Check(dwells.Take() == Told{one.Id(), bar.Id()}, "After a long frame each hears once, the inner one first");

        // Moving from child to child keeps the parent's stay and starts the child's.
        Stay(screen, 0.0, outside);
        Stay(screen, 0.0, overOne);
        Stay(screen, 0.2, overOne);
        Stay(screen, 0.04, overTwo);
        Stay(screen, 0.02, Point{overTwo.x + 5.0F, overTwo.y});
        Check(dwells.Take() == Told{bar.Id()}, "The parent's stay goes on from child to child");
        Stay(screen, 0.0, overOne);
        Stay(screen, 0.49, overOne);
        const bool early = !dwells.Take().empty();
        Stay(screen, 0.02, overOne);
        Check(!early && dwells.Take() == Told{one.Id()}, "The child's stay starts again when the pointer comes back");

        // Outside the window and back.
        Stay(screen, 0.0, std::nullopt);
        Stay(screen, 5.0, std::nullopt);
        Stay(screen, 0.0, overOne);
        Stay(screen, 0.3, overOne);
        Check(dwells.Take() == Told{bar.Id()}, "The time outside the window does not count");

        // At once: 0, below zero and not a number. Never: no time.
        for (const double at : {0.0, -1.0, std::numeric_limits<double>::quiet_NaN()})
        {
            Stay(screen, 0.0, outside);
            receiver.SetDwellSeconds(at);
            Stay(screen, 0.0, overOne);
            Check(dwells.Take() == Told{one.Id()}, "A time of 0 or less is reached as the pointer arrives");
            Stay(screen, 0.0, overOne);
            Check(dwells.Take().empty(), "and is told once");
        }
        receiver.SetDwellSeconds(std::nullopt);
        Stay(screen, 0.0, outside);
        Stay(screen, 100.0, overOne);
        Check(dwells.Take() == Told{bar.Id()}, "A node without a time hears nothing");

        // Two components of one node, each at its own time.
        static_cast<void>(dwells.Listen(two, 0.1));
        two.AddComponent<SecondListener>(dwells, 0.2);
        Stay(screen, 0.0, outside);
        Stay(screen, 0.0, overTwo);
        Stay(screen, 0.15, overTwo);
        Check(dwells.Take() == Told{two.Id()}, "The first component of a node hears its time");
        Stay(screen, 0.06, overTwo);
        Check(dwells.Take() == Told{two.Id()}, "The second component of the node hears its own time");

        // A caller that gives no time.
        Stay(screen, 0.0, outside);
        dwells.told.clear();
        for (int update = 0; update < 1000; ++update)
            screen.Pointer(overOne, false, false, false);
        Check(dwells.Take().empty(), "Without elapsed time nothing is told");
    }

    // The time changed while the pointer stays.
    void TestDwellTimeChanges()
    {
        Dwells dwells;
        Screen screen;
        Visual2DNode& node = CreateButton(screen.canvas.Root(), {-50, -50, 100, 100}, L"", "Node");
        PointerReceiverComponent& receiver = dwells.Listen(node, 1.0);
        const Point over = CenterOf(node);
        Stay(screen, 0.0, over);
        Stay(screen, 0.5, over);
        receiver.SetDwellSeconds(0.4);
        screen.pointer.InvalidateHitTest();
        Stay(screen, 0.0, over);
        Check(dwells.Take().size() == 1, "A shorter time that the stay already reached is told at the hit test");
        receiver.SetDwellSeconds(0.2);
        screen.pointer.InvalidateHitTest();
        Stay(screen, 0.1, over);
        Check(dwells.Take().empty(), "A still shorter one is not told again");
        receiver.SetDwellSeconds(0.8);
        screen.pointer.InvalidateHitTest();
        Stay(screen, 0.1, over);
        const bool early = !dwells.Take().empty();
        Stay(screen, 0.11, over);
        Check(!early && dwells.Take().size() == 1, "A later time is told when the same stay reaches it");
        receiver.SetDwellSeconds(std::nullopt);
        screen.pointer.InvalidateHitTest();
        Stay(screen, 5.0, over);
        receiver.SetDwellSeconds(0.3);
        screen.pointer.InvalidateHitTest();
        Stay(screen, 0.1, over);
        Stay(screen, 0.1, over);
        const bool anew = dwells.Take().empty();
        Stay(screen, 0.11, over);
        Check(anew && dwells.Take().size() == 1, "A time given after none starts a new stay");
    }

    // The node goes, hides, is disabled, scrolls away or is covered during the stay; presses and wheel turns.
    void TestDwellInterruptions()
    {
        Dwells dwells;
        Screen screen;
        // A panel that takes no pointer itself: only its node does.
        Visual2DNode& panel = CreatePanel(screen.canvas.Root(), {-200, -200, 400, 400}, "Panel");
        Visual2DNode& node = CreateButton(panel, {150, 150, 100, 100}, L"", "Node");
        static_cast<void>(dwells.Listen(node, 0.3));
        static_cast<void>(dwells.Listen(panel, 0.3));
        const Point over = CenterOf(node);
        // Whether the node and the panel around it both hear; one without the other fails.
        const auto told = [&](const double seconds) {
            Stay(screen, seconds, over);
            const std::size_t heard = dwells.Take().size();
            Check(heard != 1, "The node and the panel around it hear the same stay");
            return heard == 2;
        };
        const auto arrive = [&] {
            Stay(screen, 0.0, Point{600, 300});
            Stay(screen, 0.0, over);
            Stay(screen, 0.2, over);
            dwells.told.clear();
        };
        for (Visual2DNode* const turned : {&node, &panel})
        {
            for (const bool hides : {true, false})
            {
                const auto set = [&](const bool on) {
                    hides ? turned->SetVisible(on) : turned->SetEnabled(on);
                };
                arrive();
                set(false);
                Check(!told(1.0), "A node hidden or disabled under the pointer hears no stay");
                set(true);
                screen.pointer.InvalidateHitTest();
                static_cast<void>(told(0.0));
                Check(!told(0.29) && told(0.02), "Shown again it hears a whole new stay");
            }
        }
        arrive();
        node.SetPosition({600.0F, 0.0F});
        screen.pointer.InvalidateHitTest();
        Check(!told(1.0), "A node scrolled away from the pointer hears no stay");
        node.SetPosition({150.0F, 150.0F});

        arrive();
        const OverlayId cover = screen.canvas.Overlays().Open(
            panel.Id(), std::make_unique<Visual2DNode>(screen.canvas.Root().NodeIds(), "Cover"), {});
        Visual2DNode& scrim = CreateButton(*screen.canvas.Overlays().Content(cover), {-640, -360, 1280, 720}, L"", "Scrim");
        screen.pointer.InvalidateHitTest();
        Check(!told(1.0) && screen.pointer.HoveredNode() == scrim.Id(), "A covered node hears no stay");
        static_cast<void>(screen.canvas.Overlays().Close(cover));
        screen.canvas.Update(0.0);
        screen.pointer.InvalidateHitTest();
        static_cast<void>(told(0.0));
        Check(!told(0.29) && told(0.02), "Uncovered it hears a whole new stay");

        // A press, its release and a wheel turn keep the stay: the pointer did not leave.
        arrive();
        screen.Click(over);
        PointerInput wheel;
        wheel.position = over;
        wheel.wheelDelta = 1.0F;
        screen.pointer.Process(screen.canvas, wheel);
        Check(told(0.11), "A click and a wheel turn do not start the stay again");

        arrive();
        screen.pointer.Reset(screen.canvas);
        Check(!told(0.29) && told(0.02), "A Reset starts the stay again");

        arrive();
        static_cast<void>(panel.RemoveChild(node.Id()));
        Check(!told(1.0), "A node removed during its stay hears nothing");
        Check(!screen.pointer.HoveredNode().has_value() || screen.canvas.FindNode(*screen.pointer.HoveredNode()) == nullptr,
              "and is found no more");
    }

    // Handlers that remove their node or its parent, open an overlay, hide, or reset the router.
    void TestDwellHandlers()
    {
        for (int kind = 0; kind < 5; ++kind)
        {
            Dwells dwells;
            Screen screen;
            Visual2DNode& root = screen.canvas.Root();
            Visual2DNode& panel = CreateButton(root, {-200, -200, 400, 400}, L"", "Panel");
            Visual2DNode& node = CreateButton(panel, {150, 150, 100, 100}, L"", "Node");
            static_cast<void>(dwells.Listen(panel, 0.1));
            const NodeId panelId = panel.Id(), nodeId = node.Id();
            const Point over = CenterOf(node);
            int calls = 0;
            const auto act = [&](Visual2DNode& owner, const PointerEvent& event, std::vector<Action>&) {
                if (event.Type() != PointerEventType::Dwell)
                    return;
                ++calls;
                if (kind == 0)
                    static_cast<void>(panel.RemoveChild(owner.Id()));
                else if (kind == 1)
                    static_cast<void>(root.RemoveChild(panelId));
                else if (kind == 2)
                    static_cast<void>(event.overlays->Open(
                        owner.Id(), std::make_unique<Visual2DNode>(root.NodeIds(), "Popup"), {}));
                else if (kind == 3)
                    panel.SetVisible(false);
                else
                    screen.pointer.Reset(screen.canvas);
            };
            ReceiverOf(node).SetHandler(act);
            ReceiverOf(node).SetDwellSeconds(0.1);
            Stay(screen, 0.0, over);
            Stay(screen, 0.2, over);
            const std::size_t panelCalls = dwells.Take().size();
            Check(calls == 1 && panelCalls == (kind == 2 ? 1U : 0U),
                  "A handler may remove, hide, open or reset; only a node still under the pointer hears after it");
            Check((screen.canvas.FindNode(nodeId) == nullptr) == (kind < 2), "A removed node is gone after the Process");
            screen.canvas.Update(0.0);
            Stay(screen, 0.05, over);
            Check(calls == 1, "and nothing is told twice");
        }
    }

    // Short stress: the deepest chain of listeners, many arrivals, and a pointer at rest over a large tree.
    void TestDwellStress()
    {
        using Clock = std::chrono::steady_clock;
        const auto milliseconds = [](const Clock::time_point since) {
            return std::chrono::duration<double, std::milli>(Clock::now() - since).count();
        };
        constexpr std::size_t Depth = 100;
        constexpr int Arrivals = 2000, Updates = 100000, Crowd = 20000;
        Dwells dwells;
        Screen screen;
        Visual2DNode* node = &CreateButton(screen.canvas.Root(), {-50, -50, 100, 100}, L"", "Level");
        static_cast<void>(dwells.Listen(*node, 0.1));
        for (std::size_t level = 1; level < Depth; ++level)
        {
            node = &CreateButton(*node, {0, 0, 100, 100}, L"", "Level");
            static_cast<void>(dwells.Listen(*node, 0.1));
        }
        const auto arrivals = Clock::now();
        bool all = true;
        for (int arrival = 0; arrival < Arrivals; ++arrival)
        {
            Stay(screen, 0.0, Point{300, 0});
            Stay(screen, 0.0, Point{0, 0});
            Stay(screen, 0.2, Point{0, 0});
            all = all && dwells.Take().size() == Depth;
        }
        Check(all, "Every one of a hundred nested listeners hears every stay once");
        const double arrivalMs = milliseconds(arrivals);

        Tooltip tip(screen.canvas, Timed());
        for (int index = 0; index < Crowd; ++index)
            static_cast<void>(CreateSprite(screen.canvas.Root(), {300, 300, 1, 1}, {}, "Crowd"));
        Visual2DNode& hinted = CreateButton(screen.canvas.Root(), {-300, 0, 80, 30}, L"", "Hinted");
        tip.Set(hinted, Hint(L"Hinted"));
        Rest(screen, tip, 0.0, hinted);
        Rest(screen, tip, 0.6, hinted);
        const Point over = CenterOf(hinted);
        const auto still = Clock::now();
        for (int update = 0; update < Updates; ++update)
            Rest(screen, tip, 0.00001, over);
        const double stillMs = milliseconds(still);
        // Against searches of the same tree on this PC and build: one in every Update would take far longer.
        constexpr int Searches = 200;
        constexpr double SmallShare = 0.1;
        const auto searches = Clock::now();
        bool found = true;
        for (int search = 0; search < Searches; ++search)
            found = found && screen.canvas.FindNode(hinted.Id()) != nullptr;
        const double searchMs = milliseconds(searches) / Searches * Updates;
        Check(found && tip.IsShown() && stillMs < searchMs * SmallShare, "A pointer at rest searches no tree");
        std::cout << "Dwell stress: " << Arrivals << " arrivals over " << Depth << " listeners " << arrivalMs << " ms, "
                  << Updates << " Updates at rest over " << Crowd << " nodes " << stillMs << " ms (a search in each: " << searchMs << " ms)" << std::endl;
    }

    // Short stress: a thousand hinted controls registered and removed, and many shows.
    void TestStress()
    {
        using Clock = std::chrono::steady_clock;
        Screen screen;
        Tooltip tip(screen.canvas, Timed());
        std::vector<NodeId> nodes;
        for (int index = 0; index < 1000; ++index)
        {
            const Rect bounds{-600.0F + static_cast<float>(index % 100) * 12.0F,
                              -300.0F + static_cast<float>(index / 100) * 50.0F, 10.0F, 10.0F};
            nodes.push_back(CreateButton(screen.canvas.Root(), bounds, L"", "Hinted").Id());
        }
        const auto start = Clock::now();
        for (const NodeId id : nodes)
            tip.Set(*screen.canvas.FindNode(id), Hint(L"Hint"));
        for (std::size_t index = 0; index < nodes.size(); ++index)
        {
            Rest(screen, tip, 0.0, std::nullopt);
            Rest(screen, tip, 0.6, *screen.canvas.FindNode(nodes[index]));
        }
        const bool shown = tip.IsShown() && screen.canvas.Overlays().OpenCount() == 1;
        for (const NodeId id : nodes)
            tip.Set(*screen.canvas.FindNode(id), {});
        const double ms = std::chrono::duration<double, std::milli>(Clock::now() - start).count();
        Check(shown && tip.HintCount() == 0 && !tip.IsShown() && screen.canvas.Overlays().OpenCount() == 0,
              "A thousand hints register, show one at a time and leave nothing behind");
        std::cout << "Hint stress: 1,000 hints registered, shown and removed " << ms << " ms" << std::endl;
    }
}

int TestVisual2DHints()
{
    failures = 0;
    TestTooltipTiming();
    TestTooltipPlacement();
    TestTooltipLines();
    TestTooltipBands();
    TestTooltipLooksOnlyAfterChanges();
    TestDwellTimes();
    TestDwellTimeChanges();
    TestDwellInterruptions();
    TestDwellHandlers();
    TestDwellStress();
    TestPopupMenu();
    TestMarquee();
    TestWrap();
    TestStress();
    if (failures == 0)
        std::cout << "Visual2D hints: tooltip, dwell, popup menu, marquee, text wrap and stress passed." << std::endl;
    return failures;
}
