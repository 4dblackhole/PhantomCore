#include "System/MediaRuntime.h"

#include <Windows.h>
#include <mfapi.h>

#pragma comment(lib, "mfplat.lib")
#pragma comment(lib, "ole32.lib")

namespace PhantomCore
{
namespace
{
    // Media Foundation counts MFStartup calls: the call that starts it from zero creates its work queues, and the
    // last MFShutdown tears them down, leaving thread pool handles behind each time. One reference taken after the
    // first work's own and held until process exit turns every later pair into a count change.
    class MediaPlatformReference
    {
    public:
        // Best effort: without the held reference the work still runs, starting and stopping per piece.
        static void Hold() noexcept
        {
            static const MediaPlatformReference reference;
        }
        // Runs at process exit (static destruction, after the engine's main-thread apartment has ended and its
        // workers have finished). Like each piece's own MFShutdown, it runs inside the multithreaded apartment.
        ~MediaPlatformReference()
        {
            if (!held_)
                return;
            const auto com = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
            MFShutdown();
            if (SUCCEEDED(com))
                CoUninitialize();
        }
        MediaPlatformReference(const MediaPlatformReference&) = delete;
        MediaPlatformReference& operator=(const MediaPlatformReference&) = delete;

    private:
        MediaPlatformReference() noexcept : held_(SUCCEEDED(MFStartup(MF_VERSION))) {}
        bool held_{};
    };
}

MediaRuntime::MediaRuntime()
{
    const HRESULT com = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    ownsCom_ = SUCCEEDED(com);
    // A thread already in another apartment model still runs Media Foundation.
    if (FAILED(com) && com != RPC_E_CHANGED_MODE)
    {
        result_ = com;
        return;
    }
    result_ = MFStartup(MF_VERSION);
    started_ = SUCCEEDED(result_);
    // Each piece keeps its own reference as well, so one still running at process exit outlives the held
    // reference's MFShutdown.
    if (started_)
        MediaPlatformReference::Hold();
}

MediaRuntime::~MediaRuntime()
{
    if (started_)
        MFShutdown();
    if (ownsCom_)
        CoUninitialize();
}

} // namespace PhantomCore
