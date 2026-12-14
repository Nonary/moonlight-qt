#pragma once

#include <QByteArray>
#include <libplacebo/renderer.h>
#include <libplacebo/shaders/custom.h>
extern "C" {
#include <libavutil/buffer.h>
}

// One instance per renderer, used only on its presentation thread. Keep a
// reference to the decoder slot, never a copy of the rendered image or HUD.
class VulkanJudderRepair {
public:
    VulkanJudderRepair();
    ~VulkanJudderRepair();
    VulkanJudderRepair(const VulkanJudderRepair&) = delete;
    VulkanJudderRepair& operator=(const VulkanJudderRepair&) = delete;

    void reset();
    void prepare(const pl_frame& source, AVBufferRef* owner, uint32_t sequence,
                 float phase, bool retain, pl_render_params& params);
    bool finish(bool rendered);

private:
    pl_hook_res apply(const pl_hook_params& params);

    QByteArray m_Shader;
    QByteArray m_Search;
    pl_hook m_Hook{};
    const pl_hook* m_Hooks[1] = { &m_Hook };
    AVBufferRef* m_PreviousOwner = nullptr;
    AVBufferRef* m_CurrentOwner = nullptr;
    pl_frame m_Previous{};
    pl_frame m_Current{};
    uint32_t m_Sequence = 0;
    float m_Phase = 0;
    bool m_Applied = false;
};
