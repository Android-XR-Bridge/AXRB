#include "display_desktop.h"

#include "keys.h"
#include "video_layer_windows.h"

#include "../app.h"
#include "../log.h"
#include "../platform/text.h"

#include <windows.h>
#include <windowsx.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstring>
#include <map>
#include <mutex>
#include <thread>

namespace axrb::hle {

namespace {

constexpr wchar_t kWindowClass[] = L"AXRBContainerWindow";
constexpr wchar_t kLayerClass[] = L"AXRBContainerLayer";
constexpr wchar_t kKeyboardClass[] = L"AXRBTextEntry";
constexpr UINT kRunMessage = WM_APP + 1;

// The window thread's.
struct Desktop {
    DWORD window_thread = 0;
    HWND runner = nullptr;   // message-only: runs functions on the thread
    HWND window = nullptr;
    HWND overlay = nullptr;  // the UI above swapchain windows
    HDC overlay_dc = nullptr;  // with its bitmap, while the overlay shows
    HBITMAP overlay_bitmap = nullptr;
    uint32_t* overlay_pixels = nullptr;
    SIZE overlay_size{};
    HICON icon = nullptr;
    bool pointer_down = false;
    std::map<int, std::pair<int, int>> keys_down;  // virtual key -> key code, unicode
    char16_t high_surrogate = 0;
    HWND keyboard = nullptr;  // text entry
    TextEntry entry;
};

Desktop& desktop() {
    static Desktop* d = new Desktop();
    return *d;
}

BITMAPINFO bitmap_info(int width, int height) {
    BITMAPINFO info{};
    info.bmiHeader.biSize = sizeof info.bmiHeader;
    info.bmiHeader.biWidth = width;
    info.bmiHeader.biHeight = -height;
    info.bmiHeader.biPlanes = 1;
    info.bmiHeader.biBitCount = 32;
    info.bmiHeader.biCompression = BI_RGB;
    return info;
}

// --- the window thread --------------------------------------------------------------

int held_modifiers() {
    int meta = 0;
    if (GetKeyState(VK_SHIFT) & 0x8000) meta |= kMetaShift;
    if (GetKeyState(VK_CONTROL) & 0x8000) meta |= kMetaCtrl;
    if (GetKeyState(VK_MENU) & 0x8000) meta |= kMetaAlt;
    if (GetKeyState(VK_CAPITAL) & 1) meta |= kMetaCapsLock;
    return meta;
}

// VK_SHIFT, VK_CONTROL and VK_MENU as the left or right key.
int sided_key(WPARAM vk, LPARAM lp) {
    switch (vk) {
        case VK_SHIFT: return static_cast<int>(MapVirtualKeyW(static_cast<UINT>(lp >> 16) & 0xff, MAPVK_VSC_TO_VK_EX));
        case VK_CONTROL: return lp & (1 << 24) ? VK_RCONTROL : VK_LCONTROL;
        case VK_MENU: return lp & (1 << 24) ? VK_RMENU : VK_LMENU;
        default: return static_cast<int>(vk);
    }
}

void push_key(int action, int key_code, int unicode, int repeat) {
    DisplayEvent e;
    e.kind = DisplayEvent::kKey;
    e.action = action;
    e.key_code = key_code;
    e.unicode = unicode;
    e.meta = held_modifiers();
    e.repeat = repeat;
    e.time = display_now_ms();
    display_push_event(e);
}

void push_pointer(int action, LPARAM lp) {
    DisplayEvent e;
    e.action = action;
    e.x = static_cast<float>(GET_X_LPARAM(lp));
    e.y = static_cast<float>(GET_Y_LPARAM(lp));
    e.time = display_now_ms();
    display_push_event(e);
}

void release_keys(Desktop& d) {
    for (const auto& [vk, key] : d.keys_down) push_key(1, key.first, key.second, 0);
    d.keys_down.clear();
}

void paint(HDC dc, const RECT& part) {
    display_paint({part.left, part.top, part.right, part.bottom}, [&](const uint32_t* pixels, int width, const Rect& area, const std::vector<Rect>& holes) {
        // Swapchain windows paint themselves; the UI is above them in the overlay.
        for (const Rect& r : holes) ExcludeClipRect(dc, r.left, r.top, r.right, r.bottom);
        const BITMAPINFO info = bitmap_info(width, area.height());
        SetDIBitsToDevice(dc, area.left, area.top, static_cast<DWORD>(area.width()), static_cast<DWORD>(area.height()), area.left, 0, 0,
                          static_cast<UINT>(area.height()), pixels + static_cast<size_t>(area.top) * width, &info, DIB_RGB_COLORS);
    });
}

void drop_overlay_bitmap(Desktop& d) {
    if (d.overlay_dc) DeleteDC(d.overlay_dc);
    if (d.overlay_bitmap) DeleteObject(d.overlay_bitmap);
    d.overlay_dc = nullptr;
    d.overlay_bitmap = nullptr;
    d.overlay_size = {};
}

void place_layer(Desktop& d, HWND window, const Rect& r, bool visible, bool on_top, HWND beneath = nullptr);

// Shows the UI above the swapchain windows, or hides the overlay when there are none.
// `layers` get their places right before it: in this order, and with nothing between,
// the desktop compositor nearly always shows both in the same frame.
// `new_part`: the views are as they were everywhere else.
void update_overlay(Desktop& d, const std::vector<LayerPlace>& layers = {}, const Rect* new_part = nullptr) {
    const auto place_layers = [&] {
        for (const LayerPlace& l : layers) place_layer(d, static_cast<HWND>(l.layer), l.rect, l.visible, l.on_top, static_cast<HWND>(l.beneath));
    };
    if (!d.window) return place_layers();
    RECT part{};
    const bool wanted = display_paint_overlay([&](const uint32_t* pixels, int width, int height) {
        if (d.overlay_size.cx != width || d.overlay_size.cy != height) {
            drop_overlay_bitmap(d);
            const BITMAPINFO info = bitmap_info(width, height);
            void* bits = nullptr;
            d.overlay_dc = CreateCompatibleDC(nullptr);
            d.overlay_bitmap = CreateDIBSection(nullptr, &info, DIB_RGB_COLORS, &bits, nullptr, 0);
            if (!video_layers_need("no bitmap for the views above it", d.overlay_dc && d.overlay_bitmap)) return drop_overlay_bitmap(d);
            SelectObject(d.overlay_dc, d.overlay_bitmap);
            d.overlay_pixels = static_cast<uint32_t*>(bits);
            d.overlay_size = {width, height};
            new_part = nullptr;
        }
        GdiFlush();
        part = {0, 0, width, height};
        if (new_part) part = {std::max(new_part->left, 0), std::max(new_part->top, 0), std::min(new_part->right, width), std::min(new_part->bottom, height)};
        for (LONG y = part.top; y < part.bottom; ++y) {
            const size_t at = static_cast<size_t>(y) * width + part.left;
            std::memcpy(d.overlay_pixels + at, pixels + at, static_cast<size_t>(std::max(part.right - part.left, 0L)) * 4);
        }
    });
    if (!wanted) {
        if (d.overlay && IsWindowVisible(d.overlay)) {
            // The views are back in the window before the overlay takes its away.
            RedrawWindow(d.window, nullptr, nullptr, RDW_INVALIDATE | RDW_UPDATENOW | RDW_NOCHILDREN);
            ShowWindow(d.overlay, SW_HIDE);
        }
        drop_overlay_bitmap(d);
        return place_layers();
    }
    if (!d.overlay_dc) return place_layers();
    SIZE size = d.overlay_size;
    const bool created = !d.overlay;
    if (created) {
        d.overlay = CreateWindowExW(WS_EX_LAYERED | WS_EX_TRANSPARENT | WS_EX_NOACTIVATE, kLayerClass, L"", WS_CHILD | WS_DISABLED, 0, 0,
                                    size.cx, size.cy, d.window, nullptr, GetModuleHandleW(nullptr), nullptr);
        if (!video_layers_need("no window for the views above it", d.overlay != nullptr) && !d.overlay) {
            static std::once_flag once;
            std::call_once(once, [] { LOGW("display", "no overlay window (%lu): views over native surfaces are hidden", GetLastError()); });
            return place_layers();
        }
    }
    HDC screen = GetDC(nullptr);
    POINT source{0, 0}, target{0, 0};
    BLENDFUNCTION blend{AC_SRC_OVER, 0, 255, AC_SRC_ALPHA};
    // Above the layers so far; place_layer puts the others beneath it, or above.
    SetWindowPos(d.overlay, HWND_TOP, 0, 0, size.cx, size.cy, SWP_NOACTIVATE | SWP_SHOWWINDOW | (created ? 0 : SWP_NOZORDER));
    place_layers();
    UPDATELAYEREDWINDOWINFO info{sizeof info, screen, &target, &size, d.overlay_dc, &source, 0, &blend, ULW_ALPHA, new_part && !created ? &part : nullptr};
    BOOL shown = UpdateLayeredWindowIndirect(d.overlay, &info);
    if (!shown && info.prcDirty) {
        info.prcDirty = nullptr;
        shown = UpdateLayeredWindowIndirect(d.overlay, &info);
    }
    video_layers_need("the views above it cannot be shown", shown);
    ReleaseDC(nullptr, screen);
}

LRESULT CALLBACK window_proc(HWND window, UINT message, WPARAM wp, LPARAM lp) {
    Desktop& d = desktop();
    switch (message) {
        case WM_PAINT: {
            PAINTSTRUCT ps;
            HDC dc = BeginPaint(window, &ps);
            paint(dc, ps.rcPaint);
            EndPaint(window, &ps);
            return 0;
        }
        case WM_ERASEBKGND: return 1;
        case WM_SIZE:
            if (wp != SIZE_MINIMIZED && LOWORD(lp) && HIWORD(lp)) {
                DisplayEvent e;
                e.kind = DisplayEvent::kResize;
                e.width = LOWORD(lp);
                e.height = HIWORD(lp);
                display_push_event(e);
            }
            return 0;
        case WM_LBUTTONDOWN:
            SetCapture(window);
            SetFocus(window);
            d.pointer_down = true;
            push_pointer(0, lp);
            return 0;
        case WM_MOUSEMOVE:
            if (d.pointer_down && (wp & MK_LBUTTON)) push_pointer(2, lp);
            return 0;
        case WM_LBUTTONUP:
            if (d.pointer_down) {
                d.pointer_down = false;
                push_pointer(1, lp);
            }
            ReleaseCapture();
            return 0;
        case WM_CAPTURECHANGED:
            if (d.pointer_down && reinterpret_cast<HWND>(lp) != window) {
                d.pointer_down = false;
                push_pointer(3, 0);
            }
            return 0;
        case WM_XBUTTONUP:
            if (GET_XBUTTON_WPARAM(wp) != XBUTTON1) break;
            display_push_event(DisplayEvent{DisplayEvent::kBack});
            return TRUE;
        case WM_MOUSEWHEEL: {
            POINT at{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
            ScreenToClient(window, &at);
            DisplayEvent e;
            e.kind = DisplayEvent::kScroll;
            e.x = static_cast<float>(at.x);
            e.y = static_cast<float>(at.y);
            e.scroll = static_cast<float>(GET_WHEEL_DELTA_WPARAM(wp)) / WHEEL_DELTA;
            e.time = display_now_ms();
            display_push_event(e);
            return 0;
        }
        case WM_SYSKEYDOWN:
            if (wp == VK_F4) break;  // closes the window
            [[fallthrough]];
        case WM_KEYDOWN: {
            if (wp == VK_ESCAPE || wp == VK_BROWSER_BACK) {
                if (!(lp & (1 << 30))) display_push_event(DisplayEvent{DisplayEvent::kBack});
                return 0;
            }
            // The text of the key: TranslateMessage has queued it already.
            int unicode = 0;
            MSG text;
            while (PeekMessageW(&text, window, WM_CHAR, WM_CHAR, PM_REMOVE))
                if (const int c = typed_character(static_cast<char16_t>(text.wParam), d.high_surrogate)) unicode = c;
            if (wp == VK_PROCESSKEY) return 0;  // an input method has it
            const int vk = sided_key(wp, lp), code = key_code_for_virtual_key(vk);
            if (!code && !unicode) break;
            d.keys_down[vk] = {code, unicode};
            push_key(0, code, unicode, lp & (1 << 30) ? static_cast<int>(LOWORD(lp)) : 0);
            return 0;
        }
        case WM_SYSKEYUP:
        case WM_KEYUP: {
            auto it = d.keys_down.find(sided_key(wp, lp));
            if (it == d.keys_down.end()) break;
            push_key(1, it->second.first, it->second.second, 0);
            d.keys_down.erase(it);
            return 0;
        }
        case WM_CHAR:  // text without a key: an input method, SendInput with KEYEVENTF_UNICODE
            if (const int c = typed_character(static_cast<char16_t>(wp), d.high_surrogate)) {
                push_key(0, 0, c, 0);
                push_key(1, 0, c, 0);
            }
            return 0;
        case WM_KILLFOCUS:
            release_keys(d);
            return 0;
        case WM_CLOSE:
            // The app decides (Activity.finish); display_close destroys the window.
            LOGI("display", "window closed");
            request_session_end("window closed");
            return 0;
        case WM_DISPLAYCHANGE: video_layers_monitors_changed(); break;
        case WM_DPICHANGED: {
            const RECT* r = reinterpret_cast<const RECT*>(lp);
            SetWindowPos(window, nullptr, r->left, r->top, r->right - r->left, r->bottom - r->top, SWP_NOZORDER | SWP_NOACTIVATE);
            return 0;
        }
    }
    return DefWindowProcW(window, message, wp, lp);
}

// The text entry window: keys as the display's window takes them.
LRESULT CALLBACK keyboard_proc(HWND window, UINT message, WPARAM wp, LPARAM lp) {
    Desktop& d = desktop();
    switch (message) {
        case WM_KEYDOWN:
        case WM_KEYUP:
        case WM_SYSKEYUP:
        case WM_CHAR:
        case WM_KILLFOCUS: return window_proc(window, message, wp, lp);
        case WM_CLOSE:  // no text after all; the app hides the keyboard
            display_push_event(DisplayEvent{DisplayEvent::kBack});
            display_keyboard_closed();
            ShowWindow(window, SW_HIDE);
            return 0;
        case WM_PAINT: {
            PAINTSTRUCT ps;
            HDC dc = BeginPaint(window, &ps);
            RECT r{};
            GetClientRect(window, &r);
            FillRect(dc, &r, GetSysColorBrush(COLOR_WINDOW));
            const int dpi = static_cast<int>(GetDpiForWindow(window));
            const auto font = [&](int points) {
                return CreateFontW(-MulDiv(points, dpi, 72), 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, L"Segoe UI");
            };
            SetBkMode(dc, TRANSPARENT);
            InflateRect(&r, -MulDiv(16, dpi, 96), -MulDiv(12, dpi, 96));
            std::wstring text = widen(d.entry.text);
            if (d.entry.secret) text.assign(text.size(), L'\x2022');
            const bool empty = text.empty();
            if (empty) text = widen(d.entry.hint);
            else text += L'|';
            HFONT large = font(16), small_ = font(9);
            HGDIOBJ old = SelectObject(dc, large);
            SetTextColor(dc, GetSysColor(empty ? COLOR_GRAYTEXT : COLOR_WINDOWTEXT));
            RECT top = r;
            top.bottom -= MulDiv(24, dpi, 96);
            DrawTextW(dc, text.c_str(), -1, &top, DT_NOPREFIX | DT_EDITCONTROL | DT_WORDBREAK);
            SelectObject(dc, small_);
            SetTextColor(dc, GetSysColor(COLOR_GRAYTEXT));
            DrawTextW(dc, L"Enter to confirm, Esc to cancel", -1, &r, DT_NOPREFIX | DT_SINGLELINE | DT_BOTTOM);
            SelectObject(dc, old);
            DeleteObject(large);
            DeleteObject(small_);
            EndPaint(window, &ps);
            return 0;
        }
    }
    return DefWindowProcW(window, message, wp, lp);
}

LRESULT CALLBACK layer_proc(HWND window, UINT message, WPARAM wp, LPARAM lp) {
    if (message == WM_ERASEBKGND) return 1;  // its swapchain paints everything
    if (message == WM_PAINT) {
        ValidateRect(window, nullptr);
        return 0;
    }
    return DefWindowProcW(window, message, wp, lp);
}

LRESULT CALLBACK runner_proc(HWND window, UINT message, WPARAM wp, LPARAM lp) {
    if (message == kRunMessage) {
        (*reinterpret_cast<const std::function<void()>*>(lp))();
        return 0;
    }
    return DefWindowProcW(window, message, wp, lp);
}

void window_thread(HANDLE ready) {
    Desktop& d = desktop();
    // Pixels are pixels: the app is told the density (display_init).
    SetThreadDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    WNDCLASSEXW wc{sizeof wc};
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.lpfnWndProc = window_proc;
    wc.lpszClassName = kWindowClass;
    RegisterClassExW(&wc);
    wc.lpfnWndProc = layer_proc;
    wc.lpszClassName = kLayerClass;
    RegisterClassExW(&wc);
    wc.lpfnWndProc = keyboard_proc;
    wc.lpszClassName = kKeyboardClass;
    RegisterClassExW(&wc);
    wc.lpfnWndProc = runner_proc;
    wc.lpszClassName = L"AXRBContainerRunner";
    RegisterClassExW(&wc);
    d.runner = CreateWindowExW(0, wc.lpszClassName, L"", 0, 0, 0, 0, 0, HWND_MESSAGE, nullptr, wc.hInstance, nullptr);
    SetEvent(ready);
    MSG message;
    while (GetMessageW(&message, nullptr, 0, 0) > 0) {
        TranslateMessage(&message);
        DispatchMessageW(&message);
    }
}

// Runs `f` on the window thread and waits for it. The display's lock must not be held: painting takes it.
void on_window_thread(const std::function<void()>& f) {
    Desktop& d = desktop();
    static std::once_flag once;
    std::call_once(once, [&] {
        HANDLE ready = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        std::thread thread(window_thread, ready);
        d.window_thread = GetThreadId(thread.native_handle());
        thread.detach();
        WaitForSingleObject(ready, INFINITE);
        CloseHandle(ready);
    });
    if (GetCurrentThreadId() == d.window_thread) f();
    else SendMessageW(d.runner, kRunMessage, 0, reinterpret_cast<LPARAM>(&f));
}

// Places and shows (or hides) a layer's window. Window thread.
void place_layer(Desktop& d, HWND window, const Rect& r, bool visible, bool on_top, HWND beneath) {
    if (!d.window) {
        // Off every monitor, but shown: the desktop compositor keeps its picture.
        SetWindowPos(window, nullptr, -30000, -30000, std::max(1, r.width()), std::max(1, r.height()),
                     SWP_NOZORDER | SWP_NOACTIVATE | (visible ? SWP_SHOWWINDOW : SWP_HIDEWINDOW));
        return;
    }
    SetWindowPos(window, beneath ? beneath : on_top || !d.overlay ? HWND_TOP : d.overlay, r.left, r.top, std::max(1, r.width()),
                 std::max(1, r.height()), SWP_NOACTIVATE | (visible ? SWP_SHOWWINDOW : SWP_HIDEWINDOW));
}

// The picture of a layer's window. Window thread.
bool capture_window(HWND window, bool client_only, std::vector<uint32_t>& pixels, int width, int height) {
    HDC screen = GetDC(nullptr);
    HDC dc = CreateCompatibleDC(screen);
    BITMAPINFO info = bitmap_info(width, height);
    void* bits = nullptr;
    bool ok = false;
    if (HBITMAP bitmap = CreateDIBSection(screen, &info, DIB_RGB_COLORS, &bits, nullptr, 0)) {
        HGDIOBJ old = SelectObject(dc, bitmap);
        constexpr UINT kRenderFullContent = 2;  // PW_RENDERFULLCONTENT: swapchains too
        ok = PrintWindow(window, dc, (client_only ? PW_CLIENTONLY : 0) | kRenderFullContent) != FALSE;
        GdiFlush();
        pixels.assign(static_cast<uint32_t*>(bits), static_cast<uint32_t*>(bits) + static_cast<size_t>(width) * height);
        for (uint32_t& p : pixels) p |= 0xff000000u;
        SelectObject(dc, old);
        DeleteObject(bitmap);
    }
    DeleteDC(dc);
    ReleaseDC(nullptr, screen);
    return ok;
}

}  // namespace

void display_wait_for_thread(os::Thread thread) { os::thread_wait(thread); }

// --- the app's window --------------------------------------------------------------------

void desktop_fit(DisplayOptions& options) {
    // 96 dpi on Windows are 160 on Android.
    const DPI_AWARENESS_CONTEXT old = SetThreadDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    double scale = GetDpiForSystem() / 96.0;
    RECT work{0, 0, 1920, 1080}, frame{0, 0, 0, 0};
    SystemParametersInfoW(SPI_GETWORKAREA, 0, &work, 0);
    AdjustWindowRectExForDpi(&frame, WS_OVERLAPPEDWINDOW, FALSE, 0, GetDpiForSystem());
    if (old) SetThreadDpiAwarenessContext(old);
    const double room_x = (work.right - work.left) - (frame.right - frame.left), room_y = (work.bottom - work.top) - (frame.bottom - frame.top);
    scale = std::min({scale, room_x / options.width, room_y / options.height});
    options.width = std::max(64, static_cast<int>(options.width * scale));
    options.height = std::max(64, static_cast<int>(options.height * scale));
    options.density = std::clamp(static_cast<int>(std::lround(options.density * scale)), 72, 960);
}

bool desktop_is_open() { return desktop().window != nullptr; }
bool desktop_is_minimized() { return IsIconic(desktop().window) != 0; }

bool desktop_open(const std::string& title, int size[2], std::string& error) {
    Desktop& d = desktop();
    const std::wstring text = widen(title);
    on_window_thread([&] {
        RECT r{0, 0, size[0], size[1]};
        AdjustWindowRectExForDpi(&r, WS_OVERLAPPEDWINDOW, FALSE, 0, GetDpiForSystem());
        d.window = CreateWindowExW(0, kWindowClass, text.c_str(), WS_OVERLAPPEDWINDOW, CW_USEDEFAULT, CW_USEDEFAULT, r.right - r.left,
                                   r.bottom - r.top, nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
        if (!d.window) {
            error = "cannot create the window (" + std::to_string(GetLastError()) + ")";
            return;
        }
        // Not the size asked for on a small monitor: the app takes what there is.
        RECT client{};
        if (GetClientRect(d.window, &client) && client.right > 0 && client.bottom > 0) {
            size[0] = client.right;
            size[1] = client.bottom;
        }
        if (d.icon) SendMessageW(d.window, WM_SETICON, ICON_BIG, reinterpret_cast<LPARAM>(d.icon));
    });
    return d.window != nullptr;
}

void desktop_show(bool activate) {
    Desktop& d = desktop();
    on_window_thread([&] { ShowWindow(d.window, activate ? SW_SHOW : SW_SHOWNOACTIVATE); });
}

void desktop_resize(int width, int height) {
    Desktop& d = desktop();
    on_window_thread([&] {
        RECT r{0, 0, width, height};
        AdjustWindowRectExForDpi(&r, WS_OVERLAPPEDWINDOW, FALSE, 0, GetDpiForWindow(d.window));
        SetWindowPos(d.window, nullptr, 0, 0, r.right - r.left, r.bottom - r.top, SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
    });
}

void desktop_set_title(const std::string& title) {
    Desktop& d = desktop();
    const std::wstring text = widen(title);
    on_window_thread([&] { SetWindowTextW(d.window, text.c_str()); });
}

void desktop_set_icon(const std::vector<uint32_t>& pixels, int width, int height) {
    Desktop& d = desktop();
    on_window_thread([&] {
        HBITMAP color = CreateBitmap(width, height, 1, 32, pixels.data());
        const std::vector<uint8_t> none(static_cast<size_t>((width + 15) / 16 * 2) * height);
        HBITMAP mask = CreateBitmap(width, height, 1, 1, none.data());
        ICONINFO info{TRUE, 0, 0, mask, color};
        d.icon = CreateIconIndirect(&info);
        DeleteObject(color);
        DeleteObject(mask);
        if (d.icon && d.window) {
            SendMessageW(d.window, WM_SETICON, ICON_BIG, reinterpret_cast<LPARAM>(d.icon));
            SendMessageW(d.window, WM_SETICON, ICON_SMALL, reinterpret_cast<LPARAM>(d.icon));
        }
    });
}

void desktop_repaint(const Rect* part) {
    Desktop& d = desktop();
    if (!d.window) return;
    if (!part) {
        InvalidateRect(d.window, nullptr, FALSE);
        return;
    }
    const RECT rect{part->left, part->top, part->right, part->bottom};
    InvalidateRect(d.window, &rect, FALSE);
}

void desktop_update_overlay() {
    on_window_thread([] { update_overlay(desktop()); });
}

void desktop_update_overlay(const Rect& part) {
    on_window_thread([&] { update_overlay(desktop(), {}, &part); });
}

void desktop_place_with_overlay(const std::vector<LayerPlace>& layers) {
    on_window_thread([&] { update_overlay(desktop(), layers); });
}

void desktop_close() {
    Desktop& d = desktop();
    video_layer_close(nullptr);
    on_window_thread([&] {
        if (d.window) DestroyWindow(d.window);  // the layers' windows with it
        d.window = d.overlay = nullptr;
        drop_overlay_bitmap(d);
    });
}

// --- native layers ---------------------------------------------------------------------------

void* desktop_layer_open(const Rect& rect) {
    Desktop& d = desktop();
    HWND window = nullptr;
    on_window_thread([&] {
        const int w = std::max(1, rect.width()), h = std::max(1, rect.height());
        // Disabled: the mouse goes to the window beneath, which has the views.
        if (d.window)
            window = CreateWindowExW(WS_EX_NOACTIVATE, kLayerClass, L"", WS_CHILD | WS_DISABLED | WS_CLIPSIBLINGS, rect.left, rect.top, w, h,
                                     d.window, nullptr, GetModuleHandleW(nullptr), nullptr);
        else
            window = CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE, kLayerClass, L"AXRB layer", WS_POPUP | WS_DISABLED, -30000, -30000, w,
                                     h, nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
    });
    return window;
}

void desktop_layer_place(void* layer, const Rect& rect, bool visible, bool on_top) {
    Desktop& d = desktop();
    on_window_thread([&] {
        if (!d.overlay) update_overlay(d);
        place_layer(d, static_cast<HWND>(layer), rect, visible, on_top);
        update_overlay(d);
    });
}

void desktop_layer_close(void* layer) {
    video_layer_close(static_cast<HWND>(layer));
    on_window_thread([&] {
        update_overlay(desktop());
        DestroyWindow(static_cast<HWND>(layer));
    });
}

bool desktop_shows_pictures() { return video_layers_work_at(desktop().window); }

bool desktop_layer_show(void* layer, const media::Picture& picture, int width, int height) {
    return video_layer_show(static_cast<HWND>(layer), picture, width, height);
}

bool desktop_capture(void* layer, std::vector<uint32_t>& pixels, int& width, int& height) {
    const HWND window = layer ? static_cast<HWND>(layer) : desktop().window;
    if (layer) {
        RECT size{};
        GetClientRect(window, &size);
        width = size.right;
        height = size.bottom;
    }
    bool ok = false;
    on_window_thread([&] { ok = capture_window(window, !layer, pixels, width, height); });
    return ok;
}

// --- text entry ------------------------------------------------------------------------------

void desktop_show_keyboard(const TextEntry& entry, bool again) {
    Desktop& d = desktop();
    on_window_thread([&] {
        d.entry = entry;
        if (!d.keyboard) {
            const int dpi = static_cast<int>(GetDpiForSystem()), width = MulDiv(560, dpi, 96), height = MulDiv(170, dpi, 96);
            d.keyboard = CreateWindowExW(WS_EX_TOPMOST, kKeyboardClass, L"Type here", WS_CAPTION | WS_SYSMENU, (GetSystemMetrics(SM_CXSCREEN) - width) / 2,
                                         (GetSystemMetrics(SM_CYSCREEN) - height) / 3, width, height, nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
        }
        if (!d.keyboard) return;
        if (!again) {
            ShowWindow(d.keyboard, SW_SHOW);
            // Windows may refuse the focus to a process in the background: then it asks for it.
            if (!SetForegroundWindow(d.keyboard)) FlashWindow(d.keyboard, TRUE);
        }
        InvalidateRect(d.keyboard, nullptr, FALSE);
    });
}

void desktop_hide_keyboard() {
    Desktop& d = desktop();
    on_window_thread([&] {
        if (d.keyboard) ShowWindow(d.keyboard, SW_HIDE);
    });
}

}  // namespace axrb::hle
