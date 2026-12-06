#pragma once

// Image leases (ScreenVisual2DManager::TryLeaseImage and friends) on a renderer without a device: counts, moves,
// aliases (also of an earlier run's lease), pixel images, and shutdown with live leases and its report.
int TestImageLeases();
