#pragma once

// Image leases on the D3D12 renderer: filling the texture descriptors with leased images, releasing them all and
// filling again, many lease/release cycles, and the count of draws of released images (UnknownImageDraws).
int TestImageLeaseDevice();
