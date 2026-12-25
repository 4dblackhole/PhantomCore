#pragma once

// Clips the mixer backend reads in blocks (StreamAsyncBuffered): the samples, starting elsewhere, letting go of the
// file, and the time and memory beside the FMOD backend. Nothing is heard.
int TestMixerStreams();
