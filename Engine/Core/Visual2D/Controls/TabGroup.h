#pragma once

// A row of tabs, one of which may be chosen: underline tabs, or a segmented row whose chosen tab is filled and the
// others framed. Tabs past the group's width scroll (the wheel over them).

#include "Visual2D/Controls/ControlStyle.h"

#include <cstddef>
#include <optional>
#include <string>
#include <vector>


namespace PhantomCore
{
struct TabStyle
{
    ControlTextStyle text{};
    Color chosenText{1.0F, 1.0F, 1.0F, 1.0F};
    // The text of a tab that cannot be chosen (Tab::enabled).
    Color disabledText{1.0F, 1.0F, 1.0F, 0.45F};
    // The tab's own background in each state (clear by default).
    StateColors background{StateColors::Solid({0.0F, 0.0F, 0.0F, 0.0F})};
    // The chosen tab's background in place of background (a segmented row's filled tab); background without it.
    std::optional<StateColors> chosenBackground;
    // A line this thick around each tab that is not chosen (a segmented row); none while 0.
    Color border{0.0F, 0.0F, 0.0F, 0.0F};
    float borderThickness{0.0F};
    // The line under the chosen tab.
    Color underline{1.0F, 1.0F, 1.0F, 1.0F};
    float underlineThickness{3.0F};
    // Room between tabs.
    float gap{16.0F};
    // Canvas units one wheel unit scrolls an overflowing row.
    float wheelStep{48.0F};
};

struct Tab
{
    std::wstring label;
    float width{};
    // A tab that cannot be chosen: drawn with disabledText, it takes no press.
    bool enabled{true};
};

// Lives on the group's node, a horizontal scroll view whose content holds the tabs side by side. A click on a tab
// that is not chosen chooses it and reports SelectionChanged (its index) from the group node; a click on the chosen
// tab reports nothing. SetTabs and SetChosen report nothing; new tabs keep the chosen index while it still exists.
class TabGroupComponent final : public Visual2DComponent
{
public:
    explicit TabGroupComponent(TabStyle style = {}) noexcept;

    [[nodiscard]] const std::vector<Tab>& Tabs() const noexcept;
    void SetTabs(std::vector<Tab> tabs);
    [[nodiscard]] std::optional<std::size_t> Chosen() const noexcept;
    // Empty, or an index past the tabs, chooses none.
    void SetChosen(std::optional<std::size_t> index);
    [[nodiscard]] const TabStyle& Style() const noexcept;
    void SetStyle(TabStyle style);
    // The node of tab index; null when there is none.
    [[nodiscard]] Visual2DNode* TabNode(std::size_t index);

    // A click on tab index (from the tab's own node).
    void OnTabClicked(std::size_t index, std::vector<Action>& actions, std::int64_t timestamp);
    void Update(double elapsedSeconds) override;

private:
    // Builds the tab nodes again and lays them out.
    void Rebuild();
    void Paint();

    TabStyle style_;
    std::vector<Tab> tabs_;
    std::vector<NodeId> tabNodes_;
    std::optional<std::size_t> chosen_;
    // The group's height the tabs were built for; a new height builds them again.
    float builtHeight_{};
    bool dirty_{true};
};

// A group at bounds under parent: a horizontal scroll view holding the tabs.
[[nodiscard]] Visual2DNode& CreateTabGroup(Visual2DNode& parent, Rect bounds, std::vector<Tab> tabs, TabStyle style = {},
                                           std::string name = "TabGroup");

} // namespace PhantomCore
