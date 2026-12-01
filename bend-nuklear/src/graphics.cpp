#include "graphics.hpp"
#include <d3dcompiler.h>
#include <cstring>
#include <stdexcept>

using Microsoft::WRL::ComPtr;

namespace {
constexpr UINT SwapFlags = DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT;
void check(HRESULT result, const char* operation) {
    if (FAILED(result)) throw std::runtime_error(std::string(operation) + " (HRESULT " + std::to_string(result) + ").");
}

constexpr char Shader[] = R"(
cbuffer Arena : register(b0) { float world, pixels, blend, dpi; };
struct Pose {
    float2 center : POSITION;
    float radius : RADIUS;
    float2 axis : AXIS;
    float shape : SHAPE;
    float2 previousCenter : PREVPOS;
    float2 previousAxis : PREVAXIS;
};
struct Vertex {
    float4 position : SV_Position;
    float2 samplePoint : TEXCOORD0;
    nointerpolation float2 axis : TEXCOORD1;
    nointerpolation float radius : TEXCOORD2;
    nointerpolation uint shape : TEXCOORD3;
};
Vertex vs(Pose p, uint vertex : SV_VertexID) {
    Vertex v;
    float2 corner = float2((vertex & 1) ? 1 : -1, (vertex & 2) ? 1 : -1);
    v.radius = max(p.radius * pixels / world, 1.35 * dpi);
    float extent = ceil(v.radius + 1.25);
    float2 pos = lerp(p.previousCenter, p.center, blend) / world;
    pos += corner * extent / pixels;
    v.position = float4(2 * pos.x - 1, 1 - 2 * pos.y, 0, 1);
    v.samplePoint = corner * extent / v.radius;
    float2 axis = lerp(p.previousAxis, p.axis, blend);
    v.axis = dot(axis, axis) > 0.002 ? normalize(axis) : p.axis;
    v.shape = uint(p.shape);
    return v;
}
float4 ps(Vertex v) : SV_Target {
    float2 p = v.samplePoint;
    float2 q = float2(dot(p, v.axis), dot(p, float2(-v.axis.y, v.axis.x)));
    uint shape = v.shape % 3;
    float sdf = length(p) - 1;
    float3 color = float3(0.38, 0.85, 0.68);
    if (shape == 1) {
        float2 d = abs(q) - float2(0.86, 0.51);
        sdf = max(d.x, d.y);
        color = float3(0.66, 0.62, 0.99);
    } else if (shape == 2) {
        sdf = max(q.y, 0.8660254 * abs(q.x) - 0.5 * q.y) - 0.5;
        color = float3(0.96, 0.69, 0.41);
    }
    float softness = 0.9 / v.radius;
    float alpha = 1 - smoothstep(-softness, softness, sdf);
    if (v.shape >= 3) {
        color = float3(1, 0.99, 0.87);
        alpha = max(alpha, 1 - smoothstep(softness, 2 * softness, sdf));
    } else {
        color *= 0.84 + 0.16 * saturate(-sdf * v.radius / 3);
    }
    return float4(color, alpha);
}
)";

ComPtr<ID3DBlob> shader(const char* entry, const char* target) {
    ComPtr<ID3DBlob> bytecode, errors;
    const auto hr = D3DCompile(Shader, sizeof(Shader) - 1, "bodies.hlsl", nullptr, nullptr,
                               entry, target, D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &bytecode, &errors);
    if (FAILED(hr) && errors) throw std::runtime_error(static_cast<const char*>(errors->GetBufferPointer()));
    check(hr, "Could not compile the Direct3D body shader");
    return bytecode;
}

D3D11_INPUT_ELEMENT_DESC instance(const char* semantic, DXGI_FORMAT format, unsigned slot, unsigned offset) {
    return {semantic, 0, format, slot, offset, D3D11_INPUT_PER_INSTANCE_DATA, 1};
}
}

