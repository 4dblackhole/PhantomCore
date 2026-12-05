#include "Visual2D/Controls/TabGroup.h"

#include "Visual2D/Controls/ScrollView.h"
#include "Visual2D/Visual2DComponents.h"
#include "Visual2D/Visual2DWidgets.h"

#include <algorithm>
#include <utility>


namespace PhantomCore
{
namespace
{
    constexpr char TabName[] = "Tab";
    constexpr char UnderlineName[] = "Underline";
    constexpr char BorderName[] = "Border";

    void Fill(Visual2DNode& node, const Color color)
    {
        if (auto* sprite = node.GetComponent<SpriteVisualComponent>())
            sprite->SetStyle(StateColors::Solid(color));
    }

    [[nodiscard]] TabGroupComponent* GroupOf(Visual2DNode& node) noexcept
    {
        for (Visual2DNode* at = &node; at != nullptr; at = at->Parent())
        {
            if (auto* group = at->GetComponent<TabGroupComponent>())
                return group;
        }
        return nullptr;
    }

    // A frame of four lines along its node's edges.
    class OutlineComponent final : public Visual2DComponent
    {
    public:
        OutlineComponent(const Color color, const float thickness) noexcept : color_(color), thickness_(thickness) {}
        void AppendDrawPackets(std::vector<DrawPacket>& packets) const override
        {
            const Size size = Owner().NodeSize();
            const float line = std::min({thickness_, size.width * 0.5F, size.height * 0.5F});
            if (line <= 0.0F || color_.alpha <= 0.0F)
                return;
            for (const Rect edge : {Rect{0.0F, 0.0F, size.width, line}, Rect{0.0F, size.height - line, size.width, line},
                                    Rect{0.0F, line, line, size.height - line * 2.0F},
                                    Rect{size.width - line, line, line, size.height - line * 2.0F}})
            {
                DrawPacket packet{};
                packet.bounds = edge;
                packet.color = color_;
                packet.content = RectanglePacket{};
                packets.push_back(std::move(packet));
            }
        }

    private:
        Color color_{};
        float thickness_{};
    };

    // One tab's node: reports its click to the group around it.
    class TabComponent final : public Visual2DComponent
    {
    public:
        explicit TabComponent(const std::size_t index) noexcept : index_(index) {}
        void OnPointerClick(const PointerEvent& event, std::vector<Action>& actions) override
        {
            if (event.Button() != PointerButton::Left)
                return;
            if (auto* group = GroupOf(Owner()))
                group->OnTabClicked(index_, actions, event.timestampTicks);
        }

