#pragma once

// A dialog's frame: a scrim over the whole Canvas that takes every press behind the dialog, and a panel centred on
// the Canvas, scaled down on a Canvas narrower than the panel's reference width. It sits in the overlay layer's
// Modal tier, so lists and menus opened from it and hints show above it, and a dialog opened later sits above an
// earlier one. While open the keyboard focus stays inside it. The game builds the panel's content once and keeps
// it: closing hides the dialog (ending every press in it), it is not destroyed until the Modal is.

#include "Visual2D/Controls/ControlStyle.h"
#include "Visual2D/Visual2DOverlayLayer.h"

#include <optional>
#include <string>


namespace PhantomCore
{
class Visual2DCanvas;

struct ModalStyle
{
    Color scrim{0.0F, 0.0F, 0.0F, 0.45F};
    // A Canvas narrower than this scales the panel by its width over this (never above 1).
    float referenceWidth{1280.0F};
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
    [[nodiscard]] Visual2DNode& Scrim();
    [[nodiscard]] Visual2DNode& Panel();
    // The panel's unscaled size; the panel is centred and scaled at once.
    void SetPanelSize(Size size);
    // Centres and scales the panel for the Canvas's size now (after a resize).
    void Layout();
    // Opens the dialog above every other dialog; an open one comes to the top.
    void Open();
    // Hides the dialog: its presses end, a list or menu opened from it closes, its focus goes at the next keyboard
    // Process.
    void Close() noexcept;
    [[nodiscard]] bool IsOpen() const noexcept;
    // The panel's scale on this Canvas.
    [[nodiscard]] float Scale() const noexcept;

private:
    Visual2DCanvas& canvas_;
    ModalStyle style_;
    std::optional<OverlayId> overlay_;
    Size panelSize_{};
    float scale_{1.0F};
};

} // namespace PhantomCore
