#pragma once

namespace PhantomCore
{
// COM and Media Foundation on this thread for one piece of work (decoding a sound file, writing a video file), ended
// as it goes. The public header does not include it.
class MediaRuntime final
{
public:
    MediaRuntime();
    ~MediaRuntime();
    MediaRuntime(const MediaRuntime&) = delete;
    MediaRuntime& operator=(const MediaRuntime&) = delete;

    // The HRESULT of what did not start (Media Foundation is missing on Windows N editions without the Media Feature
    // Pack), or S_OK.
    [[nodiscard]] long Result() const noexcept { return result_; }

private:
    bool ownsCom_{}, started_{};
    long result_{};
};

} // namespace PhantomCore
