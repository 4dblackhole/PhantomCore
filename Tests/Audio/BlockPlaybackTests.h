#pragma once

// Plays a source in blocks of a few seconds and compares what comes out of the mixer with the source (an MP3 or OGG of
// the fixture's format family, or the given file), sample by sample, across every change of the blocks.
int TestBlockPlayback(const char* source);
