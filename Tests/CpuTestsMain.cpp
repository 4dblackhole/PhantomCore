#include "App/BorrowedTests.h"
#include "App/FrameFenceTests.h"
#include "App/ImageFileDecodingTests.h"
#include "App/ImageFileEncodingTests.h"
#include "App/ImageFitTests.h"
#include "App/ImageLeaseTests.h"
#include "App/ImageMipChainTests.h"
#include "App/ReleasedImageCacheTests.h"
#include "App/RenderScheduleTests.h"
#include "App/WindowFrontWatchTests.h"
#include "App/TextMessageTests.h"
#include "App/RawKeyTests.h"
#include "App/Win32ResourceTests.h"
#include "Audio/AudioMixerClockTests.h"
#include "Audio/SampleChannelRingTests.h"
#include "Collision/CollisionTests.h"
#include "Collision/Visual2DControlsTests.h"
#include "Collision/Visual2DDropdownTests.h"
#include "Collision/Visual2DButtonTests.h"
#include "Collision/Visual2DHintTests.h"
#include "Collision/Visual2DModalTests.h"
#include "Collision/Visual2DTextFieldTests.h"
#include "Text/TextEditTests.h"
#include "TestFailureReporting.h"

int main(int argc, char** argv)
{
    ReportTestFailuresWithoutWindows();
    // TestBorrowed runs each lifetime violation in a child process of this executable.
    if (argc == 3 && std::string_view(argv[1]) == "--borrow-violation")
        return RunBorrowViolation(argv[2]);
    const int cpuResult = TestCollisionAndVisual2D();
    const int audioResult = TestAudioMixerClockEstimator() + TestSampleChannelRing();
    const int renderingResult = TestRenderSchedule() + TestWindowFrontWatch() + TestImageMipChain() + TestImageFit() + TestImageFileDecoding() +
                                TestImageFileEncoding() +
                                TestReleasedImageCache() + TestFrameFence() + TestImageLeases() + TestBorrowed() + TestWin32Resources() + TestRawKeys();
    const int textResult = TestCaretGeometry() + TestTextEditBoundaries() + TestTextEditBuffer() + TestTextMessages() +
                           TestVisual2DTextField() + TestVisual2DControls() + TestVisual2DDropdown() +
                           TestVisual2DButtons() +
                           TestVisual2DHints() + TestVisual2DModal();
    const bool engineFailed = cpuResult != 0 || audioResult != 0;
    return engineFailed || renderingResult != 0 || textResult != 0 ? 1 : 0;
}
