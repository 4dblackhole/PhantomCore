#pragma once

// The mixer backend behind AudioSystem on the Offline output, and scripts whose mix is held against the one computed
// from the file. With a folder, every script's mix and the computed one are left there as raw stereo float (<backend>-<script>.f32) to look at.
int TestMixerBackend(const char* dumpFolder);
