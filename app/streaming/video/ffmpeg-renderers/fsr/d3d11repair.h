#pragma once

#include <d3d11.h>
#include <wrl/client.h>
#include <cstdint>

// One renderer, one immediate context. References are private pre-HUD copies.
class D3D11JudderRepair
{
public:
    bool initialize(ID3D11Device* device);
    void resetHistory();
    bool draw(ID3D11DeviceContext* context, ID3D11RenderTargetView* target,
              uint32_t sequence, float phase);

private:
    struct Texture {
        Microsoft::WRL::ComPtr<ID3D11Texture2D> image;
        Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> view;
        bool create(ID3D11Device* device, D3D11_TEXTURE2D_DESC desc, bool writable = false);
    };
    Microsoft::WRL::ComPtr<ID3D11VertexShader> m_Vertex;
    Microsoft::WRL::ComPtr<ID3D11PixelShader> m_Motion, m_Reconstruct;
    Microsoft::WRL::ComPtr<ID3D11Buffer> m_Phase;
    Texture m_Previous, m_Original, m_Field;
    Microsoft::WRL::ComPtr<ID3D11RenderTargetView> m_FieldTarget;
    D3D11_TEXTURE2D_DESC m_Desc{};
    uint32_t m_Sequence = 0;
    bool m_Valid = false;
};
