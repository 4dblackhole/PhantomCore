#pragma once

// Image leases (ScreenVisual2DManager::TryLeaseImage and friends) on a renderer without a device: counts, moves,
// aliases, pixel images, the frozen registration API beside them, and shutdown with live leases.
int TestImageLeases();
