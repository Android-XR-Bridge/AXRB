#include "video_layer_windows.h"

#include "video_layer_shaders.h"

#include "../log.h"
#include "../media_engine.h"

#include <dxgi1_3.h>

#include <cstdlib>
#include <map>
#include <mutex>

namespace axrb::hle {

namespace {

using media::Com;

// The shaders' `Parameters`.
struct Parameters {
    int32_t origin[2], size[2], target[2], scale, shift, ky, krv, kgu, kgv, kbu, black, unused[2];
};

struct Window {
    Com<IDXGISwapChain1> chain;
    int width = 0, height = 0;
};

struct Renderer {
    std::mutex lock;  // everything below, and the order of the context's calls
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

ID3D11Device* device() { return media::decoder_gpu().device; }
ID3D11DeviceContext* context() { return media::decoder_gpu().context; }
HRESULT called(HRESULT hr) { return media::gpu_pictures().called(hr); }
bool failed(const char* what, HRESULT hr) { return media::gpu_pictures().failed(what, hr); }

// For tests: with AXRB_DIRECT_VIDEO_WINDOW=fail:N the N-th call of Direct3D
// fails, with fail:N+ all of them from there on, and with fail:N* every N-th,
// after each of which the GPU is used again soon.
void read_setting(media::GpuPictures& g) {
    const char* const text = std::getenv("AXRB_DIRECT_VIDEO_WINDOW");
    if (!text || std::strncmp(text, "fail:", 5) != 0) return;
    char* end = nullptr;
    const long n = std::strtol(text + 5, &end, 10);
    g.how = *end == '*' ? g.kEvery : *end == '+' ? g.kFromThere : g.kOnce;
    g.fail = static_cast<int>(n);
}

// Whether the monitor is one of the GPU that decodes. To another one's Windows
// would copy every picture, and opening a swapchain takes long.
bool monitor_is_ours(HMONITOR monitor) {
    MONITORINFOEXW info{};
    info.cbSize = sizeof info;
    if (!GetMonitorInfoW(monitor, &info)) return false;
    UINT32 paths = 0, modes = 0;
    if (GetDisplayConfigBufferSizes(QDC_ONLY_ACTIVE_PATHS, &paths, &modes)) return false;
    std::vector<DISPLAYCONFIG_PATH_INFO> path(paths);
    std::vector<DISPLAYCONFIG_MODE_INFO> mode(modes);
    if (QueryDisplayConfig(QDC_ONLY_ACTIVE_PATHS, &paths, path.data(), &modes, mode.data(), nullptr)) return false;
    Com<IDXGIDevice> dxgi;
    Com<IDXGIAdapter> adapter;
    DXGI_ADAPTER_DESC desc{};
    if (FAILED(device()->QueryInterface(IID_PPV_ARGS(dxgi.put()))) || FAILED(dxgi->GetAdapter(adapter.put())) || FAILED(adapter->GetDesc(&desc))) return false;
    for (UINT32 i = 0; i < paths; ++i) {
        DISPLAYCONFIG_SOURCE_DEVICE_NAME name{};
        name.header = {DISPLAYCONFIG_DEVICE_INFO_GET_SOURCE_NAME, sizeof name, path[i].sourceInfo.adapterId, path[i].sourceInfo.id};
        if (!DisplayConfigGetDeviceInfo(&name.header) && !std::wcscmp(name.viewGdiDeviceName, info.szDevice))
            return !std::memcmp(&path[i].sourceInfo.adapterId, &desc.AdapterLuid, sizeof(LUID));
    }
    return false;
}

struct Monitors {
    std::mutex lock;
    std::map<HMONITOR, bool> ours;
};
Monitors& monitors() {
    static Monitors& m = *new Monitors();
    return m;
}

// renderer().lock held for these.
bool prepare(Renderer& r) {
    if (r.parameters) return true;
    HRESULT hr = called(device()->CreateVertexShader(kVertexShader, sizeof kVertexShader, nullptr, r.vertex.put()));
    if (SUCCEEDED(hr)) hr = called(device()->CreatePixelShader(kPixelShader, sizeof kPixelShader, nullptr, r.pixel.put()));
    if (SUCCEEDED(hr)) hr = called(context()->QueryInterface(IID_PPV_ARGS(r.context_lock.put())));
    const D3D11_BUFFER_DESC desc{sizeof(Parameters), D3D11_USAGE_DEFAULT, D3D11_BIND_CONSTANT_BUFFER, 0, 0, 0};
    if (SUCCEEDED(hr)) hr = called(device()->CreateBuffer(&desc, nullptr, r.parameters.put()));
    if (SUCCEEDED(hr)) return true;
    r.parameters.reset();
    return failed("the shaders", hr);
}

bool draw(Renderer& r, const media::Picture& picture, ID3D11Texture2D* target, int width, int height) {
    const auto& gpu = static_cast<const media::GpuPicture&>(*picture.gpu);
    const media::YuvMatrix m = media::yuv_matrix(picture);
    const Parameters values{{static_cast<int32_t>(picture.crop_x & ~1u), static_cast<int32_t>(picture.crop_y)},
                            {static_cast<int32_t>(picture.crop_width), static_cast<int32_t>(picture.crop_height)},
                            {width, height}, gpu.ten_bit ? 65535 : 255, gpu.ten_bit ? 8 : 0, m.y, m.rv, m.gu, m.gv, m.bu, m.offset, {}};
    Com<ID3D11RenderTargetView> view;
    if (const HRESULT hr = called(device()->CreateRenderTargetView(target, nullptr, view.put())); FAILED(hr)) return failed("a picture's target", hr);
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
    if (SUCCEEDED(hr)) hr = called(adapter->GetParent(IID_PPV_ARGS(factory.put())));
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
    hr = called(factory->CreateSwapChainForHwnd(device(), window, &desc, nullptr, nullptr, w.chain.put()));
    if (SUCCEEDED(hr)) factory->MakeWindowAssociation(window, DXGI_MWA_NO_WINDOW_CHANGES | DXGI_MWA_NO_ALT_ENTER);
    return hr;
}

}  // namespace

bool video_layers_work() {
    media::GpuPictures& g = media::gpu_pictures();
    static const bool read = (read_setting(g), true);
    if (!g.work && read && g.fail && g.how == g.kEvery) {
        static std::atomic<ULONGLONG> since{0};
        const ULONGLONG now = GetTickCount64(), before = since;
        if (!before) since = now;
        else if (now - before > 100) since = 0, g.work = true;
    }
    return g.work && media::decoder_gpu().manager;
}

bool video_layers_work_at(HWND window) {
    if (!video_layers_work()) return false;
    const HMONITOR monitor = MonitorFromWindow(window, MONITOR_DEFAULTTONEAREST);
    Monitors& m = monitors();
    std::lock_guard<std::mutex> held(m.lock);
    const auto [known, fresh] = m.ours.emplace(monitor, false);
    if (fresh && !(known->second = monitor_is_ours(monitor))) LOGI("display", "video goes through the CPU on this monitor, which another GPU has");
    return known->second;
}

void video_layers_monitors_changed() {
    Monitors& m = monitors();
    std::lock_guard<std::mutex> held(m.lock);
    m.ours.clear();
}

bool video_layers_need(const char* what, bool ok) {
    const DWORD error = ok ? 0 : GetLastError();
    const HRESULT hr = called(ok ? S_OK : error ? HRESULT_FROM_WIN32(error) : E_FAIL);
    return hr == S_OK || failed(what, hr);
}

bool video_layer_show(HWND window, const media::Picture& picture, int width, int height) {
    if (!video_layers_work() || !picture.gpu || width <= 0 || height <= 0) return false;
    Renderer& r = renderer();
    std::lock_guard<std::mutex> held(r.lock);
    if (!prepare(r)) return false;
    Window& w = r.windows[window];
    HRESULT hr = S_OK;
    if (!w.chain) hr = open_chain(window, w, width, height);
    else if (w.width != width || w.height != height) hr = called(w.chain->ResizeBuffers(0, static_cast<UINT>(width), static_cast<UINT>(height), DXGI_FORMAT_UNKNOWN, 0));
    Com<ID3D11Texture2D> target;
    if (SUCCEEDED(hr)) hr = called(w.chain->GetBuffer(0, IID_PPV_ARGS(target.put())));
    if (FAILED(hr)) {
        r.windows.erase(window);
        return IsWindow(window) ? failed("a swapchain", hr) : false;  // closed meanwhile
    }
    w.width = width;
    w.height = height;
    if (!draw(r, picture, target.p, width, height)) return false;
    hr = called(w.chain->Present(0, 0));
    return SUCCEEDED(hr) || (IsWindow(window) ? failed("Present", hr) : false);
}

bool video_layer_draw(const media::Picture& picture, ID3D11Texture2D* target, int width, int height) {
    if (!video_layers_work() || !picture.gpu) return false;
    Renderer& r = renderer();
    std::lock_guard<std::mutex> held(r.lock);
    return prepare(r) && draw(r, picture, target, width, height);
}

void video_layer_close(HWND window) {
    Renderer& r = renderer();
    std::lock_guard<std::mutex> held(r.lock);
    if (!(window ? r.windows.erase(window) : std::exchange(r.windows, {}).size())) return;
    context()->Flush();  // only then their memory is free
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
