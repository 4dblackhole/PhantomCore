#pragma once

// The mixer backend and its devices. First with an output the test steers (devices that come, go, change order and
// refuse to open; no sound), then through WASAPI on this PC's devices (a quiet tone; skipped when there is none).
int TestMixerDevices();
