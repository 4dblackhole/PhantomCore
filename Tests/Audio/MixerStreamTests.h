#pragma once

// Clips read in blocks (StreamAsyncBuffered) through the PhantomAudio backend: every sample, starts anywhere, a voice
// that waits, files let go of. Then the time and memory they take beside the FMOD backend's, reported.
int TestMixerStreams();