    private:
        std::size_t index_{};
    };
}

TabGroupComponent::TabGroupComponent(TabStyle style) noexcept : style_(std::move(style))
{
}

const std::vector<Tab>& TabGroupComponent::Tabs() const noexcept
{
    return tabs_;
}

void TabGroupComponent::SetTabs(std::vector<Tab> tabs)
{
    tabs_ = std::move(tabs);
    if (chosen_.has_value() && *chosen_ >= tabs_.size())
        chosen_.reset();
    dirty_ = true;
    Rebuild();
}

std::optional<std::size_t> TabGroupComponent::Chosen() const noexcept
{
    return chosen_;
}

void TabGroupComponent::SetChosen(const std::optional<std::size_t> index)
{
    chosen_ = index.has_value() && *index < tabs_.size() ? index : std::nullopt;
    Paint();
}

const TabStyle& TabGroupComponent::Style() const noexcept
{
    return style_;
}

void TabGroupComponent::SetStyle(TabStyle style)
{
    style_ = std::move(style);
    dirty_ = true;
    Rebuild();
}

Visual2DNode* TabGroupComponent::TabNode(const std::size_t index)
{
    auto* view = Owner().GetComponent<ScrollViewComponent>();
    if (view == nullptr || index >= tabNodes_.size())
        return nullptr;
    for (const auto& child : view->Content().Children())
    {
        if (child->Id() == tabNodes_[index])
            return child.get();
    }
    return nullptr;
}

void TabGroupComponent::OnTabClicked(const std::size_t index, std::vector<Action>& actions, const std::int64_t timestamp)
{
    if (index >= tabs_.size() || chosen_ == index)
        return;
    if (!tabs_[index].enabled)
        return;
    chosen_ = index;
    Paint();
    actions.push_back(Action{Owner().Id(), Action::SelectionChanged{index}, timestamp});
}

void TabGroupComponent::Rebuild()
{
    auto* view = Owner().GetComponent<ScrollViewComponent>();
    if (view == nullptr)
        return;
    view->SetWheelStep(style_.wheelStep);
    Visual2DNode& content = view->Content();
    for (const NodeId id : tabNodes_)
        static_cast<void>(content.RemoveChild(id));
    tabNodes_.clear();
    const float height = Owner().NodeSize().height;
    builtHeight_ = height;
    float left = 0.0F;
    for (std::size_t index = 0; index < tabs_.size(); ++index)
    {
        // A tab reports only through the group (no Clicked of its own).
        Visual2DNode& tab = CreateLabel(content, {left, 0.0F, tabs_[index].width, height}, tabs_[index].label, TabName);
        tab.AddComponent<RectangleCollider2DComponent>();
        tab.AddComponent<TabComponent>(index);
        tab.GetComponent<TextVisualComponent>()->SetHorizontalAlignment(TextAlignment::Center);
        if (auto* sprite = tab.GetComponent<SpriteVisualComponent>())
            sprite->SetStyle(style_.background);
        auto& text = *tab.GetComponent<TextVisualComponent>();
        text.SetFont(style_.text.fonts.For(tabs_[index].label));
        text.SetFontSize(style_.text.size);
        text.SetFontWeight(style_.text.weight);
        Fill(CreatePanel(tab, {0.0F, 0.0F, tabs_[index].width, style_.underlineThickness}, UnderlineName), style_.underline);
        if (style_.borderThickness > 0.0F)
        {
            Visual2DNode& border = tab.CreateChild(BorderName);
            border.SetBounds({0.0F, 0.0F, tabs_[index].width, height});
            border.AddComponent<OutlineComponent>(style_.border, style_.borderThickness);
        }
        // A disabled node takes no press, and its background shows the disabled state.
        tab.SetEnabled(tabs_[index].enabled);
        tabNodes_.push_back(tab.Id());
        left += tabs_[index].width + style_.gap;
    }
    view->SetContentLength(tabs_.empty() ? 0.0F : left - style_.gap);
    dirty_ = false;
    Paint();
}

void TabGroupComponent::Paint()
{
    for (std::size_t index = 0; index < tabNodes_.size(); ++index)
    {
        Visual2DNode* tab = TabNode(index);
        if (tab == nullptr)
            continue;
        const bool chosen = chosen_ == index;
        const Color text = chosen ? style_.chosenText : style_.text.color;
        tab->GetComponent<TextVisualComponent>()->SetTextColor(tabs_[index].enabled ? text : style_.disabledText);
        if (auto* sprite = tab->GetComponent<SpriteVisualComponent>())
            sprite->SetStyle(chosen ? style_.chosenBackground.value_or(style_.background) : style_.background);
        for (const auto& child : tab->Children())
        {
            if (child->Name() == UnderlineName)
                child->SetVisible(chosen);
            else if (child->Name() == BorderName)
                child->SetVisible(!chosen);
        }
    }
}

void TabGroupComponent::Update(double)
{
    if (dirty_ || Owner().NodeSize().height != builtHeight_)
        Rebuild();
}

Visual2DNode& CreateTabGroup(Visual2DNode& parent, const Rect bounds, std::vector<Tab> tabs, TabStyle style,
                             std::string name)
{
    Visual2DNode& node = CreateScrollView(parent, bounds, ScrollAxis::Horizontal, std::move(name));
    node.AddComponent<TabGroupComponent>(std::move(style)).SetTabs(std::move(tabs));
    return node;
}

} // namespace PhantomCore
