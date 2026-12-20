#include "Visual2D/Controls/Modal.h"

#include "Visual2D/Visual2DCanvas.h"
#include "Visual2D/Visual2DComponents.h"
#include "Visual2D/Visual2DKeyboardRouter.h"
#include "Visual2D/Visual2DWidgets.h"

#include <algorithm>
#include <memory>


namespace PhantomCore
{
namespace
{
    // Win32 VK_RETURN and VK_ESCAPE.
    constexpr std::uint16_t KeyEnter = 0x0D;
    constexpr std::uint16_t KeyEscape = 0x1B;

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

    // The largest scale up to 1 at which length fits into room; any scale fits an empty panel.
    [[nodiscard]] float FitScale(const float room, const float length) noexcept
    {
        return length > 0.0F ? room / length : 1.0F;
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
    scrim_ = Borrowed<Visual2DNode>(*scrim);
    if (!canvas_->Overlays().CanOpen())
    {
        scrim_->SetVisible(false);
        unplaced_ = std::move(scrim);
        Layout();
        return;
    }
    const NodeId owner = scrim_->Id();
    const OverlayId id = canvas_->Overlays().Open(owner, std::move(scrim), DialogPolicy());
    overlay_ = id;
    // The Modal removes its content before it goes, so the handler never outlives it.
    canvas_->Overlays().SetResizeHandler(id, [this](Size) { Layout(); });
    Close();
    Layout();
}

Modal::~Modal()
{
    scrim_.Reset();
    if (overlay_.has_value())
        static_cast<void>(canvas_->Overlays().Remove(*overlay_));
}

Visual2DNode& Modal::Scrim() noexcept
{
    return *scrim_;
}

Visual2DNode& Modal::Panel() noexcept
{
    return *scrim_->Children().front();
}

void Modal::SetPanelSize(const Size size)
{
    panelSize_ = size;
    Layout();
}

void Modal::Layout()
{
    const Size canvas = canvas_->LogicalSize();
    const float roomWidth = std::max(canvas.width - style_.margin * 2.0F, 0.0F);
    const float roomHeight = std::max(canvas.height - style_.margin * 2.0F, 0.0F);
    const float fit = std::min(FitScale(roomWidth, panelSize_.width), FitScale(roomHeight, panelSize_.height));
    scale_ = std::clamp(fit, style_.minimumScale, 1.0F);
    // The entry's origin is the Canvas centre.
    scrim_->SetBounds({-canvas.width * 0.5F, -canvas.height * 0.5F, canvas.width, canvas.height});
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
    static_cast<void>(canvas_->Overlays().Show(*overlay_));
}

void Modal::Close() noexcept
{
    if (overlay_.has_value())
        static_cast<void>(canvas_->Overlays().Close(*overlay_));
}

bool Modal::IsOpen() const noexcept
{
    return overlay_.has_value() && canvas_->Overlays().IsOpen(*overlay_);
}

bool Modal::WasDismissed(const Action& action) const noexcept
{
    return action.source == scrim_->Id() && action.Type() == ActionType::Dismissed;
}

float Modal::Scale() const noexcept
{
    return scale_;
}

void Modal::SetKeyButtons(const std::optional<NodeId> enter, const std::optional<NodeId> escape) noexcept
{
    enter_ = enter;
    escape_ = escape;
}

std::optional<NodeId> Modal::KeyChoice(const InputState& input, const KeyboardResult& keys) const noexcept
{
    if (!IsOpen() || canvas_->Overlays().KeyboardScope() != scrim_->Id())
        return std::nullopt;
    const auto pressed = [&input, &keys](const std::uint16_t key) {
        return input.WasKeyPressed(key) && !keys.Captures(key);
    };
    std::optional<NodeId> chosen;
    if (pressed(KeyEnter))
        chosen = enter_;
    else if (pressed(KeyEscape))
        chosen = escape_;
    const Visual2DNode* button = chosen.has_value() ? canvas_->FindNode(*chosen) : nullptr;
    return button != nullptr && button->IsEnabled() && button->IsVisible() ? chosen : std::nullopt;
}

} // namespace PhantomCore
