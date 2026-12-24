#pragma once

// The mixer backend behind AudioSystem on the Offline output, and the same scripts through FMOD for comparison.
// With a folder, every script's mix is left there as raw stereo float (<backend>-<script>.f32) to look at.
int TestMixerBackend(const char* dumpFolder);
