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

int TestTextEditBoundaries()
{
    failures = 0;
    const std::wstring_view emoji = L"a\U0001F600b";
    Check(emoji.size() == 4 && CodePointAt(emoji, 1) == U'\U0001F600' && CodePointAt(emoji, 3) == U'b',
          "A surrogate pair reads as one code point");
    Check(NextCodePointBoundary(emoji, 1) == 3 && PreviousCodePointBoundary(emoji, 3) == 1,
          "Code point boundaries step over a surrogate pair");
    Check(NextCodePointBoundary(emoji, 4) == 4 && PreviousCodePointBoundary(emoji, 0) == 0,
          "Boundaries stay inside the text");
    Check(FitCodePoints(emoji, 2) == 1 && FitCodePoints(emoji, 3) == 3 && FitCodePoints(emoji, 9) == 4,
          "A cut never splits a surrogate pair");

    Check(ClassifyCharacter(U'a') == TextCharacterClass::Word && ClassifyCharacter(U'7') == TextCharacterClass::Word,
          "Latin letters and digits are word characters");
    Check(ClassifyCharacter(U'가') == TextCharacterClass::Word && ClassifyCharacter(U'あ') == TextCharacterClass::Word &&
              ClassifyCharacter(U'漢') == TextCharacterClass::Word,
          "Hangul, kana and Han are word characters");
    Check(ClassifyCharacter(U' ') == TextCharacterClass::Space && ClassifyCharacter(U'　') == TextCharacterClass::Space,
          "ASCII and ideographic spaces are white space");
    Check(ClassifyCharacter(U',') == TextCharacterClass::Punctuation &&
              ClassifyCharacter(U'。') == TextCharacterClass::Punctuation &&
              ClassifyCharacter(U'！') == TextCharacterClass::Punctuation,
          "ASCII, CJK and full-width punctuation are punctuation");

    const std::wstring_view sentence = L"hello, world";
    Check(NextWordStop(sentence, 0) == 5 && NextWordStop(sentence, 5) == 6 && NextWordStop(sentence, 6) == 12,
          "Ctrl+Right stops where the class changes and skips white space first");
    Check(PreviousWordStop(sentence, 12) == 7 && PreviousWordStop(sentence, 7) == 5 && PreviousWordStop(sentence, 5) == 0,
          "Ctrl+Left mirrors Ctrl+Right");
    const std::wstring_view korean = L"가나, 다라";
    Check(NextWordStop(korean, 0) == 2 && NextWordStop(korean, 2) == 3 && NextWordStop(korean, 3) == 6,
          "Hangul words and punctuation stop Ctrl+Right");
    Check(WordAt(L"foo bar", 4) == std::pair<std::size_t, std::size_t>{4, 7} &&
              WordAt(L"foo bar", 3) == std::pair<std::size_t, std::size_t>{3, 4} &&
              WordAt(L"foo bar", 7) == std::pair<std::size_t, std::size_t>{4, 7},
          "A double click takes the run of one class, the last one at the end");
    Check(WordAt(emoji, 2) == std::pair<std::size_t, std::size_t>{0, 4}, "A word holds a whole surrogate pair");

    // e + combining acute is one cluster: the renderer's stops skip index 1.
    const std::wstring_view combined = L"éx";
    constexpr std::array<CaretStop, 3> clusters{CaretStop{0, 0.0F}, CaretStop{2, 10.0F}, CaretStop{3, 20.0F}};
    Check(NextCaretBoundary(combined, clusters, 0) == 2 && PreviousCaretBoundary(combined, clusters, 3) == 2 &&
              PreviousCaretBoundary(combined, clusters, 2) == 0,
          "Matching stops move the caret by clusters");
    Check(NextCaretBoundary(combined, {}, 0) == 1 && NextCaretBoundary(L"éxy", clusters, 0) == 1,
          "Without matching stops the caret moves by code points");
    if (failures == 0)
        std::cout << "Text boundaries: surrogate pairs, clusters, word classes and word stops passed.\n";
    return failures;
}
