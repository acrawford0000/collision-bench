#pragma once
#include <windows.h>
#include <d3d11.h>
#include <dxgi1_3.h>
#include <wrl/client.h>
#include <string>
#include "engine.hpp"

struct Arena { float x = 0, y = 0, side = 1; };

class Graphics {
public:
    Graphics(HWND window, unsigned w, unsigned h);
    ~Graphics();
    void resize(unsigned w, unsigned h);
    void clear();
    void bodies(const Snapshot& snapshot, Arena arena, float blend, float dpi);
    bool present();
    bool visible();
    void resetPoses() { uploaded_ = ~0u; previous_ = false; }
    HANDLE pacing() const { return pacing_; }
    ID3D11Device* device() const { return device_.Get(); }
    ID3D11DeviceContext* context() const { return context_.Get(); }
    const std::wstring& adapter() const { return adapter_; }
private:
    void backBuffer();
    Microsoft::WRL::ComPtr<IDXGISwapChain2> swap_;
    Microsoft::WRL::ComPtr<ID3D11Device> device_;
    Microsoft::WRL::ComPtr<ID3D11DeviceContext> context_;
    Microsoft::WRL::ComPtr<ID3D11RenderTargetView> target_;
    Microsoft::WRL::ComPtr<ID3D11VertexShader> vertex_;
    Microsoft::WRL::ComPtr<ID3D11PixelShader> pixel_;
    Microsoft::WRL::ComPtr<ID3D11InputLayout> layout_;
    Microsoft::WRL::ComPtr<ID3D11Buffer> constants_, poses_[2];
    Microsoft::WRL::ComPtr<ID3D11RasterizerState> raster_;
    Microsoft::WRL::ComPtr<ID3D11BlendState> blend_;
    HANDLE pacing_ = nullptr;
    unsigned slot_ = 0, uploaded_ = ~0u;
    bool previous_ = false;
    Header last_{};
    std::wstring adapter_;
};