Graphics::Graphics(HWND window, unsigned w, unsigned h) {
    ComPtr<IDXGIFactory2> factory;
    check(CreateDXGIFactory1(IID_PPV_ARGS(&factory)), "Could not initialize DXGI");
    // Match the CUDA benchmark's NVIDIA adapter on hybrid-graphics systems.
    ComPtr<IDXGIAdapter1> selected, candidate;
    DXGI_ADAPTER_DESC1 info{};
    for (UINT index = 0; factory->EnumAdapters1(index, candidate.ReleaseAndGetAddressOf()) == S_OK; ++index) {
        candidate->GetDesc1(&info);
        if (info.VendorId == 0x10de && !(info.Flags & DXGI_ADAPTER_FLAG_SOFTWARE)) {
            selected = candidate;
            break;
        }
    }
    check(D3D11CreateDevice(selected.Get(), selected ? D3D_DRIVER_TYPE_UNKNOWN : D3D_DRIVER_TYPE_HARDWARE,
                            nullptr, 0, nullptr, 0, D3D11_SDK_VERSION, &device_, nullptr, &context_),
          "Could not initialize hardware Direct3D 11");
    ComPtr<IDXGIDevice> dxgiDevice;
    ComPtr<IDXGIAdapter> actual;
    DXGI_ADAPTER_DESC adapterInfo{};
    check(device_.As(&dxgiDevice), "Could not query the DXGI device");
    check(dxgiDevice->GetAdapter(&actual), "Could not query the graphics adapter");
    check(actual->GetDesc(&adapterInfo), "Could not name the graphics adapter");
    adapter_ = adapterInfo.Description;

    DXGI_SWAP_CHAIN_DESC1 desc{};
    desc.Width = w; desc.Height = h;
    desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    desc.SampleDesc.Count = 1;
    desc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    desc.BufferCount = 2;
    desc.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
    desc.AlphaMode = DXGI_ALPHA_MODE_IGNORE;
    desc.Flags = SwapFlags;
    ComPtr<IDXGISwapChain1> swap1;
    check(factory->CreateSwapChainForHwnd(device_.Get(), window, &desc, nullptr, nullptr, &swap1),
          "Could not create the display-paced swap chain");
    check(swap1.As(&swap_), "Could not query swap-chain pacing");
    check(factory->MakeWindowAssociation(window, DXGI_MWA_NO_ALT_ENTER), "Could not configure the swap chain");
    check(swap_->SetMaximumFrameLatency(1), "Could not configure display pacing");
    backBuffer();

    const auto vs = shader("vs", "vs_4_0"), ps = shader("ps", "ps_4_0");
    check(device_->CreateVertexShader(vs->GetBufferPointer(), vs->GetBufferSize(), nullptr, &vertex_), "Could not create body vertex shader");
    check(device_->CreatePixelShader(ps->GetBufferPointer(), ps->GetBufferSize(), nullptr, &pixel_), "Could not create body pixel shader");
    const D3D11_INPUT_ELEMENT_DESC elements[]{
        instance("POSITION", DXGI_FORMAT_R32G32_FLOAT, 0, 0), instance("RADIUS", DXGI_FORMAT_R32_FLOAT, 0, 8),
        instance("AXIS", DXGI_FORMAT_R32G32_FLOAT, 0, 12), instance("SHAPE", DXGI_FORMAT_R32_FLOAT, 0, 20),
        instance("PREVPOS", DXGI_FORMAT_R32G32_FLOAT, 1, 0), instance("PREVAXIS", DXGI_FORMAT_R32G32_FLOAT, 1, 12)
    };
    check(device_->CreateInputLayout(elements, ARRAYSIZE(elements), vs->GetBufferPointer(), vs->GetBufferSize(), &layout_),
          "Could not create body pose layout");
    D3D11_BUFFER_DESC buffer{};
    buffer.ByteWidth = 16;
    buffer.Usage = D3D11_USAGE_DEFAULT;
    buffer.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    check(device_->CreateBuffer(&buffer, nullptr, &constants_), "Could not create arena constants");
    buffer.ByteWidth = MaxBodies * sizeof(Pose);
    buffer.Usage = D3D11_USAGE_DYNAMIC;
    buffer.BindFlags = D3D11_BIND_VERTEX_BUFFER;
    buffer.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
    for (auto& pose : poses_)
        check(device_->CreateBuffer(&buffer, nullptr, &pose), "Could not allocate pose upload buffers");
    D3D11_RASTERIZER_DESC raster{};
    raster.FillMode = D3D11_FILL_SOLID;
    raster.CullMode = D3D11_CULL_NONE;
    raster.DepthClipEnable = TRUE;
    raster.ScissorEnable = TRUE;
    check(device_->CreateRasterizerState(&raster, &raster_), "Could not create the arena raster state");
    D3D11_BLEND_DESC blend{};
    blend.RenderTarget[0] = {TRUE, D3D11_BLEND_SRC_ALPHA, D3D11_BLEND_INV_SRC_ALPHA, D3D11_BLEND_OP_ADD,
                            D3D11_BLEND_ONE, D3D11_BLEND_INV_SRC_ALPHA, D3D11_BLEND_OP_ADD, D3D11_COLOR_WRITE_ENABLE_ALL};
    check(device_->CreateBlendState(&blend, &blend_), "Could not create body blending");
    pacing_ = swap_->GetFrameLatencyWaitableObject();
    if (!pacing_) throw std::runtime_error("No display pacing handle.");
}

