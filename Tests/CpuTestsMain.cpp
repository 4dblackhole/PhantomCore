#include "App/ImageFileDecodingTests.h"
#include "App/ImageFileEncodingTests.h"
#include "App/ImageFitTests.h"
#include "App/ImageLeaseTests.h"
#include "App/ImageMipChainTests.h"
#include "App/RenderScheduleTests.h"
#include "App/TextMessageTests.h"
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

int main()
{
    ReportTestFailuresWithoutWindows();
    const int cpuResult = TestCollisionAndVisual2D();
    const int audioClockResult = TestAudioMixerClockEstimator() + TestSampleChannelRing();
    const int renderingResult = TestRenderSchedule() + TestImageMipChain() + TestImageFit() + TestImageFileDecoding() +
                                TestImageFileEncoding() +
                                TestImageLeases();
    const int textResult = TestCaretGeometry() + TestTextEditBoundaries() + TestTextEditBuffer() + TestTextMessages() +
                           TestVisual2DTextField() + TestVisual2DControls() + TestVisual2DDropdown() +
                           TestVisual2DButtons() +
                           TestVisual2DHints() + TestVisual2DModal();
    const bool engineFailed = cpuResult != 0 || audioClockResult != 0;
    return engineFailed || renderingResult != 0 || textResult != 0 ? 1 : 0;
}
