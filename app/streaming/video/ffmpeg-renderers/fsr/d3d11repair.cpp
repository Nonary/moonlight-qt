#include "d3d11repair.h"
#include <d3dcompiler.h>
#include <QFile>
#include <QDebug>
#include <utility>

using Microsoft::WRL::ComPtr;

bool D3D11JudderRepair::initialize(ID3D11Device* device)
{
    QFile shader(":/fsr/video.hlsl"), amd(":/fsr/ffx_frameinterpolation.h");
    if (!shader.open(QIODevice::ReadOnly) || !amd.open(QIODevice::ReadOnly)) return false;
    QByteArray source = shader.readAll();
    source.replace("#include \"ffx_frameinterpolation.h\"", amd.readAll());
    ComPtr<ID3DBlob> code;
    const auto compile = [&](const char* entry, const char* profile) {
        ComPtr<ID3DBlob> error;
        const HRESULT hr = D3DCompile(source.constData(), source.size(), "video.hlsl",
            nullptr, nullptr, entry, profile, D3DCOMPILE_ENABLE_STRICTNESS, 0,
            code.ReleaseAndGetAddressOf(), &error);
        if (FAILED(hr) && error) qWarning() << static_cast<const char*>(error->GetBufferPointer());
        return SUCCEEDED(hr);
    };
    D3D11_BUFFER_DESC cb{};
    cb.ByteWidth = 16;
    cb.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    return SUCCEEDED(device->CreateBuffer(&cb, nullptr, &m_Phase)) &&
        compile("vertex", "vs_5_0") &&
        SUCCEEDED(device->CreateVertexShader(code->GetBufferPointer(), code->GetBufferSize(), nullptr, &m_Vertex)) &&
        compile("motion", "ps_5_0") &&
        SUCCEEDED(device->CreatePixelShader(code->GetBufferPointer(), code->GetBufferSize(), nullptr, &m_Motion)) &&
        compile("reconstruct", "ps_5_0") &&
        SUCCEEDED(device->CreatePixelShader(code->GetBufferPointer(), code->GetBufferSize(), nullptr, &m_Reconstruct));
}

bool D3D11JudderRepair::Texture::create(ID3D11Device* device, D3D11_TEXTURE2D_DESC desc, bool writable)
{
    desc.Usage = D3D11_USAGE_DEFAULT;
    desc.CPUAccessFlags = desc.MiscFlags = 0;
    desc.BindFlags = D3D11_BIND_SHADER_RESOURCE | (writable ? D3D11_BIND_RENDER_TARGET : 0);
    return SUCCEEDED(device->CreateTexture2D(&desc, nullptr, &image)) &&
           SUCCEEDED(device->CreateShaderResourceView(image.Get(), nullptr, &view));
}

void D3D11JudderRepair::resetHistory()
{
    m_Valid = false;
    m_Previous = {};
    m_Original = {};
    m_Field = {};
    m_FieldTarget.Reset();
}

bool D3D11JudderRepair::draw(ID3D11DeviceContext* ctx, ID3D11RenderTargetView* target,
                             uint32_t sequence, float phase)
{
    ComPtr<ID3D11Resource> resource;
    target->GetResource(&resource);
    ComPtr<ID3D11Texture2D> back;
    if (FAILED(resource.As(&back))) return false;
    D3D11_TEXTURE2D_DESC desc;
    back->GetDesc(&desc);
    const UINT tile = desc.Width > 1920 || desc.Height > 1080 ? 32 : 16;
    D3D11_TEXTURE2D_DESC grid = desc;
    grid.Width = (desc.Width + tile - 1) / tile;
    grid.Height = (desc.Height + tile - 1) / tile;
    grid.Format = DXGI_FORMAT_R16G16B16A16_FLOAT;
    if (!m_FieldTarget || desc.Width != m_Desc.Width || desc.Height != m_Desc.Height ||
            desc.Format != m_Desc.Format) {
        resetHistory();
        ComPtr<ID3D11Device> device;
        ctx->GetDevice(&device);
        if (!m_Previous.create(device.Get(), desc) || !m_Original.create(device.Get(), desc) ||
                !m_Field.create(device.Get(), grid, true) ||
                FAILED(device->CreateRenderTargetView(m_Field.image.Get(), nullptr, &m_FieldTarget))) {
            resetHistory();
            return false;
        }
        m_Desc = desc;
    }

    // Preserve the unmodified original even when the shader discards every pixel.
    ctx->OMSetRenderTargets(0, nullptr, nullptr);
    ctx->CopyResource(m_Original.image.Get(), back.Get());
    const bool run = m_Valid && sequence == m_Sequence + 1 && phase >= 0.5f && phase <= 1.25f;
    if (run) {
        // D3D11VA already has triangle-list topology, the opaque blend state,
        // and a linear clamp sampler. Restore its video pass before HUD draws.
        ComPtr<ID3D11VertexShader> vs;
        ComPtr<ID3D11PixelShader> ps;
        ComPtr<ID3D11InputLayout> layout;
        ctx->VSGetShader(&vs, nullptr, nullptr);
        ctx->PSGetShader(&ps, nullptr, nullptr);
        ctx->IAGetInputLayout(&layout);
        ctx->IASetInputLayout(nullptr);
        ctx->VSSetShader(m_Vertex.Get(), nullptr, 0);
        const float data[4] = {phase};
        ctx->UpdateSubresource(m_Phase.Get(), 0, nullptr, data, 0, 0);
        ctx->PSSetConstantBuffers(7, 1, m_Phase.GetAddressOf());
        ID3D11ShaderResourceView* views[] = {m_Previous.view.Get(), m_Original.view.Get(), m_Field.view.Get()};
        D3D11_VIEWPORT viewport{0, 0, float(grid.Width), float(grid.Height), 0, 1};
        ctx->OMSetRenderTargets(1, m_FieldTarget.GetAddressOf(), nullptr);
        ctx->RSSetViewports(1, &viewport);
        ctx->PSSetShaderResources(0, 2, views);
        ctx->PSSetShader(m_Motion.Get(), nullptr, 0);
        ctx->Draw(3, 0);
        viewport.Width = float(desc.Width);
        viewport.Height = float(desc.Height);
        ctx->RSSetViewports(1, &viewport);
        ctx->OMSetRenderTargets(1, &target, nullptr);
        ctx->PSSetShaderResources(2, 1, &views[2]);
        ctx->PSSetShader(m_Reconstruct.Get(), nullptr, 0);
        ctx->Draw(3, 0);
        ID3D11ShaderResourceView* empty[3]{};
        ID3D11Buffer* none = nullptr;
        ctx->PSSetShaderResources(0, 3, empty);
        ctx->PSSetConstantBuffers(7, 1, &none);
        ctx->IASetInputLayout(layout.Get());
        ctx->VSSetShader(vs.Get(), nullptr, 0);
        ctx->PSSetShader(ps.Get(), nullptr, 0);
    }
    else ctx->OMSetRenderTargets(1, &target, nullptr);
    m_Valid = true;
    m_Sequence = sequence;
    std::swap(m_Original, m_Previous);
    return run;
}
