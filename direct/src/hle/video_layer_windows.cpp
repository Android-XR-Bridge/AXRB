#include "video_layer_windows.h"

#include "../log.h"
#include "../media_engine.h"

#include <d3dcompiler.h>
#include <dxgi1_3.h>

#include <atomic>
#include <map>
#include <mutex>

namespace axrb::hle {

namespace {

using media::Com;

// media::picture_to_rgba's integers, for the pixel a picture has at the place.
constexpr char kShaders[] = R"(
Texture2D<float> luma : register(t0);
Texture2D<float2> chroma : register(t1);
cbuffer Parameters : register(b0) {
    int2 origin, size;    // what is to be shown of the picture; the first column is even
    int2 target;          // how large
    int scale, shift;     // of a sample to 8 bits
    int ky, krv, kgu, kgv, kbu, black;
};
float4 vertex(uint id : SV_VertexID) : SV_Position {
    return float4(id == 1 ? 3 : -1, id == 2 ? -3 : 1, 0, 1);
}
float4 pixel(float4 at : SV_Position) : SV_Target {
    const int2 p = origin + int2(at.xy) * size / target;
    const int y = int(luma.Load(int3(p, 0)) * scale + 0.5) >> shift;
    const int2 uv = ((int2(chroma.Load(int3(p >> 1, 0)) * scale + 0.5) >> shift) - 128) * 128;
    const int light = ((y - black) * 128 * ky) >> 16;
    const int3 rgb = int3(light + ((uv.y * krv) >> 16), light - ((uv.x * kgu) >> 16) - ((uv.y * kgv) >> 16), light + ((uv.x * kbu) >> 16));
    return float4(clamp((rgb + 8) >> 4, 0, 255) / 255.0, 1);
}
)";

struct Parameters {
    int32_t origin[2], size[2], target[2], scale, shift, ky, krv, kgu, kgv, kbu, black, unused[2];
};

struct Window {
    Com<IDXGISwapChain1> chain;
    int width = 0, height = 0;
};

struct Renderer {
    std::mutex lock;  // everything below, and the order of the context's calls
    bool tried = false;
    Com<ID3D11VertexShader> vertex;
    Com<ID3D11PixelShader> pixel;
    Com<ID3D11Buffer> parameters;
    Com<ID3D11Multithread> context_lock;
    std::map<HWND, Window> windows;
};
Renderer& renderer() {
    static Renderer& r = *new Renderer();
    return r;
}
std::atomic<bool> g_works{true};

ID3D11Device* device() { return media::decoder_gpu().device; }
ID3D11DeviceContext* context() { return media::decoder_gpu().context; }

bool failed(const char* what, HRESULT hr) {
    if (g_works.exchange(false)) LOGW("display", "video goes through the CPU: %s (0x%08lx)", what, static_cast<unsigned long>(hr));
    return false;
}

// renderer().lock held for these.
bool prepare(Renderer& r) {
    if (r.tried) return r.parameters.p != nullptr;
    r.tried = true;
    // Part of Windows; loaded by those who play a video only.
    const HMODULE library = LoadLibraryExW(L"d3dcompiler_47.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    const auto compile = library ? reinterpret_cast<pD3DCompile>(GetProcAddress(library, "D3DCompile")) : nullptr;
    if (!compile) return failed("no shader compiler", HRESULT_FROM_WIN32(GetLastError()));
    Com<ID3DBlob> vertex, pixel, errors;
    HRESULT hr = compile(kShaders, sizeof kShaders - 1, nullptr, nullptr, nullptr, "vertex", "vs_4_0", 0, 0, vertex.put(), errors.put());
    if (SUCCEEDED(hr)) hr = compile(kShaders, sizeof kShaders - 1, nullptr, nullptr, nullptr, "pixel", "ps_4_0", 0, 0, pixel.put(), errors.put());
    if (FAILED(hr)) return failed(errors ? static_cast<const char*>(errors->GetBufferPointer()) : "the shaders", hr);
    if (FAILED(hr = device()->CreateVertexShader(vertex->GetBufferPointer(), vertex->GetBufferSize(), nullptr, r.vertex.put())) ||
        FAILED(hr = device()->CreatePixelShader(pixel->GetBufferPointer(), pixel->GetBufferSize(), nullptr, r.pixel.put())) ||
        FAILED(hr = context()->QueryInterface(IID_PPV_ARGS(r.context_lock.put()))))
        return failed("the shaders", hr);
    const D3D11_BUFFER_DESC desc{sizeof(Parameters), D3D11_USAGE_DEFAULT, D3D11_BIND_CONSTANT_BUFFER, 0, 0, 0};
    if (FAILED(hr = device()->CreateBuffer(&desc, nullptr, r.parameters.put()))) return failed("a buffer", hr);
    return true;
}

bool draw(Renderer& r, const media::Picture& picture, ID3D11Texture2D* target, int width, int height) {
    const auto& gpu = static_cast<const media::GpuPicture&>(*picture.gpu);
    const media::YuvMatrix m = media::yuv_matrix(picture);
    const Parameters values{{static_cast<int32_t>(picture.crop_x & ~1u), static_cast<int32_t>(picture.crop_y)},
                            {static_cast<int32_t>(picture.crop_width), static_cast<int32_t>(picture.crop_height)},
                            {width, height}, gpu.ten_bit ? 65535 : 255, gpu.ten_bit ? 8 : 0, m.y, m.rv, m.gu, m.gv, m.bu, m.offset, {}};
    Com<ID3D11RenderTargetView> view;
    if (const HRESULT hr = device()->CreateRenderTargetView(target, nullptr, view.put()); FAILED(hr)) return failed("a picture's target", hr);
    ID3D11DeviceContext* const c = context();
    r.context_lock->Enter();  // decoders use the context too
    c->UpdateSubresource(r.parameters.p, 0, nullptr, &values, 0, 0);
    ID3D11ShaderResourceView* const planes[] = {gpu.luma.p, gpu.chroma.p};
    ID3D11ShaderResourceView* const none[2] = {};
    const D3D11_VIEWPORT all{0, 0, static_cast<float>(width), static_cast<float>(height), 0, 1};
    c->OMSetRenderTargets(1, &view.p, nullptr);
    c->RSSetViewports(1, &all);
    c->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    c->VSSetShader(r.vertex.p, nullptr, 0);
    c->PSSetShader(r.pixel.p, nullptr, 0);
    c->PSSetConstantBuffers(0, 1, &r.parameters.p);
    c->PSSetShaderResources(0, 2, planes);
    c->Draw(3, 0);
    c->PSSetShaderResources(0, 2, none);
    c->OMSetRenderTargets(0, nullptr, nullptr);
    r.context_lock->Leave();
    return true;
}

HRESULT open_chain(HWND window, Window& w, int width, int height) {
    Com<IDXGIDevice> dxgi;
    Com<IDXGIAdapter> adapter;
    Com<IDXGIFactory2> factory;
    HRESULT hr = device()->QueryInterface(IID_PPV_ARGS(dxgi.put()));
    if (SUCCEEDED(hr)) hr = dxgi->GetAdapter(adapter.put());
    if (SUCCEEDED(hr)) hr = adapter->GetParent(IID_PPV_ARGS(factory.put()));
    if (FAILED(hr)) return hr;
    DXGI_SWAP_CHAIN_DESC1 desc{};
    desc.Width = static_cast<UINT>(width);
    desc.Height = static_cast<UINT>(height);
    desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    desc.SampleDesc.Count = 1;
    desc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    desc.BufferCount = 3;
    desc.Scaling = DXGI_SCALING_STRETCH;  // until the picture is drawn in the window's new size
    desc.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
    desc.AlphaMode = DXGI_ALPHA_MODE_IGNORE;
    hr = factory->CreateSwapChainForHwnd(device(), window, &desc, nullptr, nullptr, w.chain.put());
    if (SUCCEEDED(hr)) factory->MakeWindowAssociation(window, DXGI_MWA_NO_WINDOW_CHANGES | DXGI_MWA_NO_ALT_ENTER);
    return hr;
}

}  // namespace

bool video_layers_work() { return g_works && media::decoder_gpu().manager; }

bool video_layer_show(HWND window, const media::Picture& picture, int width, int height) {
    if (!video_layers_work() || !picture.gpu || width <= 0 || height <= 0) return false;
    Renderer& r = renderer();
    std::lock_guard<std::mutex> held(r.lock);
    if (!prepare(r)) return false;
    Window& w = r.windows[window];
    HRESULT hr = S_OK;
    if (!w.chain) hr = open_chain(window, w, width, height);
    else if (w.width != width || w.height != height) hr = w.chain->ResizeBuffers(0, static_cast<UINT>(width), static_cast<UINT>(height), DXGI_FORMAT_UNKNOWN, 0);
    Com<ID3D11Texture2D> target;
    if (SUCCEEDED(hr)) hr = w.chain->GetBuffer(0, IID_PPV_ARGS(target.put()));
    if (FAILED(hr)) {
        r.windows.erase(window);
        return IsWindow(window) ? failed("a swapchain", hr) : false;  // closed meanwhile
    }
    w.width = width;
    w.height = height;
    if (!draw(r, picture, target.p, width, height)) return false;
    hr = w.chain->Present(0, 0);
    return SUCCEEDED(hr) || (IsWindow(window) ? failed("Present", hr) : false);
}

void video_layer_close(HWND window) {
    Renderer& r = renderer();
    std::lock_guard<std::mutex> held(r.lock);
    if (window) r.windows.erase(window);
    else r.windows.clear();
}

bool video_layer_render(const media::Picture& picture, int width, int height, std::vector<uint32_t>& pixels) {
    Renderer& r = renderer();
    std::lock_guard<std::mutex> held(r.lock);
    if (!video_layers_work() || !picture.gpu || !prepare(r)) return false;
    D3D11_TEXTURE2D_DESC desc{static_cast<UINT>(width), static_cast<UINT>(height), 1, 1, DXGI_FORMAT_B8G8R8A8_UNORM, {1, 0}, D3D11_USAGE_DEFAULT, D3D11_BIND_RENDER_TARGET, 0, 0};
    Com<ID3D11Texture2D> target, copy;
    if (FAILED(device()->CreateTexture2D(&desc, nullptr, target.put())) || !draw(r, picture, target.p, width, height)) return false;
    desc.Usage = D3D11_USAGE_STAGING;
    desc.BindFlags = 0;
    desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    if (FAILED(device()->CreateTexture2D(&desc, nullptr, copy.put()))) return false;
    context()->CopyResource(copy.p, target.p);
    D3D11_MAPPED_SUBRESOURCE map{};
    if (FAILED(context()->Map(copy.p, 0, D3D11_MAP_READ, 0, &map))) return false;
    pixels.resize(static_cast<size_t>(width) * height);
    for (int y = 0; y < height; ++y)
        std::memcpy(pixels.data() + static_cast<size_t>(y) * width, static_cast<const uint8_t*>(map.pData) + static_cast<size_t>(y) * map.RowPitch, static_cast<size_t>(width) * 4);
    context()->Unmap(copy.p, 0);
    return true;
}

}  // namespace axrb::hle
