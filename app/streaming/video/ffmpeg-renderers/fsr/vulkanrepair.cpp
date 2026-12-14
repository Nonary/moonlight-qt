#include "vulkanrepair.h"

#include <QFile>
#include <libplacebo/dispatch.h>

namespace {
QByteArray loadShader(const char* path)
{
    QFile file(QString::fromLatin1(path));
    return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray();
}

pl_shader_desc sample(const char* name, pl_tex texture, bool linear = true)
{
    pl_shader_desc result{};
    result.desc.name = name;
    result.desc.type = PL_DESC_SAMPLED_TEX;
    result.binding.object = texture;
    result.binding.sample_mode = linear ? PL_TEX_SAMPLE_LINEAR : PL_TEX_SAMPLE_NEAREST;
    result.binding.address_mode = PL_TEX_ADDRESS_CLAMP;
    return result;
}
}

VulkanJudderRepair::VulkanJudderRepair()
{
    auto source = loadShader(":/fsr/vulkan.glsl");
    const auto ffx = loadShader(":/fsr/ffx_frameinterpolation.h");
    if (source.isEmpty() || ffx.isEmpty()) return;
    m_Shader = source.replace("#include \"ffx_frameinterpolation.h\"", ffx);
    m_Search = "#define MOTION\n" + m_Shader;
    m_Hook.stages = PL_HOOK_RGB;
    // Replace the RGB stage on corrected pictures. Appending to the existing
    // shader would bind the same decoder textures twice in a single pass.
    m_Hook.input = PL_HOOK_SIG_NONE;
    m_Hook.signature = 0x5057465352330001ULL;
    m_Hook.priv = this;
    m_Hook.hook = [](void* priv, const pl_hook_params* params) {
        return static_cast<VulkanJudderRepair*>(priv)->apply(*params);
    };
}

VulkanJudderRepair::~VulkanJudderRepair()
{
    reset();
}

void VulkanJudderRepair::reset()
{
    av_buffer_unref(&m_CurrentOwner);
    av_buffer_unref(&m_PreviousOwner);
}

void VulkanJudderRepair::prepare(const pl_frame& source, AVBufferRef* owner, uint32_t sequence,
                                  float phase, bool retain, pl_render_params& params)
{
    m_Applied = false;
    if (!retain || !owner || source.num_planes != 3 || m_Shader.isEmpty()) {
        reset();
        return;
    }
    m_Current = source;
    m_CurrentOwner = av_buffer_ref(owner);
    const bool consecutive = sequence == m_Sequence + 1;
    m_Sequence = sequence;
    if (!m_CurrentOwner || !m_PreviousOwner || !consecutive || !(phase >= .5f && phase <= 1.25f) ||
            phase == 1.f || !pl_color_repr_equal(&source.repr, &m_Previous.repr) ||
            !pl_color_space_equal(&source.color, &m_Previous.color)) return;
    for (int i = 0; i < 3; ++i) {
        const auto& prev = m_Previous.planes[i].texture->params;
        const auto& curr = source.planes[i].texture->params;
        if (prev.w != curr.w || prev.h != curr.h || prev.format != curr.format ||
                !(curr.format->caps & PL_FMT_CAP_LINEAR)) return;
    }
    m_Phase = phase;
    params.hooks = m_Hooks;
    params.num_hooks = 1;
}

bool VulkanJudderRepair::finish(bool rendered)
{
    // Once both sets of reads have been recorded, the pool's next
    // pl_vulkan_hold_ex orders any reuse after them on the GPU.
    av_buffer_unref(&m_PreviousOwner);
    if (!rendered) av_buffer_unref(&m_CurrentOwner);
    m_PreviousOwner = m_CurrentOwner;
    m_CurrentOwner = nullptr;
    m_Previous = m_Current;
    return rendered && m_Applied;
}

pl_hook_res VulkanJudderRepair::apply(const pl_hook_params& p)
{
    const auto* prev = m_Previous.planes;
    const auto* curr = m_Current.planes;
    const auto& luma = curr[0].texture->params;
    const int tile = luma.w > 1920 || luma.h > 1080 ? 32 : 16;
    const auto field = p.get_tex(p.priv, (luma.w + tile - 1) / tile, (luma.h + tile - 1) / tile);
    if (!field) return {};

    const pl_shader_desc textures[] = {
        sample("prevY", prev[0].texture), sample("curY", curr[0].texture),
        sample("prevU", prev[1].texture), sample("curU", curr[1].texture),
        sample("prevV", prev[2].texture), sample("curV", curr[2].texture),
        sample("field", field, false)
    };
    pl_custom_shader search{};
    search.description = "PyroWave tile motion";
    search.header = m_Search.constData();
    search.body = "color = estimateMotion();";
    search.output = PL_SHADER_SIG_COLOR;
    search.descriptors = textures;
    search.num_descriptors = 2;
    auto shader = pl_dispatch_begin(p.dispatch);
    if (!pl_shader_custom(shader, &search)) {
        pl_dispatch_abort(p.dispatch, &shader);
        return {};
    }
    pl_dispatch_params dispatch{};
    dispatch.shader = &shader;
    dispatch.target = field;
    if (!pl_dispatch_finish(p.dispatch, &dispatch)) return {};

    // Match libplacebo's range and YUV matrix for both SDR and PQ. The
    // existing image shader still handles output mapping, scaling and HUD.
    auto repr = m_Current.repr;
    const auto rgb = pl_color_repr_decode(&repr, nullptr);
    const pl_shader_var vars[] = {
        {pl_var_float("phase"), &m_Phase, true},
        {pl_var_vec3("rowR"), rgb.mat.m[0], false},
        {pl_var_vec3("rowG"), rgb.mat.m[1], false},
        {pl_var_vec3("rowB"), rgb.mat.m[2], false},
        {pl_var_vec3("biasRGB"), rgb.c, false}
    };
    static const float corners[4][2] = {{0,0}, {1,0}, {0,1}, {1,1}};
    pl_shader_va uv{};
    uv.attr.name = "repairUV";
    uv.attr.fmt = pl_find_vertex_fmt(p.gpu, PL_FMT_FLOAT, 2);
    if (!uv.attr.fmt) return {};
    for (int i = 0; i < 4; ++i) uv.data[i] = corners[i];

    pl_custom_shader repair{};
    repair.description = "FSR Frame Smoothing";
    repair.output_w = luma.w;
    repair.output_h = luma.h;
    repair.header = m_Shader.constData();
    repair.body = "ivec2 pixel = ivec2(repairUV * MotionSize());"
                  "color = reconstruct(pixel, repairUV) ? repaired : vec4(original(pixel, repairUV), 1);";
    repair.output = PL_SHADER_SIG_COLOR;
    repair.descriptors = textures;
    repair.num_descriptors = int(std::size(textures));
    repair.variables = vars;
    repair.num_variables = int(std::size(vars));
    repair.vertex_attribs = &uv;
    repair.num_vertex_attribs = 1;
    shader = pl_dispatch_begin(p.dispatch);
    if (!pl_shader_custom(shader, &repair)) {
        pl_dispatch_abort(p.dispatch, &shader);
        return {};
    }
    m_Applied = true;
    pl_hook_res result{};
    result.output = PL_HOOK_SIG_COLOR;
    result.sh = shader;
    result.repr = p.repr;
    result.color = p.color;
    result.components = p.components;
    result.rect = p.rect;
    return result;
}
