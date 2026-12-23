#pragma once

// File images read on the worker, with a device: a leased image draws nothing until it is read and its size is known
// at once, leases and steps share a read on its way, a lease that ends before its read, a fallback for a file that
// cannot be opened or goes away before it is read, a file that fails after its handle was given (one record, no
// draw), many files spread over frames, reading while the window is minimized, churn, and reads left at shutdown.
int TestImageLoading();
