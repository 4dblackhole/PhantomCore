#pragma once

// A dialog's frame: a scrim over the whole Canvas that takes every press behind the dialog, and a panel centred on
// the Canvas, scaled down only when it does not fit. It sits in the overlay layer's Modal tier, so lists and menus
// opened from it and hints show above it, and a dialog opened later sits above an earlier one. While open the
// keyboard focus stays inside it, and Enter and Escape choose the buttons the game named. The game builds the panel's
// content once and keeps it: closing hides the dialog (ending every press in it), it is not destroyed until the
// Modal is.

#include "Visual2D/Controls/ControlStyle.h"
#include "Visual2D/Visual2DOverlayLayer.h"

#include <memory>
#include <optional>
#include <string>


namespace PhantomCore
{
class InputState;
class Visual2DCanvas;
struct KeyboardResult;

struct ModalStyle
{
    Color scrim{0.0F, 0.0F, 0.0F, 0.45F};
    // Room kept free around the panel on each side; a panel larger than the Canvas less this room scales down.
    float margin{0.0F};
    float minimumScale{0.1F};
};

// Owned by the screen that shows the dialog; the Canvas is borrowed and must outlive it.
class Modal final
{
public:
    // Builds "<name>.Overlay" (the scrim) holding "<name>.Panel", closed.
    Modal(Visual2DCanvas& canvas, ModalStyle style, const std::string& name);
    Modal(const Modal&) = delete;
    Modal& operator=(const Modal&) = delete;
    ~Modal();

    // The scrim over the Canvas (visible exactly while the dialog is open) and the panel the game fills (its own
    // coordinates, origin at its bottom left).
    [[nodiscard]] Visual2DNode& Scrim() noexcept;
    [[nodiscard]] Visual2DNode& Panel() noexcept;
    // The panel's unscaled size; the panel is centred and scaled at once, and again after each Canvas resize.
    void SetPanelSize(Size size);
    // Centres and scales the panel for the Canvas's size now.
    void Layout();
    // Opens the dialog above every other dialog; an open one comes to the top.
    void Open();
    // Hides the dialog: its presses end, a list or menu opened from it closes, its focus goes at the next keyboard
    // Process.
    void Close() noexcept;
    [[nodiscard]] bool IsOpen() const noexcept;
    // Whether action reports that the layer closed the dialog on its own (CloseAll, CloseTier): the game drops what
    // it was waiting for in the dialog.
    [[nodiscard]] bool WasDismissed(const Action& action) const noexcept;
    // The panel's scale on this Canvas.
    [[nodiscard]] float Scale() const noexcept;

    // The buttons (nodes inside the panel) that Enter and Escape choose; none for a key without one.
    void SetKeyButtons(std::optional<NodeId> enter, std::optional<NodeId> escape) noexcept;
    // The button chosen by a key of this Update: Enter or Escape that no focused control took (a focused text field
    // reports its own submit and cancel), while this dialog holds the keyboard (no list, menu or later dialog above
    // it) and the button is shown and enabled. The game handles it as that button's click.
    [[nodiscard]] std::optional<NodeId> KeyChoice(const InputState& input, const KeyboardResult& keys) const noexcept;

private:
    // The Canvas this was made for; it must be dropped before the Canvas goes.
    Borrowed<Visual2DCanvas> canvas_;
    ModalStyle style_;
    // The scrim of a Modal made for a layer of no Canvas: it owns it (else the overlay layer does once opened there).
    // Before scrim_, so that scrim_ lets go first.
    std::unique_ptr<Visual2DNode> unplaced_;
    // The scrim, owned by the overlay layer once opened there, else by unplaced_. Let go before the owner removes it.
    Borrowed<Visual2DNode> scrim_;
    std::optional<OverlayId> overlay_;
    Size panelSize_{};
    float scale_{1.0F};
    std::optional<NodeId> enter_, escape_;
};

} // namespace PhantomCore
