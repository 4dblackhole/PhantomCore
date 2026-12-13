#pragma once

// When a released image slot takes another image, on a real device: not before the GPU finished the frames that may
// sample it, then at once, also while nothing is rendered.
int TestImageSlotReuse();
