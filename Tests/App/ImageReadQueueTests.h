#pragma once

// The worker that reads image files for textures, without a device: the order and content of finished reads, a
// fallback file, cancelling a read in every state, the limit on finished pixels that wait, and many reads started,
// cancelled and taken in a changing order.
int TestImageReadQueue();
