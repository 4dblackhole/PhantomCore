#include "Visual2D/Visual2DKeyboardRouter.h"

#include <algorithm>
#include <array>
#include <utility>
#include <variant>


namespace PhantomCore
{
namespace
{
    // Shown: the node and every ancestor are visible.
    [[nodiscard]] bool IsShown(const Visual2DNode& node) noexcept
    {
        for (const Visual2DNode* at = &node; at != nullptr; at = at->Parent())
        {
            if (!at->IsVisible())
                return false;
        }
        return true;
    }
}

namespace
{
    // Win32 VK_F1..VK_F24.
    constexpr std::uint16_t FirstFunctionKey = 0x70;
    constexpr std::uint16_t LastFunctionKey = 0x87;
    // Win32 VK_RETURN, VK_ESCAPE, VK_LEFT, VK_UP, VK_RIGHT and VK_DOWN.
    constexpr std::array<std::uint16_t, 6> ScreenKeys{0x0D, 0x1B, 0x25, 0x26, 0x27, 0x28};
}

bool KeyboardResult::Captures(const std::uint16_t virtualKey) const noexcept
{
    const bool functionKey = virtualKey >= FirstFunctionKey && virtualKey <= LastFunctionKey;
    const bool left = leavesScreenKeys && IsScreenKey(virtualKey);
    return captured && !functionKey && !left;
}

bool KeyboardResult::IsScreenKey(const std::uint16_t virtualKey) noexcept
{
    return std::ranges::find(ScreenKeys, virtualKey) != ScreenKeys.end();
}

Visual2DKeyboardRouter::~Visual2DKeyboardRouter()
{
    if (focus_.has_value() && host_ != nullptr)
        host_->Deactivate();
}

KeyboardResult Visual2DKeyboardRouter::Process(const std::span<const KeyboardCanvas> canvases,
                                               const KeyboardInput& input)
{
    CheckFocusedNode();
    const bool focusedAtStart = focus_.has_value();
    for (const KeyboardCanvas& entry : canvases)
    {
        if (focus_.has_value() && entry.canvas == focus_->canvas)
            focus_->screenOrigin = entry.screenOrigin;
    }
    HandlePress(canvases, input.host);
    FocusConfinedContent(canvases, input.host);
    KeyboardResult result{focusedAtStart || focus_.has_value()};
    Deliver(input.events);
    // Asked after the events: a composition among them keeps the keys for the IME.
    result.leavesScreenKeys = FocusLeavesScreenKeys();
    return result;
}

bool Visual2DKeyboardRouter::FocusLeavesScreenKeys() const noexcept
{
    const Visual2DNode* node = focus_.has_value() ? focus_->canvas->FindNode(focus_->node) : nullptr;
    if (node == nullptr)
        return false;
    return std::ranges::any_of(node->components_, [](const auto& component) { return component->LeavesScreenKeys(); });
}

bool Visual2DKeyboardRouter::Focus(Visual2DCanvas& canvas, const NodeId node, ITextInputHost* host,
                                   const Point screenOrigin)
{
    if (Focusable(canvas, node) == nullptr)
        return false;
    MoveFocus({Borrowed<Visual2DCanvas>(canvas), node, screenOrigin}, host);
    return true;
}

void Visual2DKeyboardRouter::Blur()
{
    Release(true);
}

void Visual2DKeyboardRouter::Reset()
{
    Release(false);
}

bool Visual2DKeyboardRouter::HasFocus() const noexcept
{
    return focus_.has_value();
}

std::optional<NodeId> Visual2DKeyboardRouter::FocusedNode() const noexcept
{
    return focus_.has_value() ? std::optional<NodeId>{focus_->node} : std::nullopt;
}

const Visual2DCanvas* Visual2DKeyboardRouter::FocusedCanvas() const noexcept
{
    return focus_.has_value() ? focus_->canvas.Get() : nullptr;
}

// The first Canvas whose press hit a focusable node (or one inside it) gets the focus. A press that hit none
// blurs; the pointer router has already given that press to the control under it.
void Visual2DKeyboardRouter::HandlePress(const std::span<const KeyboardCanvas> canvases, ITextInputHost* host)
{
    bool pressed = false;
    for (const KeyboardCanvas& entry : canvases)
    {
        if (entry.canvas == nullptr || entry.pointer == nullptr || !entry.pointer->PressedInLastProcess())
            continue;
        pressed = true;
        const std::optional<NodeId> hit = entry.pointer->LastPressedNode();
        for (const Visual2DNode* node = hit.has_value() ? entry.canvas->FindNode(*hit) : nullptr; node != nullptr;
             node = node->Parent())
        {
            if (Focusable(*entry.canvas, node->Id()) == nullptr)
                continue;
            const bool same = focus_.has_value() && focus_->canvas == entry.canvas && focus_->node == node->Id();
            if (!same)
                MoveFocus({Borrowed<Visual2DCanvas>(entry.canvas), node->Id(), entry.screenOrigin}, host);
            return;
        }
    }
    if (pressed)
        Release(true);
}

bool Visual2DKeyboardRouter::Composes(const Focused& focused) noexcept
{
    const Visual2DNode* node = focused.canvas != nullptr ? focused.canvas->FindNode(focused.node) : nullptr;
    if (node == nullptr)
        return false;
    return std::ranges::any_of(node->components_, [](const auto& component) { return component->ComposesText(); });
}

void Visual2DKeyboardRouter::FocusConfinedContent(const std::span<const KeyboardCanvas> canvases,
                                                  ITextInputHost* host)
{
    for (const KeyboardCanvas& entry : canvases)
    {
        if (entry.canvas == nullptr)
            continue;
        const bool focusedHere = focus_.has_value() && focus_->canvas == entry.canvas;
        const std::optional<NodeId> scope = entry.canvas->Overlays().KeyboardScope();
        if (focusedHere || !scope.has_value())
            continue;
        if (Focusable(*entry.canvas, *scope) != nullptr)
        {
            MoveFocus({Borrowed<Visual2DCanvas>(entry.canvas), *scope, entry.screenOrigin}, host);
            return;
        }
    }
}

void Visual2DKeyboardRouter::CheckFocusedNode()
{
    if (!focus_.has_value())
        return;
    const Visual2DNode* node = focus_->canvas->FindNode(focus_->node);
    if (node == nullptr)
    {
        // Nothing is left to tell; the composition goes with the node.
        const Focused lost = *focus_;
        focus_.reset();
        if (host_ != nullptr)
            host_->Deactivate();
        host_.Reset();
        Announce(lost, false);
        return;
    }
    if (Focusable(*focus_->canvas, focus_->node) == nullptr)
        Release(false);
}

void Visual2DKeyboardRouter::Deliver(const std::span<const TextInputEvent> events)
{
    if (!focus_.has_value())
        return;
    Visual2DCanvas& canvas = *focus_->canvas;
    const NodeId id = focus_->node;
    // A component may change the tree; removals wait until this scope ends.
    const Visual2DNode::RemovalScope removals(canvas.root_, false);
    KeyboardContext context = MakeContext();
    const bool turned = VisitComponents(canvas, id, [&](Visual2DComponent& component) {
        component.OnKeyboardTurn(context, canvas.actions_);
    });
    NoteOwnCommit(context);
    if (!turned)
        return;
    // A component may give up the focus in its turn too (a number field after a drag set its value).
    if (context.releaseFocus)
    {
        Release(true);
        return;
    }
    for (const TextInputEvent& event : events)
    {
        if (IsLateCommit(event))
            continue;
        const bool delivered = VisitComponents(canvas, id, [&](Visual2DComponent& component) {
            component.OnTextInput(event, context, canvas.actions_);
        });
        NoteOwnCommit(context);
        if (!delivered)
            return;
        if (context.releaseFocus)
        {
            Release(true);
            return;
        }
    }
}

void Visual2DKeyboardRouter::MoveFocus(const Focused& next, ITextInputHost* host)
{
    // The field that leaves keeps its composition as text. The host stays active when the focus moves on.
    if (focus_.has_value())
    {
        const Focused previous = *focus_;
        KeyboardContext context = MakeContext();
        VisitComponents(*previous.canvas, previous.node, [&](Visual2DComponent& component) {
            component.OnKeyboardFocusLost(true, context, previous.canvas->actions_);
        });
        NoteOwnCommit(context);
        Announce(previous, false);
    }
    // A text field takes the IME; another focused node (an open list) gets its keys with the IME off.
    const bool composes = Composes(next);
    const auto activate = [composes](ITextInputHost& target) {
        if (composes)
            target.Activate();
        else
            target.ActivateKeys();
    };
    if (host != host_)
    {
        if (host_ != nullptr && focus_.has_value())
            host_->Deactivate();
        if (host != nullptr)
            activate(*host);
    }
    else if (host != nullptr && (!focus_.has_value() || composes != Composes(*focus_)))
        activate(*host);
    host_ = Borrowed<ITextInputHost>(host);
    focus_ = next;
    KeyboardContext context = MakeContext();
    VisitComponents(*next.canvas, next.node, [&](Visual2DComponent& component) {
        component.OnKeyboardFocusGained(context, next.canvas->actions_);
    });
    Announce(next, true);
}

void Visual2DKeyboardRouter::Release(const bool commitComposition)
{
    if (!focus_.has_value())
        return;
    const Focused lost = *focus_;
    KeyboardContext context = MakeContext();
    VisitComponents(*lost.canvas, lost.node, [&](Visual2DComponent& component) {
        component.OnKeyboardFocusLost(commitComposition, context, lost.canvas->actions_);
    });
    NoteOwnCommit(context);
    focus_.reset();
    if (host_ != nullptr)
        host_->Deactivate();
    host_.Reset();
    Announce(lost, false);
}

void Visual2DKeyboardRouter::NoteOwnCommit(KeyboardContext& context) noexcept
{
    if (std::exchange(context.committedComposition, false))
        dropLateCommit_ = true;
}

bool Visual2DKeyboardRouter::IsLateCommit(const TextInputEvent& event) noexcept
{
    if (const auto* update = std::get_if<TextInputEvent::CompositionUpdate>(&event.kind); update && !update->text.empty())
        dropLateCommit_ = false;
    return dropLateCommit_ && event.Type() == TextInputEventType::CompositionCommit;
}

KeyboardContext Visual2DKeyboardRouter::MakeContext() const noexcept
{
    KeyboardContext context{};
    context.host = host_.Get();
    if (focus_.has_value())
        context.placement = focus_->canvas->ScreenPlacement(focus_->screenOrigin);
    return context;
}

void Visual2DKeyboardRouter::Announce(const Focused& focused, const bool gained)
{
    focused.canvas->actions_.push_back(Action{focused.node, Action::FocusChanged{gained}, 0});
}

bool Visual2DKeyboardRouter::VisitComponents(Visual2DCanvas& canvas, const NodeId id,
                                             const std::function<void(Visual2DComponent&)>& call)
{
    for (std::size_t index = 0;; ++index)
    {
        Visual2DNode* node = canvas.FindNode(id);
        if (node == nullptr)
            return false;
        if (index >= node->components_.size())
            return true;
        call(*node->components_[index]);
    }
}

Visual2DNode* Visual2DKeyboardRouter::Focusable(Visual2DCanvas& canvas, const NodeId id) noexcept
{
    Visual2DNode* node = canvas.FindNode(id);
    if (node == nullptr || !node->IsEnabled() || !IsShown(*node))
        return nullptr;
    // Open content that confines the keyboard keeps the focus inside it.
    if (const std::optional<NodeId> scope = canvas.Overlays().KeyboardScope(); scope.has_value())
    {
        const Visual2DNode* at = node;
        while (at != nullptr && at->Id() != *scope)
            at = at->Parent();
        if (at == nullptr)
            return nullptr;
    }
    const bool accepts = std::ranges::any_of(node->components_, [](const auto& component) {
        return component->AcceptsKeyboardFocus();
    });
    return accepts ? node : nullptr;
}

} // namespace PhantomCore
