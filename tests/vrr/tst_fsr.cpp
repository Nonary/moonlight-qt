// Exercise the same resources and video pass as D3D11VA without a window.
#undef NDEBUG
#include <cassert>
#include <cstdio>
#include <initializer_list>
#include "../../app/streaming/video/ffmpeg-renderers/fsr/d3d11repair.h"

using Microsoft::WRL::ComPtr;

static uint32_t pixel(int x, int y, bool ten)
{
    unsigned n = unsigned(x + y * 1021) * 2654435761u;
    uint32_t v = 75 + ((n >> 24) ^ (n >> 16)) % 87;
    return ten ? 0xc0000000u | v * 4 * 0x100401 : 0xff000000u | v * 0x10101;
}

int main()
{
    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11DeviceContext> ctx;
    assert(SUCCEEDED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, nullptr, 0,
                                      D3D11_SDK_VERSION, &device, nullptr, &ctx)));
    D3D11JudderRepair repair;
    assert(repair.initialize(device.Get()));
    ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    D3D11_SAMPLER_DESC sampler{};
    sampler.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
    sampler.AddressU = sampler.AddressV = sampler.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
    sampler.ComparisonFunc = D3D11_COMPARISON_NEVER;
    sampler.MaxAnisotropy = 1;
    ComPtr<ID3D11SamplerState> state;
    assert(SUCCEEDED(device->CreateSamplerState(&sampler, &state)));
    ctx->PSSetSamplers(0, 1, state.GetAddressOf());

    constexpr int W = 256, H = 128;
    for (bool ten : {false, true}) {
        D3D11_TEXTURE2D_DESC desc{};
        desc.Width = W;
        desc.Height = H;
        desc.MipLevels = desc.ArraySize = desc.SampleDesc.Count = 1;
        desc.Format = ten ? DXGI_FORMAT_R10G10B10A2_UNORM : DXGI_FORMAT_R8G8B8A8_UNORM;
        desc.BindFlags = D3D11_BIND_RENDER_TARGET;
        ComPtr<ID3D11Texture2D> back, staging;
        ComPtr<ID3D11RenderTargetView> target;
        assert(SUCCEEDED(device->CreateTexture2D(&desc, nullptr, &back)));
        assert(SUCCEEDED(device->CreateRenderTargetView(back.Get(), nullptr, &target)));
        desc.BindFlags = 0;
        desc.Usage = D3D11_USAGE_STAGING;
        desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        assert(SUCCEEDED(device->CreateTexture2D(&desc, nullptr, &staging)));

        auto draw = [&](int sequence, int offset, float phase, int expected) {
            uint32_t pixels[W * H];
            for (int i = 0; i < W * H; ++i)
                pixels[i] = pixel(i % W - offset, i / W, ten);
            ctx->UpdateSubresource(back.Get(), 0, nullptr, pixels, W * 4, 0);
            ctx->OMSetRenderTargets(1, target.GetAddressOf(), nullptr);
            const bool ran = repair.draw(ctx.Get(), target.Get(), sequence, phase);
            assert(ran == (expected != offset));
            ctx->OMSetRenderTargets(0, nullptr, nullptr);
            ctx->CopyResource(staging.Get(), back.Get());
            D3D11_MAPPED_SUBRESOURCE map{};
            assert(SUCCEEDED(ctx->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &map)));
            int matches = 0;
            for (int y = 16; y < H - 16; ++y) {
                auto row = reinterpret_cast<const uint32_t*>(
                    static_cast<const char*>(map.pData) + y * map.RowPitch);
                for (int x = 16; x < W - 16; ++x)
                    matches += row[x] == pixel(x - expected, y, ten);
            }
            ctx->Unmap(staging.Get(), 0);
            const int total = (W - 32) * (H - 32);
            std::printf("%d-bit phase %.2f: %d/%d pixels\n", ten ? 10 : 8, phase, matches, total);
            assert(ran ? matches * 100 > 95 * total : matches == total);
        };
        draw(1, 0, 0.75f, 0);
        draw(2, 8, 0.75f, 6);
        draw(3, 16, 1.25f, 18); // Must reference the original at 8, never the output at 6.
        draw(5, 24, 0.75f, 24);
        draw(6, 32, 0, 32);
        repair.resetHistory();
        draw(7, 40, 0.75f, 40);
    }
}
