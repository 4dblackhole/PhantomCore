#pragma once

// RenderContext::SaveImageFile on a hidden window: frame pixels in the PNG, a size change between saves, Busy past
// MaxPendingFrameImageFiles, a cancelled frame, every save finished when Run returns, no temporary file left.
int TestImageFileSaves();

// Measures how long the render loop is held by a frame image: ReadImage (the image comes back to the caller) against
// SaveImageFile (written on the engine's writer thread), at width x height. Prints a table; fails only on errors.
int MeasureFrameImageStall(unsigned width, unsigned height);
