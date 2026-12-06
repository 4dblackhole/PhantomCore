#pragma once

// File textures keep smaller levels (pixel textures and render targets do not); a file drawn far smaller than itself
// samples them (stripes average to grey, a transparent edge gets no dark rim); register/release stress returns the
// descriptor blocks; chain building and registration times are printed.
int TestImageMipmaps();
