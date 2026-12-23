#pragma once

// World Canvas planes while the texture heap has no descriptor for a render target: making one returns its reason
// and nothing ends, a new plane is not drawn (a development build draws its "NO SLOT" mark there) and the planes
// that have their targets are, the record gets one line while that lasts, the plane shows on the frame after a
// descriptor is released, and a plane whose Canvas changed size comes back by itself once its old target's
// descriptor returns. Also what the mark costs: a block at start in a development build, nothing in Release.
int TestPlaneTargets();
