#include "Audio/AudioClockSnapshotTests.h"
#include "Audio/AudioContractTests.h"
#include "Audio/AudioMixerClockTests.h"
#include "Audio/AudioPcmTests.h"
#include "Audio/BlockPlaybackTests.h"
#include "Audio/PcmBlockTests.h"
#include "Audio/SampleChannelTests.h"
#include "App/HeadlessRunTests.h"
#include "App/DeviceLossTests.h"
#include "App/GraphicsOptionsTests.h"
#include "App/ContractCases.h"
#include "App/GraphicsContractTests.h"
#include "App/CrashDumpTests.h"
#include "App/ThrownExceptionWatchTests.h"
#include "App/BackgroundWorkTests.h"
#include "App/MainLoopWatchTests.h"
#include "App/ImageFileSaveTests.h"
#include "App/PointerClaimTests.h"
#include "App/ImageReadbackTests.h"
#include "App/VideoExportTests.h"
#include "Audio/BusEffectTests.h"
#include "Audio/MixerBackendTests.h"
#include "Audio/MixerDeviceTests.h"
#include "Audio/MixerStreamTests.h"
#include "App/SceneManagerTests.h"
#include "App/Visual2DPixelTests.h"
#include "App/CanvasImageTests.h"
#include "App/PixelImageTests.h"
#include "App/FileImageTests.h"
#include "App/ImageLoadingTests.h"
#include "App/PlaneTargetTests.h"
#include "App/ImageLeaseDeviceTests.h"
#include "App/ReleasedImageDeviceTests.h"
#include "App/ImageSlotReuseTests.h"
#include "App/TextBoundaryTests.h"
#include "App/TextCaretTests.h"
#include "App/TextPixelTests.h"
#include "App/TextRenderingTests.h"
#include "App/WindowControlTests.h"
#include "App/InputStateTests.h"
#include "App/ImageFitTests.h"
#include "App/ImageLeaseTests.h"
#include "App/ImageMipChainTests.h"
#include "App/ImageMipmapTests.h"
#include "App/RenderScheduleTests.h"
#include "App/TextureLifetimeTests.h"
#include "App/TextureAssetTests.h"
#include "App/EngineContractTests.h"
#include "Collision/CoreContractTests.h"
#include "Collision/CollisionTests.h"
#include "Audio/ManagedPlaybackTests.h"
#include "TestFailureReporting.h"
#include "PhantomCore.h"
#include <array>
#include <span>
#include <string>
#include <string_view>

