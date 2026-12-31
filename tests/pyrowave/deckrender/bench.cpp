#include "pyrowavedecoder.h"
#include "fsr/vulkanrepair.h"
#include "vulkantiming.h"
#include "pyrowaveplacebo.h"
#include <chrono>
#include <thread>
#include <SDL.h>
#include <SDL_vulkan.h>
#include <fstream>
#include <cstdio>
#include <cstdlib>
#include <iterator>
#include <memory>
#include <vector>

static void require(bool ok, const char* message)
{
    if (!ok) {
        std::fprintf(stderr, "%s\n", message);
        std::exit(1);
    }
}

int main(int argc, char** argv)
{
    if (argc != 4) return 2;
    const int frames = std::atoi(argv[3]);
    std::ifstream input(argv[1], std::ios::binary);
    std::vector<uint8_t> records{std::istreambuf_iterator<char>(input), {}};
    require(!records.empty() && frames > 0, "missing records or frame count");
    std::vector<uint8_t> alternate;
    if (auto name = std::getenv("PW_ALTERNATE")) {
        std::ifstream file(name, std::ios::binary);
        alternate.assign(std::istreambuf_iterator<char>(file), {});
        require(!alternate.empty(), "missing alternate records");
    }
    const int stressDraws = std::getenv("PW_EXTRA_DRAWS") ? std::atoi(std::getenv("PW_EXTRA_DRAWS")) : 0;
    require(stressDraws >= 0 && stressDraws <= 4, "invalid stress draw count");
    const bool aligned = std::getenv("PW_ALIGN_SUBMIT") != nullptr;
    const int sceneHold = std::getenv("PW_SCENE_HOLD") ? std::atoi(std::getenv("PW_SCENE_HOLD")) : 1;
    require(sceneHold >= 1 && sceneHold <= 12, "invalid scene hold count");
    const bool fsr = std::getenv("PW_FSR") != nullptr;
    const int fps = std::getenv("PW_FPS") ? std::atoi(std::getenv("PW_FPS")) : 116;
    require(fps == 116 || fps == 120, "PW_FPS must be 116 or 120");
    bool wsi = std::getenv("PW_WSI");
    bool paced = wsi || std::getenv("PW_PACED");
    SDL_Window* window = nullptr;
    auto instParams = pl_vk_inst_default_params;
    std::vector<const char*> extensions;
    if (wsi) {
        require(SDL_Init(SDL_INIT_VIDEO) == 0, "SDL video");
        window = SDL_CreateWindow("PyroWave benchmark", 0, 0, 3840, 2160,
                                   SDL_WINDOW_VULKAN | SDL_WINDOW_FULLSCREEN_DESKTOP);
        require(window, SDL_GetError());
        unsigned count = 0;
        require(SDL_Vulkan_GetInstanceExtensions(window, &count, nullptr), "SDL Vulkan extensions");
        extensions.resize(count);
        require(SDL_Vulkan_GetInstanceExtensions(window, &count, extensions.data()), "SDL Vulkan extension list");
        extensions.push_back(VK_EXT_SWAPCHAIN_COLOR_SPACE_EXTENSION_NAME);
        instParams.extensions = extensions.data();
        instParams.num_extensions = extensions.size();
    }
    auto log = pl_log_create(PL_API_VER, nullptr);
    auto instance = pl_vk_inst_create(log, &instParams);
    require(instance, "Vulkan instance");
    auto params = pl_vulkan_default_params;
    params.instance = instance->instance;
    params.get_proc_addr = instance->get_proc_addr;
    params.features = PyroWavePlaceboPool::requestedFeatures();
    VkSurfaceKHR surface{};
    if (wsi) {
        require(SDL_Vulkan_CreateSurface(window, instance->instance, &surface), SDL_GetError());
        params.surface = surface;
    }
    VulkanTiming timing;
    const char* extension = VK_GOOGLE_DISPLAY_TIMING_EXTENSION_NAME;
    if (wsi) {
        params.get_proc_addr = VulkanTiming::bridge(params.get_proc_addr);
        params.opt_extensions = &extension;
        params.num_opt_extensions = 1;
    }
    auto vk = pl_vulkan_create(log, &params);
    require(vk && PyroWavePlaceboPool::supported(vk), "Vulkan shared decoder device");
    if (wsi) require(timing.initialize(vk->device), "compositor timing unavailable");
    auto renderer = pl_renderer_create(log, vk->gpu);
    pl_tex_params targetParams{};
    targetParams.w = 3840;
    targetParams.h = 2160;
    targetParams.format = pl_find_named_fmt(vk->gpu, "rgba16");
    targetParams.renderable = targetParams.host_readable = true;
    auto target = pl_tex_create(vk->gpu, &targetParams);
    require(renderer && target, "4K render target");
    pl_swapchain swapchain{};
    if (wsi) {
        pl_vulkan_swapchain_params swap{};
        swap.surface = surface;
        // Match the FIFO swapchain negotiated by Moonlight's SteamOS HDR presenter.
        // Set PW_PRESENT_MODE=mailbox to reproduce the replacement experiment.
        const char* selectedMode = std::getenv("PW_PRESENT_MODE");
        const bool mailbox = selectedMode && std::string(selectedMode) == "mailbox";
        require(!selectedMode || mailbox || std::string(selectedMode) == "fifo", "invalid PW_PRESENT_MODE");
        swap.present_mode = mailbox ? VK_PRESENT_MODE_MAILBOX_KHR : VK_PRESENT_MODE_FIFO_KHR;
        std::fprintf(stderr, "Gamescope present mode: %s\n", mailbox ? "mailbox" : "fifo");
        swap.swapchain_depth = 2;
        swapchain = pl_vulkan_create_swapchain(vk, &swap);
        require(swapchain, "swapchain");
        pl_swapchain_colorspace_hint(swapchain, &pl_color_space_hdr10);
        int width = 3840, height = 2160;
        require(pl_swapchain_resize(swapchain, &width, &height) && width == 3840 && height == 2160, "4K swapchain");
    }
    std::mutex lock;
    {
        PyroWavePlaceboPool pool(instance, vk, lock);
        VulkanJudderRepair repair;
        PyroWaveDecoder client;
        PyroWaveDecoder::Config config{};
        config.width = 3840;
        config.height = 2160;
        config.chroma444 = config.tenBit = config.requireSharedOutput = true;
        config.vulkanPool = &pool;
        require(client.initialize(config, nullptr), "initialize client");
        AVFrame* frame = av_frame_alloc();
        require(frame, "frame");
        using Clock = std::chrono::steady_clock;
        Clock::time_point origin;
        for (int i = -12; i < frames; ++i) {
            if (i == 0) origin = Clock::now();
            if (i >= 0 && paced)
                std::this_thread::sleep_until(origin + std::chrono::nanoseconds(1000000000LL * i / fps));
            if (wsi) SDL_PumpEvents();
            auto& encoded = !alternate.empty() && ((i + 12) / sceneHold) % 2 != 0 ? alternate : records;
            auto start = Clock::now();
            if (!client.decode(encoded.data(), encoded.size(), {}, 0, frame))
                require(false, client.lastError().c_str());
            require(frame->format == AV_PIX_FMT_YUV444P16, "unexpected output format");
            frame->color_primaries = AVCOL_PRI_BT2020;
            frame->color_trc = AVCOL_TRC_SMPTE2084;
            frame->colorspace = AVCOL_SPC_BT2020_NCL;
            frame->color_range = AVCOL_RANGE_MPEG;
            require(pool.waitForFrame(frame, 5000000000ULL) == VK_SUCCESS, "decode timeout");
            auto decoded = Clock::now();
            pl_frame source{}, out{};
            require(pool.mapFrame(frame, &source), "map");
            out.num_planes = 1;
            out.planes[0].texture = target;
            out.planes[0].components = 4;
            for (int c = 0; c < 4; ++c) out.planes[0].component_mapping[c] = c;
            out.repr = pl_color_repr_rgb;
            out.color = pl_color_space_hdr10;
            out.crop = {0, 0, 3840, 2160};
            // Deterministic competing GPU work, used only for the pressure sweep.
            for (int extra = 0; extra < stressDraws; ++extra)
                require(pl_render_image(renderer, &source, &out, &pl_render_fast_params), "pressure draw");
            if (wsi) {
                pl_swapchain_frame next{};
                pl_swapchain_swap_buffers(swapchain);
                require(pl_swapchain_start_frame(swapchain, &next), "acquire");
                pl_frame_from_swapchain(&out, &next);
                if (i == 0 || i == -12)
                    std::fprintf(stderr, "swapchain %dx%d %s depth=%d prim=%d transfer=%d\n",
                                 next.fbo->params.w, next.fbo->params.h, next.fbo->params.format->name,
                                 out.repr.bits.color_depth, int(out.color.primaries), int(out.color.transfer));
                if (i >= 0) require(out.color.transfer == PL_COLOR_TRC_PQ && out.repr.bits.color_depth >= 10, "HDR10 swapchain required");
            }
            auto render = pl_render_fast_params;
            if (fsr) {
                repair.prepare(source, frame->buf[0], uint32_t(i + 12),
                               i % 2 ? .75f : 1.25f, true, render);
            }
            require(pl_render_image(renderer, &source, &out, &render), "HDR draw");
            if (fsr) require(repair.finish(true) == (i != -12), "FSR dispatch");
            if (wsi && aligned) {
                pl_gpu_flush(vk->gpu);
                if (i >= 0)
                    std::this_thread::sleep_until(origin + std::chrono::nanoseconds(1000000000LL * i / fps + 7500000));
            }
            if (wsi) {
                timing.begin(i + 13);
                require(pl_swapchain_submit_frame(swapchain), "submit");
                VrrPresentFeedback feedback{};
                feedback.presented = true;
                timing.finish(feedback);
            }
            else pl_gpu_finish(vk->gpu);
            auto finished = Clock::now();
            if (i >= 0) {
                using Ms = std::chrono::duration<double,std::milli>;
                std::printf("%d,%.6f,%.6f,%.6f\n", i, Ms(decoded-start).count(), Ms(finished-start).count(), Ms(finished-origin).count());
            }
            if (i + 1 == frames && std::string(argv[2]) != "-") {
                std::ofstream pixels(argv[2], std::ios::binary);
                for (int index = 0; index < 4; ++index) {
                    pl_tex_transfer_params download{};
                    download.tex = index < 3 ? source.planes[index].texture : target;
                    std::vector<uint8_t> raw(3840ul * 2160 * download.tex->params.format->texel_size);
                    download.ptr = raw.data();
                    require(pl_tex_download(vk->gpu, &download), "pixel readback");
                    pixels.write(reinterpret_cast<const char*>(raw.data()), raw.size());
                }
                require(bool(pixels), "save pixels");
            }
            av_frame_unref(frame);
        }
        av_frame_free(&frame);
    }
    pl_tex_destroy(vk->gpu, &target);
    pl_renderer_destroy(&renderer);
    std::fprintf(stderr,"timing submits=%llu returned=%llu emitted=%llu\n",
        (unsigned long long)timing.statistics().submissions,
        (unsigned long long)timing.statistics().returned,
        (unsigned long long)timing.statistics().emitted);
    pl_swapchain_destroy(&swapchain);
    pl_vulkan_destroy(&vk);
    if (surface) {
        auto destroySurface = reinterpret_cast<PFN_vkDestroySurfaceKHR>(instance->get_proc_addr(instance->instance, "vkDestroySurfaceKHR"));
        destroySurface(instance->instance, surface, nullptr);
    }
    pl_vk_inst_destroy(&instance);
    pl_log_destroy(&log);
    if (window) SDL_DestroyWindow(window);
    if (wsi) SDL_Quit();
}
