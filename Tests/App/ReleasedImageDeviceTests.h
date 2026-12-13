#pragma once

// The renderer's kept file images (EngineConfig::releasedImages) on a real device: taken again without a read, outdated
// files, shared slots, the frame ring, the limits under churn and the descriptor blocks running low.
int TestReleasedImageDevice();
