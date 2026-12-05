#include "ImageFitTests.h"
#include "PhantomCore.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <string_view>

using namespace PhantomCore;

namespace
{
    int failureCount = 0;

    void Check(const bool condition, const std::string_view description)
    {
        if (!condition)
        {
            ++failureCount;
            std::cerr << "FAILED: " << description << '\n';
        }
    }

    void TestSteps()
    {
        Check(ImageFitStep({}) == 0, "An empty fit keeps the file's size.");
        Check(ImageFitStep({1, 1}) == MinimumImageFitStep, "A tiny box takes the smallest step.");
        Check(ImageFitStep({64, 10}) == 64, "A long side of exactly 64 stays 64.");
        Check(ImageFitStep({65, 10}) == 128, "A long side just past a step takes the next one.");
        Check(ImageFitStep({100, 100}) == 128 && ImageFitStep({120, 90}) == 128, "100 and 120 share one step.");
        Check(ImageFitStep({0, 300}) == 512, "The long side picks the step whichever side it is.");
        Check(ImageFitStep({1920, 1080}) == 2048, "A 1080p screen takes the 2048 step.");
        Check(ImageFitStep({4000000000U, 1}) == (1U << 31), "A huge box stops at the largest step.");
    }

    void TestExtents()
    {
        Check((ImageFitExtent(1024, 512, 128) == ImageExtent{256, 128}), "1024x512 at 128 reads 256x128.");
        Check((ImageFitExtent(512, 1024, 128) == ImageExtent{128, 256}), "A tall file keeps its ratio the same way.");
        Check((ImageFitExtent(1024, 512, 0) == ImageExtent{1024, 512}), "Step 0 keeps the size.");
        Check((ImageFitExtent(100, 80, 128) == ImageExtent{100, 80}), "A step past the short side never enlarges.");
        Check((ImageFitExtent(128, 300, 128) == ImageExtent{128, 300}), "A short side equal to the step stays.");
        Check((ImageFitExtent(1000, 333, 64) == ImageExtent{193, 64}), "The long side rounds up (192.19 -> 193).");
        const ImageExtent square = ImageFitExtent(4096, 4096, 256);
        Check(square.width == 256 && square.height == 256, "A square reads at the step on both sides.");
        const ImageExtent wide = ImageFitExtent(100000, 3, 2);
        Check(wide.height == 2 && wide.width == 66667, "A very wide file keeps at least its share of the long side.");
    }

    void TestCovering()
    {
        Check(ImageStepCovers(0, false, 256), "A file-size image serves any step.");
        Check(ImageStepCovers(512, true, 256) && ImageStepCovers(512, true, 512), "A larger or equal step serves.");
        Check(!ImageStepCovers(256, true, 512), "A smaller reduced image does not serve a larger step.");
        Check(!ImageStepCovers(256, true, 0), "A reduced image does not serve the file's size.");
        Check(ImageStepCovers(256, false, 1024) && ImageStepCovers(256, false, 0),
              "An image its step did not reduce serves every request.");
        // A 512x512 file read at step 512 keeps its size: its short side equals the step, yet it serves step 0.
        Check(ImageStepCovers(512, false, 0) && ImageStepCovers(512, false, 1024),
              "A file whose short side equals the step is not reduced and serves larger steps.");
    }
} // namespace

int TestImageFit()
{
    failureCount = 0;
    TestSteps();
    TestExtents();
    TestCovering();
    std::cout << (failureCount == 0 ? "Image fit tests passed.\n" : "Image fit tests failed.\n");
    return failureCount;
}
