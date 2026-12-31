#pragma once

#include <cstdint>
#include <cstring>

extern "C" {
#include <libavcodec/avcodec.h>
}

#ifdef AV_CODEC_FLAG_COPY_OPAQUE
namespace FrameCaptureTimestamp {
inline constexpr char Tag = 0;
struct Stamp {
    const void* tag;
    uint64_t hostUs;
};

inline void attach(AVPacket* packet, uint64_t hostUs)
{
    if (!hostUs || packet->opaque_ref) return;
    packet->opaque_ref = av_buffer_alloc(sizeof(Stamp));
    if (packet->opaque_ref) {
        const Stamp stamp{&Tag, hostUs};
        std::memcpy(packet->opaque_ref->data, &stamp, sizeof(stamp));
    }
}

inline uint64_t take(AVFrame* frame)
{
    if (!frame->opaque_ref || frame->opaque_ref->size != sizeof(Stamp)) return 0;
    Stamp stamp;
    std::memcpy(&stamp, frame->opaque_ref->data, sizeof(stamp));
    if (stamp.tag != &Tag) return 0;
    av_buffer_unref(&frame->opaque_ref);
    return stamp.hostUs;
}
} // namespace FrameCaptureTimestamp
#endif
