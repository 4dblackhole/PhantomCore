#pragma once

#include "Visual2D/Visual2DCanvas.h"
#include "Visual2D/Visual2DInputRouter.h"

#include <functional>
#include <optional>
#include <span>


namespace PhantomCore
{
// One Canvas a Scene shows: its pointer router after this Update's Process (null when the Canvas takes no
// pointer input) and where its top-left lies in the window, for MapScreenPointer and IME placement.
struct KeyboardCanvas
{
    Visual2DCanvas* canvas{}; // Borrowed for the Process call.
    const Visual2DInputRouter* pointer{}; // Borrowed for the Process call; null when none.
    Point screenOrigin{};
};

struct KeyboardInput
{
    // InputState::TextEvents of this Update.
    std::span<const TextInputEvent> events;
    // EngineServices::textInput; null without a window.
    ITextInputHost* host{};
};

struct KeyboardResult
{
    // A text field had the keyboard focus during this Update (at its start or from a press in it). The Scene
    // then skips its own keyboard shortcuts, so one Escape is not both "leave the field" and "close the panel".
    bool captured{};
    // The focused field left Enter, Escape and the arrows of this Update to the Scene: a search box, while the IME
    // did not have them (see TextFieldComponent::SetSearchBox).
    bool leavesScreenKeys{};

    // Whether the text field took key this Update. A field edits with characters and editing keys, never with
    // the function keys F1-F24, which stay the Scene's even while a field has the focus, nor with the screen keys
    // it leaves. The one rule every Scene asks instead of reading captured.
    [[nodiscard]] bool Captures(std::uint16_t virtualKey) const noexcept;
    // Enter, Escape and the arrows.
    [[nodiscard]] static bool IsScreenKey(std::uint16_t virtualKey) noexcept;
};

// Owns the keyboard focus of a Scene: one node, in one of its canvases, whose components accept it (a text
// field). A press on a focusable node focuses it, a press anywhere else blurs it (the press still reaches the
// control under it), and the focused node gets the window's text events. The Scene owns one as a value member
// and calls Process once in each Update after its pointer routers. A play Scene has none, so the IME stays
// detached and no text events are recorded.
class Visual2DKeyboardRouter final
{
public:
    Visual2DKeyboardRouter() = default;
    // Detaches the IME when a node still has the focus. It never touches the Canvas, which may be gone.
    ~Visual2DKeyboardRouter();
    Visual2DKeyboardRouter(const Visual2DKeyboardRouter&) = delete;
    Visual2DKeyboardRouter& operator=(const Visual2DKeyboardRouter&) = delete;

    [[nodiscard]] KeyboardResult Process(std::span<const KeyboardCanvas> canvases, const KeyboardInput& input);
    // Gives node the focus as a press would; false when it does not accept the focus (or is hidden or disabled).
    bool Focus(Visual2DCanvas& canvas, NodeId node, ITextInputHost* host, Point screenOrigin = {});
    // Takes the focus away; a composition becomes text.
    void Blur();
    // Takes the focus away, dropping a composition. Call before removing the focused node's Canvas.
    void Reset();

    [[nodiscard]] bool HasFocus() const noexcept;
    [[nodiscard]] std::optional<NodeId> FocusedNode() const noexcept;
    // The Canvas of the focused node; null without focus.
    [[nodiscard]] const Visual2DCanvas* FocusedCanvas() const noexcept;

private:
    struct Focused
    {
        // The Scene keeps the Canvas alive while it has the focus and calls Reset before removing it.
        Borrowed<Visual2DCanvas> canvas;
        NodeId node{};
        Point screenOrigin{};
    };

    void HandlePress(std::span<const KeyboardCanvas> canvases, ITextInputHost* host);
    // Open content that confines the keyboard and whose own node accepts the focus (an open list) takes it when
    // nothing in its Canvas has it.
    void FocusConfinedContent(std::span<const KeyboardCanvas> canvases, ITextInputHost* host);
    // Whether the focused node composes text with the IME (Visual2DComponent::ComposesText).
    [[nodiscard]] static bool Composes(const Focused& focused) noexcept;
    // Drops the focus of a node that was removed, hidden or disabled since the last Process.
    void CheckFocusedNode();
    void Deliver(std::span<const TextInputEvent> events);
    // Whether a component of the focused node leaves this Update's screen keys to the Scene.
    [[nodiscard]] bool FocusLeavesScreenKeys() const noexcept;
    void MoveFocus(const Focused& next, ITextInputHost* host);
    // Ends the focus; commitComposition as for Visual2DComponent::OnKeyboardFocusLost.
    void Release(bool commitComposition);
    [[nodiscard]] KeyboardContext MakeContext() const noexcept;
    void Announce(const Focused& focused, bool gained);
    // Calls call with each component of the node with id, finding the node again after each call (a component
    // may change the tree). False when the node is gone.
    static bool VisitComponents(Visual2DCanvas& canvas, NodeId id, const std::function<void(Visual2DComponent&)>& call);
    // The node with id when it is shown and enabled and a component of it accepts the focus; else null.
    [[nodiscard]] static Visual2DNode* Focusable(Visual2DCanvas& canvas, NodeId id) noexcept;

    // Records a field committing its own copy of a composition (KeyboardContext::committedComposition).
    void NoteOwnCommit(KeyboardContext& context) noexcept;
    // Whether event is a result the IME sent late for a composition a field already committed itself.
    [[nodiscard]] bool IsLateCommit(const TextInputEvent& event) noexcept;

    std::optional<Focused> focus_;
    // A field committed its own composition and asked the IME to cancel; a result that still comes before the
    // next composition starts is that same text and is dropped, so it never goes in twice.
    bool dropLateCommit_{};
    // The host the focus activated, borrowed only while something has the focus (losing it lets the host go).
    Borrowed<ITextInputHost> host_;
};

} // namespace PhantomCore
