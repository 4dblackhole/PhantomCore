#include "Visual2DButtonTests.h"
#include "PhantomCore.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <iostream>
#include <limits>
#include <string>
#include <string_view>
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

    // A Canvas with its routers, driven one Update at a time.
    struct Screen
    {
        Visual2DCanvas canvas;
        Visual2DInputRouter pointer;
        Visual2DKeyboardRouter keyboard;

        void Pointer(const Point at, const bool down, const bool pressed, const bool released, const float wheel = 0.0F)
        {
            PointerInput input;
            input.position = at;
            input.leftButtonDown = down;
            input.leftButtonPressed = pressed;
            input.leftButtonReleased = released;
            input.wheelDelta = wheel;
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
        void Keys(const std::vector<TextInputEvent>& events)
        {
            const KeyboardCanvas entry{&canvas, &pointer, {}};
            static_cast<void>(keyboard.Process({&entry, 1}, {events, nullptr}));
            canvas.Update(0.0);
        }
    };

    // Press, leave, release outside, come back; a disabled button; slanted ends and an icon.
    void TestButton()
    {
        Screen screen;
        ButtonStyle style;
        style.frame = ControlFill::Solid({0.2F, 0.2F, 0.2F, 1.0F});
        style.frame.states.hovered = {0.3F, 0.3F, 0.3F, 1.0F};
        style.frame.states.pressed = {0.1F, 0.1F, 0.1F, 1.0F};
        style.text.color = {1.0F, 0.0F, 0.0F, 1.0F};
        Visual2DNode& button = CreateButton(screen.canvas.Root(), {-100, 0, 200, 40}, L"Go", style, "Go");
        auto& look = *button.GetComponent<ButtonStyleComponent>();
        const Point inside = CenterOf(button), outside{inside.x + 400.0F, inside.y};
        screen.Pointer(inside, false, false, false);
        Check(look.PaintedState() == ControlState::Hovered, "The pointer over a button shows the hover look");
        screen.Pointer(inside, true, true, false);
        screen.Pointer(outside, true, false, false);
        Check(look.PaintedState() == ControlState::Pressed, "A held button keeps the pressed look outside it");
        screen.Pointer(outside, false, false, true);
        Check(CountType(screen.canvas.TakeActions(), ActionType::Clicked) == 0, "A release outside is not a click");
        screen.Pointer(inside, false, false, false);
        Check(look.PaintedState() == ControlState::Hovered && screen.canvas.TakeActions().empty(),
              "Coming back over it shows hover and reports nothing");
        screen.Click(inside);
        Check(CountType(screen.canvas.TakeActions(), ActionType::Clicked) == 1, "A press and release over it is a click");

        button.SetEnabled(false);
        screen.canvas.Update(0.0);
        screen.Click(inside);
        Check(look.PaintedState() == ControlState::Disabled && CountType(screen.canvas.TakeActions(), ActionType::Clicked) == 0,
              "A disabled button shows its look and takes no click");
        button.SetEnabled(true);

        // An icon is one part; a frame is the node's own Sprite (no parts), its shape an image in slices.
        ButtonStyle iconed = style;
        iconed.icon = ImageHandle{3};
        Visual2DNode& primary = CreateButton(screen.canvas.Root(), {-100, -100, 160, 40}, L"Apply", iconed, "Primary");
        std::size_t parts = 0;
        for (const auto& child : primary.Children())
            parts += child->Name().starts_with("Button.") ? 1 : 0;
        Check(parts == 1, "A button with an icon has one part, the icon");
        Visual2DNode& unsized = CreateButton(screen.canvas.Root(), {}, L"Later", iconed, "Unsized");
        Check(unsized.Children().empty(), "A button without a size builds no parts yet");
        unsized.SetSize({120, 36});
        screen.canvas.Update(0.0);
        Check(unsized.Children().size() == 1, "Its parts come once it has a size");
        Visual2DNode& sizeless = CreateButton(screen.canvas.Root(), {}, L"", style, "Sizeless");
        ButtonStyle recoloured = style;
        recoloured.frame = ControlFill::Solid({0.0F, 0.5F, 1.0F, 1.0F});
        sizeless.GetComponent<ButtonStyleComponent>()->SetStyle(recoloured);
        screen.canvas.Update(0.0);
        Check(sizeless.GetComponent<SpriteVisualComponent>()->Style().normal.green == 0.5F,
              "A new style reaches the frame of a button without a size at the next update");
        primary.GetComponent<TextVisualComponent>()->SetText(L"적용");
        screen.canvas.Update(0.0);
        Check(primary.GetComponent<TextVisualComponent>()->Text() == L"적용", "A button takes a new text");
    }

    // The image packets of one image in a draw list, in order.
    [[nodiscard]] std::vector<const DrawPacket*> ImagePackets(const std::vector<DrawPacket>& packets, const std::uint64_t image)
    {
        std::vector<const DrawPacket*> found;
        for (const DrawPacket& packet : packets)
        {
            const auto* drawn = std::get_if<ImagePacket>(&packet.content);
            if (drawn != nullptr && drawn->image.value == image)
                found.push_back(&packet);
        }
        return found;
    }

    [[nodiscard]] bool Near(const float left, const float right) noexcept
    {
        return std::abs(left - right) < 0.01F;
    }

    // A sprite's duotone: its image packets carry the two colours and the tint; a sprite has none unless asked, and
    // a colour fill has no image to recolour.
    void TestDuotone()
    {
        Screen screen;
        constexpr Color Tint{1.0F, 0.8F, 0.0F, 0.5F};
        constexpr ImageDuotone Two{{1.0F, 0.7F, 0.2F, 1.0F}, {0.1F, 0.2F, 0.3F, 0.9F}, 0.25F, 0.75F, 0.5F};
        auto& sprite = *CreateSprite(screen.canvas.Root(), {0, 0, 96, 32}, ImageHandle{12}, "Shape")
                            .GetComponent<SpriteVisualComponent>();
        sprite.SetTint(Tint);
        screen.canvas.Update(0.0);
        std::vector<DrawPacket> drawn = screen.canvas.BuildDrawList();
        auto images = ImagePackets(drawn, 12);
        Check(!sprite.Duotone() && images.size() == 1 && !std::get<ImagePacket>(images[0]->content).duotone,
              "A sprite draws its image's own colours unless asked");
        const ImageDuotone unset{};
        Check(unset.darkLevel == 0.0F && unset.lightLevel == 1.0F && unset.opaqueAlpha == 1.0F,
              "A duotone maps the whole range and keeps the image's alpha unless told otherwise");
        sprite.SetDuotone(Two);
        drawn = screen.canvas.BuildDrawList();
        images = ImagePackets(drawn, 12);
        const auto same = [&Two](const DrawPacket* packet) {
            const auto& duotone = std::get<ImagePacket>(packet->content).duotone;
            if (!duotone)
                return false;
            const bool colours = duotone->dark.green == Two.dark.green && duotone->light.alpha == Two.light.alpha;
            const bool levels = duotone->darkLevel == Two.darkLevel && duotone->lightLevel == Two.lightLevel;
            return colours && levels && duotone->opaqueAlpha == Two.opaqueAlpha;
        };
        Check(sprite.Duotone().has_value() && images.size() == 1 && same(images[0]),
              "A duotone sprite's image packet carries the two colours and the levels");
        Check(Near(images[0]->color.green, 0.8F) && Near(images[0]->color.alpha, 0.5F),
              "A duotone sprite's image packet still carries the tint");
        sprite.SetSlices({8.0F, 8.0F, {48.0F, 32.0F}});
        drawn = screen.canvas.BuildDrawList();
        images = ImagePackets(drawn, 12);
        Check(images.size() == 3 && std::ranges::all_of(images, same), "Every slice of a sliced duotone sprite carries it");
        const std::size_t before = DrawPrimitiveCount(drawn);
        auto& fill = *CreateSprite(screen.canvas.Root(), {0, 40, 96, 32}, {}, "Fill").GetComponent<SpriteVisualComponent>();
        fill.SetTint(Tint);
        fill.SetDuotone(Two);
        screen.canvas.Update(0.0);
        drawn = screen.canvas.BuildDrawList();
        Check(DrawPrimitiveCount(drawn) == before + 1 && ImagePackets(drawn, 12).size() == 3,
              "A colour fill without an image is still drawn as a fill");
        sprite.SetDuotone(std::nullopt);
        drawn = screen.canvas.BuildDrawList();
        images = ImagePackets(drawn, 12);
        Check(!sprite.Duotone() && std::ranges::none_of(images, same), "Taking the duotone away draws the image again");
    }

    // A frame image in slices: the ends keep their shape at the drawn height and only the middle stretches.
    void TestSlices()
    {
        Screen screen;
        ButtonStyle style;
        style.frame.states = StateColors::Solid({1.0F, 1.0F, 1.0F, 1.0F});
        style.frame.states.hovered = {0.5F, 0.5F, 1.0F, 1.0F};
        style.frame.states.normalImage = ImageHandle{11};
        style.frame.slices = {48.0F, 48.0F, {144.0F, 128.0F}};
        style.underline = ControlFill::Solid({0.0F, 0.0F, 1.0F, 1.0F});
        style.underline.states.hovered = {1.0F, 0.0F, 0.0F, 1.0F};
        style.underlineHeight = 2.0F;
        Visual2DNode& wide = CreateButton(screen.canvas.Root(), {-300, 0, 200, 64}, L"Back", style, "Wide");
        screen.canvas.Update(0.0);
        std::vector<DrawPacket> drawn = screen.canvas.BuildDrawList();
        auto slices = ImagePackets(drawn, 11);
        Check(slices.size() == 3, "A sliced frame draws three image packets");
        if (slices.size() == 3)
        {
            Check(Near(slices[0]->bounds.width, 24.0F) && Near(slices[1]->bounds.width, 152.0F) &&
                      Near(slices[2]->bounds.width, 24.0F) && Near(slices[1]->bounds.x, slices[0]->bounds.x + 24.0F),
                  "At half the image's height the ends are half as wide and the middle takes the rest");
            const auto uv = [](const DrawPacket* packet) { return std::get<ImagePacket>(packet->content); };
            Check(Near(uv(slices[0]).uvOffset.x, 0.0F) && Near(uv(slices[0]).uvScale.x, 1.0F / 3.0F) &&
                      Near(uv(slices[1]).uvOffset.x, 1.0F / 3.0F) && Near(uv(slices[2]).uvOffset.x, 2.0F / 3.0F) &&
                      Near(uv(slices[2]).uvScale.x, 1.0F / 3.0F),
                  "Each slice takes its share of the image");
        }
        wide.SetBounds({-300, 0, 120, 32});
        screen.canvas.Update(0.0);
        drawn = screen.canvas.BuildDrawList();
        slices = ImagePackets(drawn, 11);
        Check(slices.size() == 3 && Near(slices[0]->bounds.width, 12.0F) && Near(slices[1]->bounds.width, 96.0F),
              "A lower button keeps the ends' angle: they narrow with the height");
        wide.SetBounds({-300, 0, 30, 64});
        screen.canvas.Update(0.0);
        drawn = screen.canvas.BuildDrawList();
        slices = ImagePackets(drawn, 11);
        Check(slices.size() == 2 && Near(slices[0]->bounds.width, 15.0F) && Near(slices[1]->bounds.width, 15.0F),
              "A button narrower than both ends shrinks them alike and leaves the middle out");
        wide.SetBounds({-300, 0, 200, 64});
        screen.Pointer(CenterOf(wide), false, false, false);
        drawn = screen.canvas.BuildDrawList();
        slices = ImagePackets(drawn, 11);
        Check(slices.size() == 3 && Near(slices[0]->color.blue, 1.0F) && Near(slices[0]->color.red, 0.5F),
              "A state without its own image draws the normal image in the state's colour");
        const Visual2DNode* line = nullptr;
        for (const auto& child : wide.Children())
            line = child->Name() == "Button.Underline" ? child.get() : line;
        Check(line != nullptr && line->GetComponent<SpriteVisualComponent>()->Style().normal.red == 1.0F,
              "The underline shows the button's state (hovered red)");
        screen.Pointer({600.0F, 300.0F}, false, false, false);

        // Ends that cover the whole image (a 12-pixel rail with 6-pixel ends, a 96-pixel button with 48-pixel ends)
        // shrink alike until one pixel of the image is left for the middle: the three slices never overlap.
        const auto fitted = [&](const ImageSlices cut, const Rect bounds, const std::uint64_t image) {
            ButtonStyle covered;
            covered.frame.states = StateColors::Solid({1.0F, 1.0F, 1.0F, 1.0F});
            covered.frame.states.normalImage = ImageHandle{image};
            covered.frame.slices = cut;
            static_cast<void>(CreateButton(screen.canvas.Root(), bounds, L"", covered, "Covered"));
            screen.canvas.Update(0.0);
            const std::vector<DrawPacket> list = screen.canvas.BuildDrawList();
            const auto parts = ImagePackets(list, image);
            Check(parts.size() == 3, "Covering ends still leave a middle slice");
            if (parts.size() != 3)
                return;
            const auto uv = [](const DrawPacket* packet) { return std::get<ImagePacket>(packet->content); };
            const float width = cut.source.width;
            const float end = (width - ImageSlices::MiddlePixels) / 2.0F;
            Check(Near(uv(parts[0]).uvScale.x, end / width) && Near(uv(parts[1]).uvOffset.x, end / width),
                  "The ends shrink to leave the middle pixel");
            Check(Near(uv(parts[1]).uvScale.x, 1.0F / width) && Near(uv(parts[2]).uvOffset.x, (end + 1.0F) / width),
                  "The middle reads only its pixel and the right end starts after it");
            Check(Near(parts[0]->bounds.width, end * bounds.height / cut.source.height), "The drawn end follows the fitted end");
        };
        fitted({6.0F, 6.0F, {12.0F, 12.0F}}, {0, 200, 120, 12}, 12);
        fitted({48.0F, 48.0F, {96.0F, 128.0F}}, {0, 260, 160, 40}, 13);
        Check(ImageSlices{6.0F, 6.0F, {1.0F, 12.0F}}.Fitted().left == 0.0F, "An image one pixel wide has no ends");

        ButtonStyle plain;
        plain.frame = ControlFill::Solid({0.0F, 1.0F, 0.0F, 1.0F});
        static_cast<void>(CreateButton(screen.canvas.Root(), {0, 0, 100, 40}, L"Box", plain, "Plain"));
        screen.canvas.Update(0.0);
        std::size_t green = 0;
        for (const DrawPacket& packet : screen.canvas.BuildDrawList())
            green += std::holds_alternative<RectanglePacket>(packet.content) && packet.color.green == 1.0F ? 1 : 0;
        Check(green == 1, "A frame without an image is one coloured rectangle");
    }

    void TestSwitch()
    {
        Screen screen;
        Visual2DNode& node = CreateSwitch(screen.canvas.Root(), {0, 0, 40, 24});
        auto& toggle = *node.GetComponent<SwitchComponent>();
        screen.Click(CenterOf(node));
        auto actions = screen.canvas.TakeActions();
        Check(toggle.IsOn() && actions.size() == 1 && actions.front().Type() == ActionType::ValueCommitted &&
                  actions.front().Value() == 1.0F,
              "A click turns the switch on and reports it");
        screen.Click(CenterOf(node));
        actions = screen.canvas.TakeActions();
        Check(!toggle.IsOn() && actions.size() == 1 && actions.front().Value() == 0.0F, "A second click turns it off");
        toggle.SetOn(true);
        Check(toggle.IsOn() && screen.canvas.TakeActions().empty(), "SetOn reports nothing");
        node.SetEnabled(false);
        screen.Click(CenterOf(node));
        Check(toggle.IsOn() && screen.canvas.TakeActions().empty(), "A disabled switch takes no click");
        const auto child = [](const Visual2DNode& parent, const std::string_view name) -> const Visual2DNode* {
            for (const auto& part : parent.Children())
            {
                if (part->Name() == name)
                    return part.get();
            }
            return nullptr;
        };
        const Visual2DNode* plainTrack = child(node, "Switch.Track");
        const bool filled = plainTrack != nullptr && plainTrack->Bounds().width == 40.0F;
        Check(filled && plainTrack->Bounds().height == 24.0F, "Without a caption the track fills the switch");
        Check(child(node, "Switch.Caption") == nullptr, "A switch without a caption makes no caption node");

        // A caption before the track: the whole row is the switch, so a click on the caption turns it over too.
        SwitchStyle captioned;
        captioned.trackSize = {44.0F, 24.0F};
        captioned.disabledAlpha = 0.5F;
        Visual2DNode& row = CreateSwitch(screen.canvas.Root(), {0, -100, 200, 40}, false, captioned, "Row");
        auto& rowSwitch = *row.GetComponent<SwitchComponent>();
        rowSwitch.SetCaption(L"Metronome");
        const Visual2DNode* track = child(row, "Switch.Track");
        const Visual2DNode* caption = child(row, "Switch.Caption");
        Check(track != nullptr && caption != nullptr, "A captioned switch has its track and caption");
        if (track == nullptr || caption == nullptr)
            return;
        const Rect trackBounds = track->Bounds();
        Check(trackBounds.x == 156.0F && trackBounds.y == 8.0F, "The track lies at the row's right end, centred");
        Check(trackBounds.width == 44.0F && trackBounds.height == 24.0F, "The track keeps its size");
        const auto* text = caption->GetComponent<TextVisualComponent>();
        Check(caption->Bounds().width == 156.0F && text->Text() == L"Metronome" && rowSwitch.Caption() == L"Metronome",
              "The caption fills the row before the track");
        const Rect rowBounds = row.BoundsInCanvas();
        screen.Click({rowBounds.x + 20.0F, rowBounds.y + rowBounds.height * 0.5F});
        actions = screen.canvas.TakeActions();
        Check(rowSwitch.IsOn() && actions.size() == 1 && actions.front().source == row.Id(),
              "A click on the caption turns the switch over and reports it from the switch");
        screen.Click(CenterOf(*track));
        Check(!rowSwitch.IsOn() && screen.canvas.TakeActions().size() == 1, "A click on the track still turns it over");
        row.SetEnabled(false);
        screen.canvas.Update(0.0);
        Check(text->TextColor().alpha == captioned.caption.color.alpha * 0.5F, "A disabled switch dims its caption");
        rowSwitch.SetCaption(L"Click");
        Check(text->Text() == L"Click", "SetCaption shows the new caption");

        // The track first and the caption after it, a gap apart; a disabled caption in a colour of its own.
        SwitchStyle trailing = captioned;
        trailing.captionAfterTrack = true;
        trailing.captionGap = 12.0F;
        trailing.disabledCaption = Color{0.25F, 0.5F, 0.75F, 1.0F};
        Visual2DNode& after = CreateSwitch(screen.canvas.Root(), {0, -200, 200, 40}, false, trailing, "After");
        auto& afterSwitch = *after.GetComponent<SwitchComponent>();
        afterSwitch.SetCaption(L"Notes");
        const Visual2DNode* afterTrack = child(after, "Switch.Track");
        const Visual2DNode* afterCaption = child(after, "Switch.Caption");
        Check(afterTrack != nullptr && afterCaption != nullptr, "A trailing caption has its track and caption");
        if (afterTrack == nullptr || afterCaption == nullptr)
            return;
        Check(afterTrack->Bounds().x == 0.0F && afterCaption->Bounds().x == 56.0F, "The track leads, the caption follows");
        Check(afterCaption->Bounds().width == 144.0F, "The caption takes the rest of the row past the gap");
        const Rect afterBounds = after.BoundsInCanvas();
        screen.Click({afterBounds.x + afterBounds.width - 10.0F, afterBounds.y + afterBounds.height * 0.5F});
        Check(afterSwitch.IsOn(), "A click on the trailing caption turns the switch over");
        after.SetEnabled(false);
        screen.canvas.Update(0.0);
        const Color shown = afterCaption->GetComponent<TextVisualComponent>()->TextColor();
        Check(shown.red == 0.25F && shown.blue == 0.75F, "A disabled caption takes its own colour when one is given");
    }

    void TestTabs()
    {
        Screen screen;
        TabStyle style;
        style.gap = 8.0F;
        Visual2DNode& node = CreateTabGroup(screen.canvas.Root(), {0, 0, 100, 28},
                                            {{L"A", 40.0F}, {L"B", 40.0F}, {L"C", 40.0F}, {L"D", 40.0F}}, style);
        auto& tabs = *node.GetComponent<TabGroupComponent>();
        tabs.SetChosen(0);
        screen.canvas.Update(0.0);
        Visual2DNode* second = tabs.TabNode(1);
        Check(second != nullptr, "The group has its tabs");
        if (second == nullptr)
            return;
        screen.Click(CenterOf(*second));
        auto actions = screen.canvas.TakeActions();
        Check(tabs.Chosen() == 1u && actions.size() == 1 && actions.front().SelectedIndex() == 1u,
              "A click on another tab chooses it and reports it");
        screen.Click(CenterOf(*tabs.TabNode(1)));
        Check(screen.canvas.TakeActions().empty(), "A click on the chosen tab reports nothing");

        auto& view = *node.GetComponent<ScrollViewComponent>();
        Check(view.IsScrollable() && view.MaximumOffset() == 4 * 40.0F + 3 * 8.0F - 100.0F,
              "Tabs past the group's width scroll");
        screen.Pointer(CenterOf(node), false, false, false, -1.0F);
        Check(view.Offset() > 0.0F, "The wheel over the tabs scrolls them");

        tabs.SetTabs({{L"A", 30.0F}, {L"B", 30.0F}});
        screen.canvas.Update(0.0);
        Check(tabs.Chosen() == 1u && !view.IsScrollable() && tabs.TabNode(2) == nullptr,
              "Fewer tabs keep a chosen tab that still exists and stop scrolling");
        tabs.SetTabs({{L"A", 30.0F}});
        Check(!tabs.Chosen().has_value(), "A chosen tab that no longer exists is no longer chosen");

        // A segmented row: the chosen tab filled, the others framed; a tab that cannot be chosen.
        TabStyle segmented;
        segmented.gap = 4.0F;
        segmented.background = StateColors::Solid({1.0F, 1.0F, 1.0F, 1.0F});
        segmented.chosenBackground = StateColors::Solid({0.0F, 0.0F, 1.0F, 1.0F});
        segmented.border = {0.5F, 0.5F, 0.5F, 1.0F};
        segmented.borderThickness = 1.0F;
        segmented.disabledText = {0.0F, 0.0F, 0.0F, 0.3F};
        Visual2DNode& row = CreateTabGroup(screen.canvas.Root(), {0, -200, 200, 30},
                                           {{L"On", 60.0F}, {L"Off", 60.0F}, {L"Locked", 60.0F, false}}, segmented);
        auto& choice = *row.GetComponent<TabGroupComponent>();
        choice.SetChosen(0);
        screen.canvas.Update(0.0);
        const auto fillOf = [&](const std::size_t index) {
            return choice.TabNode(index)->GetComponent<SpriteVisualComponent>()->Style().normal;
        };
        const auto bordered = [&](const std::size_t index) {
            for (const auto& child : choice.TabNode(index)->Children())
            {
                if (child->Name() == "Border")
                    return child->IsVisible();
            }
            return false;
        };
        Check(fillOf(0).blue == 1.0F && fillOf(0).red == 0.0F && fillOf(1).red == 1.0F,
              "The chosen tab takes the chosen background, the others the background");
        Check(!bordered(0) && bordered(1), "The tabs that are not chosen are framed");
        std::size_t edges = 0;
        for (const DrawPacket& packet : screen.canvas.BuildDrawList())
            edges += std::holds_alternative<RectanglePacket>(packet.content) && packet.color.red == 0.5F ? 1 : 0;
        Check(edges == 8, "Two framed tabs draw four lines each");
        screen.Click(CenterOf(*choice.TabNode(2)));
        Check(choice.Chosen() == 0u && screen.canvas.TakeActions().empty(), "A disabled tab takes no click");
        Check(choice.TabNode(2)->GetComponent<TextVisualComponent>()->TextColor().alpha == 0.3F,
              "A disabled tab shows the disabled text");
        screen.Click(CenterOf(*choice.TabNode(1)));
        screen.canvas.Update(0.0);
        Check(choice.Chosen() == 1u && fillOf(1).blue == 1.0F && fillOf(0).red == 1.0F && bordered(0) && !bordered(1),
              "Choosing another tab moves the fill and the frame");
    }

    void TestSlider()
    {
        Screen screen;
        SliderStyle style;
        style.valueWidth = 48.0F;
        style.valueSuffix = L"%";
        Visual2DNode& node = CreateSlider(screen.canvas.Root(), {0, 0, 156, 30}, {0.0F, 100.0F, 10.0F}, 50.0F, style);
        auto& slider = *node.GetComponent<SliderComponent>();
        screen.canvas.Update(0.0);
        Visual2DNode* value = nullptr;
        for (const auto& child : node.Children())
            value = child->Name() == "Slider.Value" ? child.get() : value;
        Check(value != nullptr && value->GetComponent<TextVisualComponent>()->Text() == L"50%",
              "The value is written after the track");
        // The track is 100 wide (156 - 8 - 48) with a 10 wide knob: x = 5 + 0.9 * value.
        const Rect track = node.BoundsInCanvas();
        const auto at = [&](const float x) { return Point{track.x + x, track.y + 15.0F}; };
        screen.Pointer(at(5.0F), true, true, false);
        screen.Pointer(at(32.0F), true, false, false);
        screen.Pointer(at(68.0F), true, false, false);
        auto actions = screen.canvas.TakeActions();
        Check(slider.IsDragging() && slider.Value() == 70.0F && CountType(actions, ActionType::ValueChanged) == 3 &&
                  CountType(actions, ActionType::ValueCommitted) == 0,
              "A drag reports each new value, rounded to the step, and commits nothing yet");
        screen.Pointer(at(300.0F), true, false, false);
        Check(slider.Value() == 100.0F, "A drag past the end stops at the range's end");
        screen.Pointer(at(-200.0F), true, false, false);
        Check(slider.Value() == 0.0F, "A drag past the start stops at its start");
        screen.Pointer(at(-200.0F), false, false, true);
        actions = screen.canvas.TakeActions();
        Check(!slider.IsDragging() && CountType(actions, ActionType::ValueCommitted) == 1 && actions.back().Value() == 0.0F,
              "The release commits once");
        Check(screen.canvas.TakeActions().empty(), "Nothing more comes after the release");
        screen.Pointer(at(140.0F), true, true, false);
        Check(slider.Value() == 0.0F && !slider.IsDragging(), "A press on the value after the track does nothing");
        screen.Pointer(at(140.0F), false, false, true);

        static_cast<void>(screen.canvas.TakeActions());
        screen.Pointer(at(50.0F), true, true, false);
        screen.Pointer(at(77.0F), true, false, false);
        screen.pointer.Reset(screen.canvas);
        screen.canvas.Update(0.0);
        actions = screen.canvas.TakeActions();
        Check(slider.Value() == 0.0F && !slider.IsDragging() && CountType(actions, ActionType::ValueCommitted) == 0,
              "A drag cut off (the window lost the pointer) puts the value back and commits nothing");
        slider.SetValue(33.0F);
        Check(slider.Value() == 30.0F && screen.canvas.TakeActions().empty(), "SetValue rounds to the step silently");

        // A range that is no whole number of steps still reaches its end.
        slider.SetRange({0.0F, 10.0F, 3.0F});
        slider.SetValue(10.0F);
        const bool end = slider.Value() == 10.0F;
        slider.SetValue(8.0F);
        Check(end && slider.Value() == 9.0F, "The ends are reachable; inside, values round to the step");
        slider.SetRange({0.0F, 100.0F, 10.0F});

        // The rail, the fill and the knob: colours or images, in the slider's state.
        SliderStyle pictured = style;
        pictured.rail.states.normalImage = ImageHandle{21};
        pictured.rail.slices = {6.0F, 6.0F, {13.0F, 12.0F}};
        pictured.knob = ControlFill::Solid({1.0F, 1.0F, 1.0F, 1.0F});
        pictured.knob.states.pressed = {1.0F, 1.0F, 0.0F, 1.0F};
        pictured.knob.states.normalImage = ImageHandle{22};
        pictured.knob.slices = {4.0F, 4.0F, {16.0F, 52.0F}};
        pictured.knobSize = {};
        Visual2DNode& drawn = CreateSlider(screen.canvas.Root(), {0, -150, 156, 40}, {0.0F, 100.0F, 0.0F}, 0.0F, pictured);
        screen.canvas.Update(0.0);
        const auto partOf = [&drawn](const char* name) -> Visual2DNode* {
            for (const auto& child : drawn.Children())
            {
                if (child->Name() == name)
                    return child.get();
            }
            return nullptr;
        };
        Visual2DNode* knob = partOf("Slider.Knob");
        Visual2DNode* fill = partOf("Slider.Fill");
        Check(knob != nullptr && knob->NodeSize().width == 16.0F && knob->NodeSize().height == 52.0F,
              "A knob without a size takes its image's own size");
        Check(knob != nullptr && !knob->GetComponent<SpriteVisualComponent>()->Slices().Sliced(),
              "A knob is drawn whole, never in slices");
        // Only a zero axis takes the image's size; without an image size it takes the default.
        const auto knobOf = [&screen](const SliderStyle& look) {
            Visual2DNode& made = CreateSlider(screen.canvas.Root(), {0, -250, 156, 40}, {0.0F, 100.0F, 0.0F}, 0.0F, look);
            screen.canvas.Update(0.0);
            Size size{};
            for (const auto& child : made.Children())
                size = child->Name() == "Slider.Knob" ? child->NodeSize() : size;
            return size;
        };
        SliderStyle tall = pictured;
        tall.rail = style.rail; // Only the drawn slider's rail uses image 21 (counted below).
        tall.knobSize = {30.0F, 0.0F};
        const Size half = knobOf(tall);
        Check(half.width == 30.0F && half.height == 52.0F, "A zero height takes the image's height, the width stays");
        SliderStyle bare = style;
        bare.knobSize = {};
        const Size fallback = knobOf(bare);
        Check(fallback.width == SliderStyle::DefaultKnobSize.width && fallback.height == SliderStyle::DefaultKnobSize.height,
              "Without a size or an image size the knob takes the default size");
        Check(fill != nullptr && !fill->IsVisible(), "At the minimum there is no fill");
        const std::vector<DrawPacket> railDrawn = screen.canvas.BuildDrawList();
        Check(ImagePackets(railDrawn, 21).size() == 3, "A rail image is drawn in slices");
        auto& drawnSlider = *drawn.GetComponent<SliderComponent>();
        drawnSlider.SetValue(100.0F);
        Check(fill != nullptr && fill->IsVisible() && fill->NodeSize().width == 100.0F - 8.0F,
              "At the maximum the fill reaches the knob's middle");
        const Rect drawnTrack = drawn.BoundsInCanvas();
        screen.Pointer({drawnTrack.x + 40.0F, drawnTrack.y + 20.0F}, true, true, false);
        Check(knob != nullptr && knob->GetComponent<SpriteVisualComponent>()->Style().normal.blue == 0.0F,
              "While dragged the parts show the pressed look");
        screen.Pointer({drawnTrack.x + 40.0F, drawnTrack.y + 20.0F}, false, false, true);
        static_cast<void>(screen.canvas.TakeActions());

        // Hiding a parent ends the drag of a slider inside it at once.
        Visual2DNode& panel = CreatePanel(screen.canvas.Root(), {0, 100, 200, 40}, "Panel");
        Visual2DNode& inner = CreateSlider(panel, {0, 0, 156, 30}, {0.0F, 100.0F, 10.0F}, 20.0F, style);
        auto& innerSlider = *inner.GetComponent<SliderComponent>();
        const Rect innerTrack = inner.BoundsInCanvas();
        static_cast<void>(screen.canvas.TakeActions());
        screen.Pointer({innerTrack.x + 23.0F, innerTrack.y + 15.0F}, true, true, false);
        screen.Pointer({innerTrack.x + 86.0F, innerTrack.y + 15.0F}, true, false, false);
        panel.SetVisible(false);
        Visual2DNode* innerValue = nullptr;
        for (const auto& child : inner.Children())
            innerValue = child->Name() == "Slider.Value" ? child.get() : innerValue;
        const bool shownBack = innerValue != nullptr && innerValue->GetComponent<TextVisualComponent>()->Text() == L"20%";
        const bool back = innerSlider.Value() == 20.0F && !innerSlider.IsDragging() && shownBack;
        screen.Pointer({innerTrack.x + 86.0F, innerTrack.y + 15.0F}, false, false, true);
        Check(back && CountType(screen.canvas.TakeActions(), ActionType::ValueCommitted) == 0,
              "Hiding a parent puts a dragged value back at once and nothing is committed");
        panel.SetVisible(true);
        screen.Pointer({innerTrack.x + 23.0F, innerTrack.y + 15.0F}, true, true, false);
        screen.Pointer({innerTrack.x + 86.0F, innerTrack.y + 15.0F}, true, false, false);
        screen.canvas.Root().EndPresses();
        Check(innerSlider.Value() == 20.0F && !innerSlider.IsDragging(), "EndPresses ends every drag below it");
        screen.Pointer({innerTrack.x + 86.0F, innerTrack.y + 15.0F}, false, false, true);
        static_cast<void>(screen.canvas.TakeActions());
    }

    TextInputEvent Key(const std::uint16_t virtualKey, const bool control = false)
    {
        return TextInputEvent{TextInputEvent::EditKey{virtualKey, control, false, false}};
    }
    TextInputEvent Typed(const char32_t character)
    {
        return TextInputEvent{TextInputEvent::Character{character}};
    }
    // The value of the first ValueCommitted, or NaN without one.
    double CommittedValue(const std::vector<Action>& actions)
    {
        const auto found = std::ranges::find_if(actions, [](const Action& action) {
            return action.Type() == ActionType::ValueCommitted;
        });
        constexpr double none = std::numeric_limits<double>::quiet_NaN();
        return found != actions.end() ? found->Value().value_or(none) : none;
    }

    // A whole-number box: below the threshold a press is a click that opens it for typing; past it a drag moves the
    // value a step per pixelsPerStep within the range. A drag cut off or escaped puts the value back.
    void TestNumberBoxWholeNumbers()
    {
        Screen screen;
        NumberBoxStyle style;
        style.pixelsPerStep = 1.0F;
        Visual2DNode& node = CreateNumberBox(screen.canvas.Root(), {0, 0, 120, 30}, {-50, 50, 1, 0}, 10, style, "Offset");
        auto& box = *node.GetComponent<NumberBoxComponent>();
        Check(box.Text() == L"10" && box.Value() == 10.0, "A whole-number box shows its value without a point");
        const Point start = CenterOf(node);
        screen.Pointer(start, true, true, false);
        screen.Pointer({start.x + 3.0F, start.y}, true, false, false);
        screen.Pointer({start.x + 3.0F, start.y}, false, false, true);
        Check(box.Value() == 10.0 && box.IsEditing() && CountType(screen.canvas.TakeActions(), ActionType::ValueCommitted) == 0,
              "A press that hardly moves is a click: the box takes the keyboard for typing");
        screen.keyboard.Blur();
        static_cast<void>(screen.canvas.TakeActions());

        screen.Pointer(start, true, true, false);
        screen.Pointer({start.x + 20.0F, start.y}, true, false, false);
        Check(box.IsDragging() && box.Value() == 30.0 && box.Text() == L"30", "A drag right adds a step per pixelsPerStep");
        screen.Pointer({start.x + 200.0F, start.y}, true, false, false);
        Check(box.Value() == 50.0, "The value stops at the range's top");
        screen.Pointer({start.x + 200.0F, start.y}, false, false, true);
        auto actions = screen.canvas.TakeActions();
        Check(CountType(actions, ActionType::ValueChanged) == 2 && CountType(actions, ActionType::ValueCommitted) == 1 &&
                  CommittedValue(actions) == 50.0,
              "The drag reports its changes and commits once at the release");
        screen.Keys({});
        Check(!box.IsEditing(), "After a drag the box gives the keyboard up");

        screen.Pointer(start, true, true, false);
        screen.Pointer({start.x - 300.0F, start.y}, true, false, false);
        Check(box.Value() == -50.0, "The value stops at the range's bottom");
        screen.pointer.Reset(screen.canvas);
        screen.canvas.Update(0.0);
        Check(box.Value() == 50.0 && box.Text() == L"50" && CountType(screen.canvas.TakeActions(), ActionType::ValueCommitted) == 0,
              "A drag cut off puts the value back and commits nothing");

        constexpr std::uint16_t KeyEscape = 0x1B;
        screen.Pointer(start, true, true, false);
        screen.Pointer({start.x - 20.0F, start.y}, true, false, false);
        screen.Keys({Key(KeyEscape)});
        const bool reverted = box.Value() == 50.0 && !box.IsDragging() && !box.IsEditing();
        screen.Pointer({start.x - 20.0F, start.y}, false, false, true);
        Check(reverted && CountType(screen.canvas.TakeActions(), ActionType::ValueCommitted) == 0,
              "Escape in a drag puts the value back and the release commits nothing");

        // Hiding a parent in a drag puts the value back at once, before any Update.
        Visual2DNode& panel = CreatePanel(screen.canvas.Root(), {0, 100, 200, 40}, "Box");
        Visual2DNode& inner = CreateNumberBox(panel, {0, 0, 120, 30}, {-50, 50, 1, 0}, 5, style, "Inner");
        auto& innerBox = *inner.GetComponent<NumberBoxComponent>();
        const Point innerStart = CenterOf(inner);
        screen.Pointer(innerStart, true, true, false);
        screen.Pointer({innerStart.x + 20.0F, innerStart.y}, true, false, false);
        panel.SetVisible(false);
        Check(innerBox.Value() == 5.0 && innerBox.Text() == L"5" && !innerBox.IsDragging(),
              "Hiding a parent puts the value back at once");
        panel.SetVisible(true);
        screen.Pointer({innerStart.x + 20.0F, innerStart.y}, false, false, true);
        Check(CountType(screen.canvas.TakeActions(), ActionType::ValueCommitted) == 0, "and nothing is committed");

        // A whole number far past float precision arrives exact.
        innerBox.SetRange({0, 4000000000.0, 1000000.0, 0});
        innerBox.SetValue(1);
        screen.Pointer(innerStart, true, true, false);
        screen.Pointer({innerStart.x + 30.0F, innerStart.y}, true, false, false);
        screen.Pointer({innerStart.x + 30.0F, innerStart.y}, false, false, true);
        Check(CommittedValue(screen.canvas.TakeActions()) == 30000001.0, "A whole number arrives exact");

        // Typed text in a whole-number box: a point rounds, a sign is kept, and the range keeps the number.
        const auto type = [&](const std::u32string_view text) {
            std::vector<TextInputEvent> events{Key(0x41, true)};
            for (const char32_t character : text)
                events.push_back(Typed(character));
            screen.Keys(events);
        };
        constexpr std::uint16_t KeyReturn = 0x0D;
        screen.Click(start);
        type(U"1.5");
        screen.Keys({Key(KeyReturn)});
        Check(box.Value() == 2.0 && box.Text() == L"2", "A whole-number box rounds a typed 1.5 to 2");
        screen.Keys({});
        screen.Click(start);
        type(U"-70");
        screen.Keys({Key(KeyReturn)});
        Check(box.Value() == -50.0, "A typed number past the bottom is kept at it");
        screen.Keys({});
        box.SetValue(-5);
        static_cast<void>(screen.canvas.TakeActions());

        // A drag cut off while a number is typed puts the value and the typed text back: Enter then takes the text.
        screen.Click(start);
        type(U"40");
        screen.Pointer(start, true, true, false);
        screen.Pointer({start.x + 10.0F, start.y}, true, false, false);
        Check(box.IsDragging() && box.Value() == 50.0, "The drag moves from the typed number");
        screen.pointer.Reset(screen.canvas);
        screen.canvas.Update(0.0);
        Check(box.Value() == -5.0 && box.Text() == L"40" && box.IsEditing() &&
                  CountType(screen.canvas.TakeActions(), ActionType::ValueCommitted) == 0,
              "A cut-off drag puts the value back and keeps the typed text, committing nothing");
        screen.Keys({Key(KeyReturn)});
        Check(box.Value() == 40.0 && CommittedValue(screen.canvas.TakeActions()) == 40.0,
              "Enter then takes the typed text and commits it");
        screen.Keys({});
        // Escape in such a drag drops the typed text too.
        screen.Click(start);
        type(U"30");
        screen.Pointer(start, true, true, false);
        screen.Pointer({start.x + 10.0F, start.y}, true, false, false);
        screen.Keys({Key(KeyEscape)});
        screen.Pointer({start.x + 10.0F, start.y}, false, false, true);
        Check(box.Value() == 40.0 && box.Text() == L"40" && !box.IsEditing() &&
                  CountType(screen.canvas.TakeActions(), ActionType::ValueCommitted) == 0,
              "Escape in a drag drops the drag and the typed text");
        // Enter in a drag cancels the drag and takes the text typed before it.
        screen.Click(start);
        type(U"20");
        screen.Pointer(start, true, true, false);
        screen.Pointer({start.x + 10.0F, start.y}, true, false, false);
        screen.Keys({Key(KeyReturn)});
        screen.Pointer({start.x + 10.0F, start.y}, false, false, true);
        const auto entered = screen.canvas.TakeActions();
        Check(box.Value() == 20.0 && CountType(entered, ActionType::ValueCommitted) == 1 && CommittedValue(entered) == 20.0,
              "Enter in a drag cancels it and commits the text typed before it");
        screen.Keys({});
        box.SetValue(50);

        // A disabled box takes no drag and no typing.
        node.SetEnabled(false);
        screen.Pointer(start, true, true, false);
        screen.Pointer({start.x + 20.0F, start.y}, true, false, false);
        screen.Pointer({start.x + 20.0F, start.y}, false, false, true);
        Check(box.Value() == 50.0 && !box.IsEditing() && screen.canvas.TakeActions().empty(),
              "A disabled box takes no input");
        node.SetEnabled(true);
        screen.Keys({});
        // A disabled box that still has the keyboard leaves the wheel to the list around it.
        screen.Click(start);
        node.SetEnabled(false);
        Check(!box.UsesWheel(), "A disabled box does not take the wheel");
        node.SetEnabled(true);
        screen.keyboard.Blur();
    }

    // A real-number box: the developer's step per tick for a drag, a wheel notch and Up/Down; typed text is kept
    // within the range and rounded to the places; Escape and text that is no number show the value again.
    void TestNumberBoxRealNumbers()
    {
        Screen screen;
        NumberBoxStyle style;
        style.pixelsPerStep = 4.0F;
        const NumberBoxRange speed{0.5, 4.0, 0.05, 2};
        Visual2DNode& node = CreateNumberBox(screen.canvas.Root(), {0, 0, 120, 30}, speed, 1.0, style, "Speed");
        auto& box = *node.GetComponent<NumberBoxComponent>();
        Check(box.Text() == L"1.00", "A real-number box shows its places");
        const Point start = CenterOf(node);
        screen.Pointer(start, true, true, false);
        screen.Pointer({start.x + 40.0F, start.y}, true, false, false);
        screen.Pointer({start.x + 40.0F, start.y}, false, false, true);
        Check(box.Value() == 1.5 && box.Text() == L"1.50" && CommittedValue(screen.canvas.TakeActions()) == 1.5,
              "Ten ticks of 0.05 add 0.50 without drift");
        screen.Keys({});

        // The wheel steps only while the box has the keyboard: elsewhere it is the list's to scroll.
        screen.Pointer(start, false, false, false, 1.0F);
        Check(box.Value() == 1.5 && !node.GetComponent<NumberBoxComponent>()->UsesWheel(),
              "A wheel over a box without the keyboard does not change it");
        screen.Click(start);
        screen.Pointer(start, false, false, false, 1.0F);
        Check(box.Value() == 1.55, "A wheel notch adds a step");
        screen.Pointer(start, false, false, false, -2.0F);
        Check(box.Value() == 1.45, "Two notches down take two steps");
        screen.Pointer(start, false, false, false, 0.5F);
        screen.Pointer(start, false, false, false, 0.5F);
        Check(box.Value() == 1.5, "Half notches add up to a step");
        constexpr std::uint16_t KeyUp = 0x26, KeyDown = 0x28, KeyReturn = 0x0D, KeyEscape = 0x1B;
        screen.Keys({Key(KeyUp), Key(KeyUp)});
        screen.Keys({Key(KeyDown)});
        auto steps = screen.canvas.TakeActions();
        Check(box.Value() == 1.55 && CountType(steps, ActionType::ValueCommitted) == 6,
              "Up and Down step and commit each tick, like each wheel notch");

        // Typing: Enter takes the text within the range and rounded to the places.
        const auto type = [&](const std::u32string_view text) {
            std::vector<TextInputEvent> events{Key(0x41, true)};
            for (const char32_t character : text)
                events.push_back(Typed(character));
            screen.Keys(events);
        };
        type(U"2.346");
        Check(box.Value() == 1.55 && box.Text() == L"2.346", "Typed text waits for Enter");
        screen.Keys({Key(KeyReturn)});
        Check(box.Value() == 2.35 && box.Text() == L"2.35" && CommittedValue(screen.canvas.TakeActions()) == 2.35,
              "Enter rounds the typed number to the places and commits it");
        screen.Keys({});
        Check(!box.IsEditing(), "Enter gives the keyboard up");
        screen.Click(start);
        type(U"9");
        screen.Keys({Key(KeyReturn)});
        Check(box.Value() == 4.0 && box.Text() == L"4.00", "A typed number past the top is kept at it");
        screen.Keys({});
        screen.Click(start);
        type(U"-1");
        Check(box.Text() == L"-1", "'-' is typed in every box");
        screen.Keys({Key(KeyReturn)});
        Check(box.Value() == 0.5, "and a number below the range is kept at its bottom");
        screen.Keys({});
        screen.Click(start);
        type(U"1.005");
        screen.Keys({Key(KeyReturn)});
        Check(box.Value() == 1.01 && box.Text() == L"1.01", "A typed half rounds up although its double is just below it");
        screen.Keys({});
        screen.Click(start);
        type(U"1");
        screen.Keys({Key(KeyReturn)});
        screen.Keys({});
        static_cast<void>(screen.canvas.TakeActions());
        screen.Click(start);
        type(U"1..2");
        screen.Keys({Key(KeyReturn)});
        Check(box.Value() == 1.0 && box.Text() == L"1.00" &&
                  CountType(screen.canvas.TakeActions(), ActionType::ValueCommitted) == 0,
              "Text that is no number shows the value again and commits nothing");
        screen.Keys({});
        screen.Click(start);
        type(U"3");
        screen.Keys({Key(KeyEscape)});
        Check(box.Value() == 1.0 && box.Text() == L"1.00" && !box.IsEditing() &&
                  CountType(screen.canvas.TakeActions(), ActionType::ValueCommitted) == 0,
              "Escape shows the value again, gives the keyboard up and commits nothing");
        screen.Click(start);
        type(U"2.5");
        screen.keyboard.Blur();
        Check(box.Value() == 2.5 && CommittedValue(screen.canvas.TakeActions()) == 2.5,
              "A lost focus takes the typed text like Enter");

        // SetValue and SetRange keep the value within the range and its places, and report nothing.
        box.SetValue(-3.0);
        Check(box.Value() == 0.5 && box.Text() == L"0.50", "SetValue keeps the value at the range's bottom");
        box.SetRange({0, 10, 0.1, 1});
        box.SetValue(2.26);
        Check(box.Value() == 2.3 && box.Text() == L"2.3" && screen.canvas.TakeActions().empty(),
              "SetRange's places round the value and nothing is reported");
    }

    // The caption and the unit stand beside the box and take no press; the text helpers.
    void TestNumberBoxParts()
    {
        Screen screen;
        NumberBoxStyle style;
        style.captionWidth = 60.0F;
        style.boxWidth = 80.0F;
        style.unit = L"ms";
        constexpr Color Normal{0.2F, 0.2F, 0.2F, 1.0F}, Hovered{0.3F, 0.3F, 0.3F, 1.0F}, Focused{0.4F, 0.4F, 0.4F, 1.0F};
        style.frame = ControlFill::Solid(Normal);
        style.frame.states.hovered = Hovered;
        style.frame.states.focused = Focused;
        Visual2DNode& node = CreateNumberBox(screen.canvas.Root(), {0, 0, 200, 30}, {-100, 100, 1, 0}, 0, style, "Row");
        auto& box = *node.GetComponent<NumberBoxComponent>();
        box.SetCaption(L"Offset");
        screen.canvas.Update(0.0);
        const Rect bounds = node.BoundsInCanvas();
        screen.Click({bounds.x + 20.0F, bounds.y + 15.0F});
        Check(!box.IsEditing(), "A press on the caption does not open the box");
        screen.Click({bounds.x + 190.0F, bounds.y + 15.0F});
        Check(!box.IsEditing(), "A press on the unit does not open the box");
        const auto frameColour = [&node] {
            for (const auto& child : node.Children())
                if (child->Name() == "NumberBox.Frame")
                    return child->GetComponent<SpriteVisualComponent>()->Style().normal;
            return Color{};
        };
        const auto same = [](const Color a, const Color b) { return a.red == b.red && a.alpha == b.alpha; };
        Check(same(frameColour(), Normal), "The box's frame shows its normal colour");
        screen.Pointer({bounds.x + 100.0F, bounds.y + 15.0F}, false, false, false);
        Check(same(frameColour(), Hovered), "The pointer over the box shows its hovered frame");
        screen.Click({bounds.x + 100.0F, bounds.y + 15.0F});
        Check(box.IsEditing(), "A press on the box opens it");
        Check(same(frameColour(), Focused), "A box with the keyboard shows its focused frame");
        screen.keyboard.Blur();
        bool caption = false, unit = false;
        for (const auto& child : node.Children())
        {
            const auto* text = child->GetComponent<TextVisualComponent>();
            caption = caption || (child->Name() == "NumberBox.Caption" && text->Text() == L"Offset");
            unit = unit || (child->Name() == "NumberBox.Unit" && text->Text() == L"ms");
        }
        Check(caption && unit, "The caption and the unit show their text");

        Check(FormatNumber(-0.001, 2) == L"0.00" && FormatNumber(12.0, 0) == L"12" && FormatNumber(1.5, 3) == L"1.500",
              "Numbers show their places and never as -0");
        Check(RoundToPlaces(1.005, 2) == 1.01 && RoundToPlaces(-1.005, 2) == -1.01 && RoundToPlaces(9.995, 2) == 10.0,
              "Halves round away from zero by their decimal text");
        Check(RoundToPlaces(0.125, 2) == 0.13 && RoundToPlaces(1.5, 0) == 2.0 && RoundToPlaces(1.004, 2) == 1.0,
              "Below a half rounds down");

        // The range's ends are rounded to the places, and its size stays within NumberBoxRange::Limit.
        box.SetRange({0.123, 1.0, 0.01, 2});
        box.SetValue(0.0);
        Check(box.Value() == 0.12 && box.Text() == L"0.12", "A range end off the places is rounded like the value");
        box.SetRange({-1e20, 1e20, 1.0, 6});
        box.SetValue(1e20);
        Check(box.Value() == 1e9 && box.Text() == L"1000000000.000000",
              "A huge range with 6 places is kept within 1e9 and its text fits");
        box.SetRange({-1e20, 1e20, 1.0, 2});
        box.SetValue(12345678901.12);
        Check(box.Value() == 12345678901.12 && box.Text() == L"12345678901.12",
              "Within the limit a value with places shows as it is");
        box.SetRange({-1e20, 1e20, 1.0, 0});
        box.SetValue(-1e20);
        Check(box.Value() == -1e15, "A whole-number range is kept within 1e15");

        Check(ParseNumber(L"-12.5") == -12.5 && !ParseNumber(L"").has_value() && !ParseNumber(L"1e5").has_value() &&
                  !ParseNumber(L"-").has_value(),
              "Only plain decimal numbers parse");
    }

    // ReleaseFocus and Enter on a plain text field.
    void TestTextFieldFocusRelease()
    {
        Screen screen;
        Visual2DNode& node = CreateTextField(screen.canvas.Root(), {0, 0, 120, 30}, {}, {}, "Field");
        auto& field = *node.GetComponent<TextFieldComponent>();
        const Point start = CenterOf(node);
        screen.Click(start);
        screen.Keys({});
        const bool focused = field.HasKeyboardFocus();
        field.ReleaseFocus();
        screen.Keys({});
        Check(focused && !field.HasKeyboardFocus(), "ReleaseFocus gives the focus up in the next turn");

        // Enter keeps the focus by default; a form's number box gives it up after its TextSubmitted.
        constexpr std::uint16_t KeyReturn = 0x0D;
        const TextInputEvent enter{TextInputEvent::EditKey{KeyReturn, false, false, false}};
        screen.Click(start);
        screen.Keys({enter});
        Check(field.HasKeyboardFocus() && CountType(screen.canvas.TakeActions(), ActionType::TextSubmitted) == 1,
              "Enter submits and keeps typing by default");
        field.SetSubmitReleasesFocus(true);
        screen.Keys({enter});
        Check(!field.HasKeyboardFocus() && CountType(screen.canvas.TakeActions(), ActionType::TextSubmitted) == 1,
              "A field told so gives up the focus after Enter's TextSubmitted");
    }

    // Short stress: many drags and many tab rebuilds stay quick and leave nothing behind.
    void TestStress()
    {
        using Clock = std::chrono::steady_clock;
        Screen screen;
        Visual2DNode& node = CreateSlider(screen.canvas.Root(), {0, 0, 200, 30}, {0.0F, 100.0F, 1.0F}, 0.0F);
        const Rect track = node.BoundsInCanvas();
        const auto sliderStart = Clock::now();
        for (int round = 0; round < 10000; ++round)
        {
            const float x = track.x + static_cast<float>(round % 200);
            screen.Pointer({x, track.y + 15.0F}, true, round % 100 == 0, false);
        }
        screen.Pointer({track.x, track.y + 15.0F}, false, false, true);
        const double sliderMs = std::chrono::duration<double, std::milli>(Clock::now() - sliderStart).count();
        static_cast<void>(screen.canvas.TakeActions());

        Visual2DNode& group = CreateTabGroup(screen.canvas.Root(), {0, 100, 300, 28}, {});
        auto& tabs = *group.GetComponent<TabGroupComponent>();
        const auto tabStart = Clock::now();
        for (int round = 0; round < 1000; ++round)
            tabs.SetTabs(std::vector<Tab>(static_cast<std::size_t>(round % 20), Tab{L"Tab", 40.0F}));
        tabs.SetTabs({});
        const double tabMs = std::chrono::duration<double, std::milli>(Clock::now() - tabStart).count();
        Check(group.GetComponent<ScrollViewComponent>()->Content().Children().empty(), "Rebuilt tabs leave nothing behind");
        std::cout << "Button controls stress: 10,000 slider moves " << sliderMs << " ms, 1,000 tab rebuilds " << tabMs
                  << " ms" << std::endl;
    }
}

int TestVisual2DButtons()
{
    failures = 0;
    TestButton();
    TestDuotone();
    TestSlices();
    TestSwitch();
    TestTabs();
    TestSlider();
    TestNumberBoxWholeNumbers();
    TestNumberBoxRealNumbers();
    TestNumberBoxParts();
    TestTextFieldFocusRelease();
    TestStress();
    if (failures == 0)
        std::cout << "Visual2D buttons: button look, slices, switch, tabs, slider, number box and stress passed." << std::endl;
    return failures;
}
