#include "TextEditTests.h"
#include "PhantomCore.h"

#include <array>
#include <iostream>
#include <string_view>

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
}

int TestCaretGeometry()
{
    failures = 0;
    constexpr std::array<CaretStop, 4> stops{CaretStop{0, 0.0F}, CaretStop{1, 10.0F}, CaretStop{3, 30.0F},
                                             CaretStop{4, 34.0F}};
    Check(CaretStopsMatch(stops, 4), "Stops from 0 to the length in rising order match the text");
    Check(!CaretStopsMatch(stops, 5) && !CaretStopsMatch({}, 0), "Stops of another length, or none, do not match");
    constexpr std::array<CaretStop, 3> repeated{CaretStop{0, 0.0F}, CaretStop{2, 5.0F}, CaretStop{2, 6.0F}};
    Check(!CaretStopsMatch(repeated, 2), "An index that does not rise breaks the match");
    Check(CaretX(stops, 3) == 30.0F && !CaretX(stops, 2).has_value(), "CaretX finds only an exact stop");
    Check(NearestCaretIndex(stops, -5.0F) == 0 && NearestCaretIndex(stops, 99.0F) == 4,
          "A point before the first or after the last stop takes that stop");
    Check(NearestCaretIndex(stops, 19.0F) == 1 && NearestCaretIndex(stops, 21.0F) == 3,
          "A point between two stops takes the nearer one");
    Check(NearestCaretIndex(stops, 20.0F) == 3, "The midpoint goes to the later stop");
    Check(NearestCaretIndex({}, 5.0F) == 0, "No stops give index 0");

    Check(ScrollToShowCaret(0.0F, 50.0F, 100.0F, 300.0F) == 0.0F, "A caret in view keeps the scroll");
    Check(ScrollToShowCaret(0.0F, 150.0F, 100.0F, 300.0F) == 50.0F, "A caret past the right edge scrolls just enough");
    Check(ScrollToShowCaret(80.0F, 20.0F, 100.0F, 300.0F) == 20.0F, "A caret before the left edge scrolls back to it");
    Check(ScrollToShowCaret(200.0F, 120.0F, 100.0F, 120.0F) == 20.0F,
          "A shorter line leaves no empty room after its end");
    Check(ScrollToShowCaret(30.0F, 10.0F, 100.0F, 50.0F) == 0.0F, "A line narrower than the view never scrolls");
    if (failures == 0)
        std::cout << "Caret geometry: stop matching, nearest stops and caret scrolling passed.\n";
    return failures;
}
