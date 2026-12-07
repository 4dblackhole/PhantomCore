#pragma once

// Sample voices restart on the next FMOD channel of their SampleChannelRing (SampleChannelRingSize at once).
// Runs on the NoSound output, whose mixer still plays in real time, so nothing is heard.
int TestSampleChannels();
