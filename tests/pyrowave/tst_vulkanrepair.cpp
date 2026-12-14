#include "vulkanrepair.h"
#include <libplacebo/vulkan.h>

#include <array>
#include <cmath>
#include <cstdio>
#include <cstdlib>

static void require(bool ok, const char* message)
{
    if (!ok) {
        std::fprintf(stderr, "%s\n", message);
        std::exit(1);
    }
}

int main()
{
    auto logging = pl_log_default_params;
    logging.log_cb = pl_log_simple;
    logging.log_level = PL_LOG_WARN;
    auto log = pl_log_create(PL_API_VER, &logging);
    auto device = pl_vulkan_default_params;
    device.allow_software = true;
    auto vk = pl_vulkan_create(log, &device);
    require(vk, "Vulkan device");
    auto gpu = vk->gpu;
    auto renderer = pl_renderer_create(log, gpu);
    constexpr int width = 128, height = 64;
    pl_tex_params tex{};
    tex.w = width;
    tex.h = height;
    tex.format = pl_find_named_fmt(gpu, "rgba16");
    tex.renderable = tex.host_readable = true;
    pl_frame out{};
    out.num_planes = 1;
    out.planes[0].texture = pl_tex_create(gpu, &tex);
    require(renderer && out.planes[0].texture, "render target");
    out.planes[0].components = 4;
    for (int c = 0; c < 4; ++c) out.planes[0].component_mapping[c] = c;
    out.repr = pl_color_repr_rgb;
    out.color = pl_color_space_hdr10;
    out.crop = {0, 0, width, height};

    // An eight-pixel horizontal pan. Compare repaired pixels against
    // libplacebo's ordinary image at the corresponding source position.
    pl_frame frames[3]{};
    for (int i = 0; i < 3; ++i) {
        auto& frame = frames[i];
        frame.color = out.color;
        frame.crop = out.crop;
        frame.repr = pl_color_repr_hdtv;
        frame.repr.sys = PL_COLOR_SYSTEM_BT_2020_NC;
        frame.repr.bits.color_depth = frame.repr.bits.sample_depth = 16;
        frame.num_planes = 3;
        for (int c = 0; c < 3; ++c) {
            std::array<uint16_t, width * height> data;
            for (int p = 0; p < width * height; ++p) {
                data[p] = c ? 32768 : i == 2 ? 60000 : 12000 + (p % width - i * 8) * 320;
            }
            tex = {};
            tex.w = width;
            tex.h = height;
            tex.format = pl_find_named_fmt(gpu, "r16");
            tex.sampleable = true;
            tex.initial_data = data.data();
            frame.planes[c].texture = pl_tex_create(gpu, &tex);
            require(frame.planes[c].texture, "plane");
            frame.planes[c].components = 1;
            frame.planes[c].component_mapping[0] = c;
        }
    }
    VulkanJudderRepair repair;
    AVBufferRef* owner = av_buffer_alloc(1);
    auto draw = [&](unsigned seq, int image, float phase, bool expected) {
        auto params = pl_render_fast_params;
        repair.prepare(frames[image], owner, seq, phase, true, params);
        require(pl_render_image(renderer, &frames[image], &out, &params), "render");
        require(repair.finish(true) == expected, "unexpected reconstruction state");
        std::array<uint16_t, width * height * 4> pixels;
        pl_tex_transfer_params transfer{};
        transfer.tex = out.planes[0].texture;
        transfer.ptr = pixels.data();
        require(pl_tex_download(gpu, &transfer), "readback");
        return pixels;
    };
    const int center = (width * 32 + 64) * 4;
    const auto plain = draw(0, 1, 0, false);
    draw(1, 0, 0, false);
    const auto interp = draw(2, 1, .75f, true);
    draw(3, 0, 0, false);
    const auto forward = draw(4, 1, 1.25f, true);
    std::printf("PQ pan center: original %u, interpolation %u, forward %u\n",
                plain[center], interp[center], forward[center]);
    require(std::abs(interp[center] - plain[center+8]) < 32, "interpolation");
    require(std::abs(forward[center] - plain[center-8]) < 32, "forward");
    require(interp[0] == plain[0], "border");
    const auto cut = draw(5, 2, .75f, true);
    require(cut == draw(6, 2, 0, false), "scene cut");
    require(plain == draw(8, 1, .75f, false), "sequence gap");
    repair.reset();
    require(plain == draw(9, 1, .75f, false), "reset");
    repair.reset();
    require(av_buffer_get_ref_count(owner) == 1, "slot leak");
    av_buffer_unref(&owner);
    for (auto& frame : frames)
        for (int i = 0; i < 3; ++i) pl_tex_destroy(gpu, &frame.planes[i].texture);
    pl_tex_destroy(gpu, &out.planes[0].texture);
    pl_renderer_destroy(&renderer);
    pl_vulkan_destroy(&vk);
    pl_log_destroy(&log);
}