// The contract cases this program can run (ContractCases.h).
std::span<const std::span<const ContractCase>> ContractTables()
{
    static const std::array<std::span<const ContractCase>, 4> tables{GraphicsContractCases(), EngineContractCases(),
                                                                     CoreContractCases(), AudioContractCases()};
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
    // The contract tests (graphics, engine, core and audio) run each broken contract in a child process of this executable.
    if (argc == 3 && std::string_view(argv[1]) == "--contract")
        return RunContractCase(argv[2]);
    if (argc == 2 && std::string_view(argv[1]) == "--engine-contracts")
        return TestEngineContracts();
    if (argc == 3 && std::string_view(argv[1]) == "--texture-assets")
        return TestTextureAssets(argv[2]);
    if (argc == 2 && std::string_view(argv[1]) == "--texture-lifetime")
        return TestTextureLifetime() != 0 || TestPlaneTargets() != 0 ? 1 : 0;
    if (argc == 2 && std::string_view(argv[1]) == "--input-state")
        return TestInputState();
    if ((argc == 2 || argc == 3) && std::string_view(argv[1]) == "--audio-pcm")
        return TestAudioPcm(argc == 3 ? argv[2] : nullptr);
    if ((argc == 2 || argc == 3) && std::string_view(argv[1]) == "--pcm-blocks")
        return TestPcmBlocks(argc == 3 ? argv[2] : nullptr);
    if ((argc == 2 || argc == 3) && std::string_view(argv[1]) == "--block-playback")
        return TestBlockPlayback(argc == 3 ? argv[2] : nullptr);
    if (argc == 2 && std::string_view(argv[1]) == "--sample-channels")
        return TestSampleChannels();
    if (argc == 2 && std::string_view(argv[1]) == "--audio-clock")
        return TestAudioClockSnapshot();
    if (argc == 2 && std::string_view(argv[1]) == "--window-control")
        return TestWindowControl();
    if (argc == 2 && std::string_view(argv[1]) == "--draw-statistics")
        return TestDrawStatistics();
    if (argc == 2 && std::string_view(argv[1]) == "--heap-binds")
        return TestDescriptorHeapBinds();
    if (argc == 2 && std::string_view(argv[1]) == "--render-rate")
        return TestRenderRateModes();
    if (argc == 2 && std::string_view(argv[1]) == "--headless-error")
        return TestHeadlessRunError();
    if (argc == 2 && std::string_view(argv[1]) == "--device-loss")
        return TestDeviceLoss();
    if (argc == 2 && std::string_view(argv[1]) == "--graphics-options")
        return TestGraphicsOptions();
    if (argc == 2 && std::string_view(argv[1]) == "--main-loop-watch")
        return TestMainLoopWatch();
    if (argc == 2 && std::string_view(argv[1]) == "--crash-dump")
        return TestCrashDump();
    if (argc == 4 && std::string_view(argv[1]) == "--crash-dump-child")
        return RunCrashDumpChild(argv[2], argv[3]);
    if (argc == 2 && std::string_view(argv[1]) == "--thrown-exceptions")
        return TestThrownExceptionWatch();
    if (argc == 2 && std::string_view(argv[1]) == "--background-work")
        return TestBackgroundWork();
    if (argc == 2 && std::string_view(argv[1]) == "--text-rendering")
        return TestTextRendering();
    if (argc == 2 && std::string_view(argv[1]) == "--text-boundaries")
        return TestTextBoundaries();
    if (argc == 2 && std::string_view(argv[1]) == "--text-caret")
        return TestTextCaretStops();
    if (argc == 2 && std::string_view(argv[1]) == "--text-pixels")
        return TestTextPixelOrder();
    if (argc == 2 && std::string_view(argv[1]) == "--window-width")
        return TestWindowWidthPixels();
    if (argc == 2 && std::string_view(argv[1]) == "--image-readback")
        return TestImageReadback();
    if (argc == 2 && std::string_view(argv[1]) == "--offscreen-frames")
        return TestOffscreenFrames();
    if (argc == 2 && std::string_view(argv[1]) == "--offline-audio")
        return TestOfflineAudio();
    if (argc == 2 && std::string_view(argv[1]) == "--mixer-streams")
        return TestMixerStreams();
    if (argc == 2 && std::string_view(argv[1]) == "--bus-effects")
        return TestBusEffects();
    if ((argc == 2 || argc == 3) && std::string_view(argv[1]) == "--mixer-backend")
        return TestMixerBackend(argc == 3 ? argv[2] : nullptr);
    if (argc == 2 && std::string_view(argv[1]) == "--mixer-device")
        return TestMixerDevices();
    if ((argc == 2 || argc == 3) && std::string_view(argv[1]) == "--video-files")
        return TestVideoFiles(argc == 3 ? argv[2] : nullptr);
    if (argc == 2 && std::string_view(argv[1]) == "--image-files")
        return TestImageFileSaves();
    if (argc == 2 && std::string_view(argv[1]) == "--pointer-claim")
        return TestPointerClaim();
    if (argc == 4 && std::string_view(argv[1]) == "--image-file-timing")
        return MeasureFrameImageStall(static_cast<unsigned>(std::stoul(argv[2])), static_cast<unsigned>(std::stoul(argv[3])));
    if (argc == 2 && std::string_view(argv[1]) == "--scene-manager")
        return TestSceneManager();
    if (argc == 2 && std::string_view(argv[1]) == "--pixel-images")
        return TestPixelImages() != 0 || TestImageSlotReuse() != 0 ? 1 : 0;
    if (argc == 2 && std::string_view(argv[1]) == "--canvas-images")
        return TestCanvasImages();
    if (argc == 2 && std::string_view(argv[1]) == "--file-images")
        return TestFileImages() != 0 || TestImageLoading() != 0 ? 1 : 0;
    if (argc == 2 && std::string_view(argv[1]) == "--image-leases")
        return TestImageLeaseDevice() != 0 || TestReleasedImageDevice() != 0 ? 1 : 0;
    if (argc == 2 && std::string_view(argv[1]) == "--image-mipmaps")
        return TestImageMipmaps();
    if (argc == 2 && std::string_view(argv[1]) == "--visual2d-pixels")
        return TestVisual2DPixels();
    const int cpuResult = TestCollisionAndVisual2D();
    const int audioResult = TestManagedPlayback() + TestAudioContracts();
    const int audioClockResult = TestAudioMixerClockEstimator();
    const int renderingResult = TestRenderSchedule() + TestImageMipChain() + TestImageFit() + TestImageLeases();
    const bool failed = cpuResult != 0 || audioResult != 0;
    return failed || audioClockResult != 0 || renderingResult != 0 ? 1 : 0;
}
