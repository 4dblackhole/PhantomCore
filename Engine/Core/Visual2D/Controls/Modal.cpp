#include "Visual2D/Controls/Modal.h"

#include "Visual2D/Visual2DCanvas.h"
#include "Visual2D/Visual2DComponents.h"
#include "Visual2D/Visual2DWidgets.h"

#include <algorithm>
#include <memory>


namespace PhantomCore
{
namespace
{
    // A dialog: above the rest of its Canvas (below lists and hints), the scrim takes presses itself, the keyboard
    // stays inside, and the layer keeps it while it is closed.
    [[nodiscard]] OverlayPolicy DialogPolicy() noexcept
    {
        OverlayPolicy policy;
        policy.tier = OverlayTier::Modal;
        policy.outsidePress = OutsidePress::PassesThrough;
        policy.confinesKeyboard = true;
        policy.kept = true;
        return policy;
    }
}

Modal::Modal(Visual2DCanvas& canvas, const ModalStyle style, const std::string& name)
    : canvas_(canvas), style_(style)
{
    auto scrim = std::make_unique<Visual2DNode>(canvas.Root().NodeIds(), name + ".Overlay");
    scrim->AddComponent<SpriteVisualComponent>().SetStyle(StateColors::Solid(style_.scrim));
    // The scrim takes every press and wheel turn that misses the panel, so nothing behind the dialog reacts.
    scrim->AddComponent<RectangleCollider2DComponent>();
    scrim->AddComponent<PointerReceiverComponent>();
    static_cast<void>(CreatePanel(*scrim, {}, name + ".Panel"));
    const NodeId owner = scrim->Id();
    const OverlayId id = canvas_.Overlays().Open(owner, std::move(scrim), DialogPolicy());
    if (id != 0)
    {
        overlay_ = id;
        Close();
    }
    Layout();
}

Modal::~Modal()
{
    if (overlay_.has_value())
        static_cast<void>(canvas_.Overlays().Remove(*overlay_));
}

Visual2DNode& Modal::Scrim()
{
    return *canvas_.Overlays().Content(*overlay_);
}

Visual2DNode& Modal::Panel()
{
    return *Scrim().Children().front();
}

void Modal::SetPanelSize(const Size size)
{
    panelSize_ = size;
    Layout();
}

void Modal::Layout()
{
    if (!overlay_.has_value())
        return;
    const Size canvas = canvas_.LogicalSize();
    scale_ = std::clamp(canvas.width / style_.referenceWidth, style_.minimumScale, 1.0F);
    Visual2DNode& scrim = Scrim();
    // The entry's origin is the Canvas centre.
    scrim.SetBounds({-canvas.width * 0.5F, -canvas.height * 0.5F, canvas.width, canvas.height});
    Visual2DNode& panel = Panel();
    const float left = (canvas.width - panelSize_.width * scale_) * 0.5F;
    const float bottom = (canvas.height - panelSize_.height * scale_) * 0.5F;
    panel.SetBounds({left, bottom, panelSize_.width, panelSize_.height});
    panel.Transform().SetScale(scale_, scale_, 1.0F);
}

void Modal::Open()
{
    if (!overlay_.has_value())
        return;
    Layout();
    Scrim().SetVisible(true);
    static_cast<void>(canvas_.Overlays().Show(*overlay_));
}

void Modal::Close() noexcept
{
    if (!overlay_.has_value())
        return;
    static_cast<void>(canvas_.Overlays().Close(*overlay_));
    // The scrim shows whether the dialog is open, as its own visibility.
    if (Visual2DNode* scrim = canvas_.Overlays().Content(*overlay_))
        scrim->SetVisible(false);
}

bool Modal::IsOpen() const noexcept
{
    return overlay_.has_value() && canvas_.Overlays().IsOpen(*overlay_);
}

float Modal::Scale() const noexcept
{
    return scale_;
}

} // namespace PhantomCore
