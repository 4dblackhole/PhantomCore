#pragma once

// What a video export is made of: frames drawn off screen, sound mixed offline and the MP4 file that takes both.
int TestOffscreenFrames();
int TestOfflineAudio();
// kept: where a copy of the checked video stays, or null.
int TestVideoFiles(const char* kept);
