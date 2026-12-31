#pragma once

// Only the decoder configuration and pending queue are needed by the renderer.
struct OPUS_MULTISTREAM_CONFIGURATION {
    int sampleRate;
    int samplesPerFrame;
    int channelCount;
};
using POPUS_MULTISTREAM_CONFIGURATION = OPUS_MULTISTREAM_CONFIGURATION*;

int LiGetPendingAudioDuration();