Graphics::~Graphics() { CloseHandle(pacing_); }

void Graphics::backBuffer() {
    ComPtr<ID3D11Texture2D> back;
    check(swap_->GetBuffer(0, IID_PPV_ARGS(&back)), "Could not acquire the swap-chain buffer");
    check(device_->CreateRenderTargetView(back.Get(), nullptr, &target_), "Could not bind the window back buffer");
}

void Graphics::resize(unsigned w, unsigned h) {
    context_->OMSetRenderTargets(0, nullptr, nullptr);
    target_.Reset();
    check(swap_->ResizeBuffers(0, w, h, DXGI_FORMAT_UNKNOWN, SwapFlags), "Could not resize the swap chain");
    backBuffer();
}

void Graphics::clear() {
    const float background[]{0.047f, 0.059f, 0.078f, 1.0f};
    context_->OMSetRenderTargets(1, target_.GetAddressOf(), nullptr);
    context_->ClearRenderTargetView(target_.Get(), background);
}

void Graphics::bodies(const Snapshot& snapshot, Arena arena, float blend, float dpi) {
    const auto& h = snapshot.header;
    if (uploaded_ != h.revision) {
        previous_ = uploaded_ != ~0u && h.count == last_.count && h.shown == last_.shown &&
                    h.world == last_.world && h.poseTick > last_.poseTick;
        slot_ ^= 1;
        D3D11_MAPPED_SUBRESOURCE mapped{};
        check(context_->Map(poses_[slot_].Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped), "Could not upload completed poses");
        std::memcpy(mapped.pData, snapshot.poses.data(), snapshot.poses.size() * sizeof(Pose));
        context_->Unmap(poses_[slot_].Get(), 0);
        uploaded_ = h.revision;
        last_ = h;
    }
    const float uniforms[]{h.world, arena.side, previous_ ? blend : 1.0f, dpi};
    context_->UpdateSubresource(constants_.Get(), 0, nullptr, uniforms, 0, 0);
    const D3D11_VIEWPORT viewport{arena.x, arena.y, arena.side, arena.side, 0, 1};
    const D3D11_RECT clip{static_cast<LONG>(arena.x), static_cast<LONG>(arena.y),
                          static_cast<LONG>(arena.x + arena.side), static_cast<LONG>(arena.y + arena.side)};
    context_->RSSetViewports(1, &viewport);
    context_->RSSetScissorRects(1, &clip);
    context_->RSSetState(raster_.Get());
    context_->IASetInputLayout(layout_.Get());
    ID3D11Buffer* buffers[]{poses_[slot_].Get(), poses_[previous_ ? slot_ ^ 1 : slot_].Get()};
    const UINT stride[]{sizeof(Pose), sizeof(Pose)}, offsets[]{0, 0};
    context_->IASetVertexBuffers(0, 2, buffers, stride, offsets);
    context_->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP);
    context_->VSSetShader(vertex_.Get(), nullptr, 0);
    context_->VSSetConstantBuffers(0, 1, constants_.GetAddressOf());
    context_->PSSetShader(pixel_.Get(), nullptr, 0);
    context_->OMSetBlendState(blend_.Get(), nullptr, ~0u);
    context_->DrawInstanced(4, static_cast<UINT>(snapshot.poses.size()), 0, 0);
}

bool Graphics::present() {
    const auto hr = swap_->Present(1, 0);
    check(hr, "Direct3D presentation failed");
    return hr != DXGI_STATUS_OCCLUDED;
}

bool Graphics::visible() {
    const auto hr = swap_->Present(0, DXGI_PRESENT_TEST);
    check(hr, "Direct3D visibility query failed");
    return hr != DXGI_STATUS_OCCLUDED;
}
