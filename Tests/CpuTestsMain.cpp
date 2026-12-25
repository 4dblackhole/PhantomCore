#include "App/BorrowedTests.h"
#include "App/ScopeGuardTests.h"
#include "App/ContractFailureTests.h"
#include "Collision/CoreContractTests.h"
#include "App/FrameFenceTests.h"
#include "App/ImageFileDecodingTests.h"
#include "App/ImageReadQueueTests.h"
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
#include "Audio/AudioMixerTests.h"
#include "Audio/AudioOutputTests.h"
#include "Audio/DeviceSampleWriterTests.h"
#include "Audio/PcmWindowTests.h"
#include "Audio/SampleChannelRingTests.h"
#include "Audio/SharedBufferTimelineTests.h"
#include "Collision/CollisionTests.h"
#include "Collision/Visual2DControlsTests.h"
#include "Collision/Visual2DDropdownTests.h"
#include "Collision/Visual2DButtonTests.h"
#include "Collision/Visual2DHintTests.h"
#include "Collision/Visual2DModalTests.h"
#include "Collision/Visual2DTextFieldTests.h"
#include "Text/TextEditTests.h"
#include "TestFailureReporting.h"
#include "PhantomCore.h"

#include <array>
#include <span>
#include <string_view>

// The contract cases this program can run (ContractCases.h).
std::span<const std::span<const ContractCase>> ContractTables()
{
    static const std::array<std::span<const ContractCase>, 2> tables{ContractFailureCases(), CoreContractCases()};
    return tables;
}

// This program's report of a broken contract (Contract/ContractFailure.h): stderr and the debugger, and the crash cause
// when a crash dump service runs.
void ReportContractFailure(const std::string_view report) noexcept
{
    PhantomCore::ReportContractFailureToCrashDump(report);
}

int main(int argc, char** argv)
{
    ReportTestFailuresWithoutWindows();
    // TestBorrowed runs each lifetime violation in a child process of this executable.
    if (argc == 3 && std::string_view(argv[1]) == "--borrow-violation")
        return RunBorrowViolation(argv[2]);
    // The contract tests (TestContractFailure, and TestCoreContracts in the CPU tests below) run each broken
    // contract in a child process of this executable.
    if (argc == 3 && std::string_view(argv[1]) == "--contract")
        return RunContractCase(argv[2]);
    const int cpuResult = TestCollisionAndVisual2D();
    const int audioResult = TestAudioMixerClockEstimator() + TestSampleChannelRing() + TestAudioMixer() + TestAudioMixerStress() + TestAudioOutputs() +
                            TestDeviceSampleWriter() + TestSharedBufferTimeline() + TestPcmWindow();
    const int renderingResult = TestRenderSchedule() + TestWindowFrontWatch() + TestImageMipChain() + TestImageFit() + TestImageFileDecoding() + TestImageReadQueue() +
                                TestImageFileEncoding() +
                                TestReleasedImageCache() + TestFrameFence() + TestImageLeases() + TestBorrowed() + TestScopeGuard() + TestContractFailure() + TestWin32Resources() + TestRawKeys();
    const int textResult = TestCaretGeometry() + TestTextEditBoundaries() + TestTextEditBuffer() + TestTextMessages() +
                           TestVisual2DTextField() + TestVisual2DControls() + TestVisual2DDropdown() +
                           TestVisual2DButtons() +
                           TestVisual2DHints() + TestVisual2DModal();
    const bool engineFailed = cpuResult != 0 || audioResult != 0;
    return engineFailed || renderingResult != 0 || textResult != 0 ? 1 : 0;
}
