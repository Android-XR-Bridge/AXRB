// The desktop under display.cpp on macOS (display_desktop.h): Cocoa windows
// whose content is a tree of Core Animation layers. Bottom to top: the picture
// of the UI and the software layers, the native layers (a CAMetalLayer each,
// for MoltenVK's and ANGLE's swapchains), the UI again above them where it has
// something to show, and the native layers that are to be on top.
//
// AppKit belongs to the process's main thread. display_wait_for_thread runs its
// event loop there while the app's main thread is a thread of its own; every
// function here hands its work over and waits. Without a login session (ssh) or
// for the headless display there is no application object, only the run loop,
// which MoltenVK needs as well.
//
// Sizes and positions of display.h are pixels; AppKit's and Core Animation's
// are points, of which a Retina display has 2 x 2 pixels each.

#include "display_desktop.h"

#include "keys.h"

#include "../log.h"
#include "../platform/text.h"
#include "../session.h"
#include "../window.h"

#import <AppKit/AppKit.h>
#import <IOSurface/IOSurface.h>
#import <Metal/Metal.h>
#import <QuartzCore/QuartzCore.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <map>
#include <memory>
#include <mutex>

namespace {
using axrb::hle::DisplayEvent;
using axrb::hle::Rect;

// Whether the pictures of native layers can be asked for (desktop_capture):
// their textures are readable then, which costs the GPU a little.
std::atomic<bool> g_capture{false};
}  // namespace

// --- a native surface ------------------------------------------------------------------

// Remembers the texture it shows last, for screenshots: macOS gives nobody the
// content of a CAMetalLayer, and capturing the screen takes the user's consent.
@interface AXRBSurfaceLayer : CAMetalLayer
@property(atomic, strong) id<MTLTexture> shownTexture;
@property(atomic, strong) id<MTLTexture> newestTexture;
@end

@implementation AXRBSurfaceLayer
- (void)setFramebufferOnly:(BOOL)only {
    [super setFramebufferOnly:only && !g_capture];
}
- (id<CAMetalDrawable>)nextDrawable {
    id<CAMetalDrawable> drawable = [super nextDrawable];
    if (drawable && g_capture) {
        self.newestTexture = drawable.texture;
        __weak AXRBSurfaceLayer* weak = self;
        [drawable addPresentedHandler:^(id<MTLDrawable> shown) {
            weak.shownTexture = static_cast<id<CAMetalDrawable>>(shown).texture;
        }];
    }
    return drawable;
}
// No fades and slides when it is placed.
- (id<CAAction>)actionForKey:(NSString*)event {
    return nil;
}
@end

// --- windows ------------------------------------------------------------------------------

// Takes keys and the mouse and gives them to the display.
@interface AXRBInputView : NSView
@property(nonatomic) BOOL takesPointer;
- (void)releaseKeys;
@end

// The app's window's content.
@interface AXRBContentView : AXRBInputView
@end

// What the text entry window shows.
@interface AXRBKeyboardView : AXRBInputView
@end

// The headset's picture (display_gameplay). It fills the window; what does not
// fit its shape is cut off evenly.
@interface AXRBGameplayView : NSView
@property(nonatomic, strong) CAMetalLayer* metal;
@end

@interface AXRBWindowDelegate : NSObject <NSWindowDelegate>
@end

@interface AXRBApplicationDelegate : NSObject <NSApplicationDelegate>
@end

namespace axrb::hle {
namespace {

// The main thread's, except for what is atomic.
struct Desktop {
    std::atomic<bool> has_application{false};
    std::atomic<bool> open{false};
    std::atomic<bool> repaint_pending{false};
    NSWindow* window = nil;
    AXRBContentView* view = nil;
    CALayer* root = nil;     // of the view: black, top-left origin
    CALayer* picture = nil;
    CALayer* overlay = nil;
    NSImage* icon = nil;
    NSWindow* keyboard = nil;  // text entry
    AXRBKeyboardView* keyboard_view = nil;
    TextEntry entry;
    AXRBWindowDelegate* window_delegate = nil;
    AXRBApplicationDelegate* application_delegate = nil;
    std::map<uint64_t, void*> mirrors;  // host_window_for's layers, retained
    std::map<int, std::pair<int, int>> keys_down;  // the Mac's key code -> key code, unicode
    char16_t high_surrogate = 0;
    int repeats = 0;
};

// The window of display_gameplay. `queue` draws, one frame at a time.
struct Gameplay {
    std::atomic<bool> visible{true};  // on a screen, as far as macOS says
    std::atomic<bool> busy{false};
    NSWindow* window = nil;           // the main thread's
    dispatch_queue_t queue = dispatch_queue_create("AXRB gameplay window", DISPATCH_QUEUE_SERIAL);
    // The queue's:
    bool failed = false;
    CAMetalLayer* layer = nil;
    id<MTLCommandQueue> commands = nil;
    id<MTLRenderPipelineState> pipeline = nil;
};

Gameplay& gameplay() {
    static Gameplay* g = new Gameplay();
    return *g;
}

Desktop& desktop() {
    static Desktop* d = new Desktop();
    return *d;
}

// Bottom to top.
constexpr CGFloat kPictureZ = 0, kLayerZ = 1, kOverlayZ = 2, kTopLayerZ = 3;

// Runs `f` on the main thread and waits for it. The display's lock must not be
// held: painting takes it.
void on_main_thread(const std::function<void()>& f) {
    if ([NSThread isMainThread]) {
        @autoreleasepool {
            f();
        }
        return;
    }
    dispatch_sync(dispatch_get_main_queue(), ^{
        @autoreleasepool {
            f();
        }
    });
}

// Whether there is a window server to show something on.
bool has_window_server() {
    CFDictionaryRef session = CGSessionCopyCurrentDictionary();
    if (session) CFRelease(session);
    return session != nullptr;
}

// Changes to layers without their implicit animations.
struct Unanimated {
    Unanimated() {
        [CATransaction begin];
        [CATransaction setDisableActions:YES];
    }
    ~Unanimated() { [CATransaction commit]; }
};

CGFloat scale_of(NSWindow* window) { return window ? window.backingScaleFactor : 1; }

CGRect points(const Rect& r, CGFloat scale) {
    return CGRectMake(r.left / scale, r.top / scale, std::max(1, r.width()) / scale, std::max(1, r.height()) / scale);
}

CGColorSpaceRef srgb() {
    static const CGColorSpaceRef space = CGColorSpaceCreateWithName(kCGColorSpaceSRGB);
    return space;
}

// Of premultiplied 0xAARRGGBB, which it takes over.
CGImageRef image_of(std::vector<uint32_t>&& pixels, int width, int height) CF_RETURNS_RETAINED;
CGImageRef image_of(std::vector<uint32_t>&& pixels, int width, int height) {
    auto* kept = new std::vector<uint32_t>(std::move(pixels));
    CGDataProviderRef provider = CGDataProviderCreateWithData(kept, kept->data(), kept->size() * 4, [](void* info, const void*, size_t) {
        delete static_cast<std::vector<uint32_t>*>(info);
    });
    CGImageRef image = CGImageCreate(static_cast<size_t>(width), static_cast<size_t>(height), 8, 32, static_cast<size_t>(width) * 4, srgb(),
                                     static_cast<CGBitmapInfo>(kCGImageAlphaPremultipliedFirst) | kCGBitmapByteOrder32Little, provider, nullptr,
                                     false, kCGRenderingIntentDefault);
    CGDataProviderRelease(provider);
    return image;
}

// Gives a layer a picture, shown pixel by pixel from the top left corner.
void show_image(CALayer* layer, std::vector<uint32_t>&& pixels, int width, int height, CGFloat scale) {
    CGImageRef image = image_of(std::move(pixels), width, height);
    layer.contents = (__bridge_transfer id)image;
    layer.contentsScale = scale;
    layer.frame = CGRectMake(0, 0, width / scale, height / scale);
}

void paint() {
    Desktop& d = desktop();
    if (!d.window) return;
    std::vector<uint32_t> pixels;
    std::vector<Rect> holes;  // the native layers are above the picture
    int width = 0, height = 0;
    if (!display_picture(pixels, width, height, holes) || width <= 0 || height <= 0) return;
    const Unanimated change;
    show_image(d.picture, std::move(pixels), width, height, scale_of(d.window));
}

void update_overlay() {
    Desktop& d = desktop();
    if (!d.window) return;
    std::vector<uint32_t> pixels;
    int width = 0, height = 0;
    const Unanimated change;
    if (!display_overlay_picture(pixels, width, height) || width <= 0 || height <= 0) {
        d.overlay.hidden = YES;
        d.overlay.contents = nil;
        return;
    }
    show_image(d.overlay, std::move(pixels), width, height, scale_of(d.window));
    d.overlay.hidden = NO;
}

void push_size() {
    Desktop& d = desktop();
    if (!d.view) return;
    const NSSize size = [d.view convertSizeToBacking:d.view.bounds.size];
    DisplayEvent e;
    e.kind = DisplayEvent::kResize;
    e.width = static_cast<int>(std::lround(size.width));
    e.height = static_cast<int>(std::lround(size.height));
    if (e.width > 0 && e.height > 0) display_push_event(e);
}

// --- keys -------------------------------------------------------------------------------

// The key codes of a Mac's keyboard (HIToolbox/Events.h, kVK_*) by the
// position on the US layout, as KeyEvent key codes.
int key_code_for_mac(unsigned short key) {
    static constexpr struct {
        unsigned char key, code;
    } table[] = {
        {0x00, 29}, {0x0b, 30}, {0x08, 31}, {0x02, 32}, {0x0e, 33}, {0x03, 34}, {0x05, 35}, {0x04, 36}, {0x22, 37},  // A B C D E F G H I
        {0x26, 38}, {0x28, 39}, {0x25, 40}, {0x2e, 41}, {0x2d, 42}, {0x1f, 43}, {0x23, 44}, {0x0c, 45}, {0x0f, 46},  // J K L M N O P Q R
        {0x01, 47}, {0x11, 48}, {0x20, 49}, {0x09, 50}, {0x0d, 51}, {0x07, 52}, {0x10, 53}, {0x06, 54},              // S T U V W X Y Z
        {0x1d, 7}, {0x12, 8}, {0x13, 9}, {0x14, 10}, {0x15, 11}, {0x17, 12}, {0x16, 13}, {0x1a, 14}, {0x1c, 15}, {0x19, 16},  // 0 to 9
        {0x2b, 55}, {0x2f, 56}, {0x1b, 69}, {0x18, 70}, {0x21, 71}, {0x1e, 72}, {0x2a, 73}, {0x29, 74}, {0x27, 75}, {0x2c, 76},
        {0x32, 68}, {0x0a, 68},                                                              // grave, and the ISO keyboard's extra key
        {0x24, 66}, {0x30, 61}, {0x31, 62}, {0x33, 67}, {0x75, 112}, {0x35, 111},             // return tab space delete forward-delete escape
        {0x7b, 21}, {0x7c, 22}, {0x7d, 20}, {0x7e, 19},                                       // arrows
        {0x73, 122}, {0x77, 123}, {0x74, 92}, {0x79, 93}, {0x72, 124},                        // home end page-up page-down help (insert)
        {0x38, 59}, {0x3c, 60}, {0x3b, 113}, {0x3e, 114}, {0x3a, 57}, {0x3d, 58}, {0x37, 117}, {0x36, 118}, {0x39, 115},
        {0x47, 143}, {0x4b, 154}, {0x43, 155}, {0x4e, 156}, {0x45, 157}, {0x41, 158}, {0x4c, 160}, {0x51, 161},  // number pad
        {0x52, 144}, {0x53, 145}, {0x54, 146}, {0x55, 147}, {0x56, 148}, {0x57, 149}, {0x58, 150}, {0x59, 151}, {0x5b, 152}, {0x5c, 153},
        {0x7a, 131}, {0x78, 132}, {0x63, 133}, {0x76, 134}, {0x60, 135}, {0x61, 136}, {0x62, 137}, {0x64, 138}, {0x65, 139}, {0x6d, 140},
        {0x67, 141}, {0x6f, 142},                                                             // F1 to F12
        {0x48, 24}, {0x49, 25}, {0x4a, 164},                                                  // volume up, down, mute
    };
    for (const auto& entry : table)
        if (entry.key == key) return entry.code;
    return 0;
}

int meta_of(NSEventModifierFlags flags) {
    int meta = 0;
    if (flags & NSEventModifierFlagShift) meta |= kMetaShift;
    if (flags & NSEventModifierFlagControl) meta |= kMetaCtrl;
    if (flags & NSEventModifierFlagOption) meta |= kMetaAlt;
    if (flags & NSEventModifierFlagCapsLock) meta |= kMetaCapsLock;
    return meta;
}

void push_key(int action, int key_code, int unicode, int repeat, NSEventModifierFlags flags) {
    DisplayEvent e;
    e.kind = DisplayEvent::kKey;
    e.action = action;
    e.key_code = key_code;
    e.unicode = unicode;
    e.meta = meta_of(flags);
    e.repeat = repeat;
    e.time = display_now_ms();
    display_push_event(e);
}

void push_back() {
    DisplayEvent e;
    e.kind = DisplayEvent::kBack;
    display_push_event(e);
}

// The code point a key types; 0 for one that types none (AppKit has the arrow
// and function keys as characters of a private range).
int text_of(NSEvent* event, char16_t& high) {
    int typed = 0;
    NSString* text = event.characters;
    for (NSUInteger i = 0; i < text.length; ++i) {
        const char16_t unit = static_cast<char16_t>([text characterAtIndex:i]);
        if (unit >= 0xf700 && unit <= 0xf8ff) continue;
        if (const int c = typed_character(unit, high)) typed = c;
    }
    return typed;
}

// --- windows ---------------------------------------------------------------------------

NSWindow* make_window(NSString* title, NSSize content, NSWindowStyleMask style) {
    Desktop& d = desktop();
    NSWindow* window = [[NSWindow alloc] initWithContentRect:NSMakeRect(0, 0, content.width, content.height)
                                                   styleMask:style
                                                     backing:NSBackingStoreBuffered
                                                       defer:NO];
    window.releasedWhenClosed = NO;
    window.title = title;
    if (!d.window_delegate) d.window_delegate = [[AXRBWindowDelegate alloc] init];
    window.delegate = d.window_delegate;
    window.tabbingMode = NSWindowTabbingModeDisallowed;
    [window center];
    return window;
}

NSString* string_of(const std::string& utf8) {
    NSString* text = [NSString stringWithUTF8String:utf8.c_str()];
    return text ? text : @"";
}

// A program with a place in the Dock and a menu bar.
void become_regular() {
    if (NSApp.activationPolicy != NSApplicationActivationPolicyRegular) [NSApp setActivationPolicy:NSApplicationActivationPolicyRegular];
}

// Command-Q and Command-W; the app decides (Activity.finish).
void make_menu() {
    NSMenu* bar = [[NSMenu alloc] init];
    NSMenuItem* item = [bar addItemWithTitle:@"" action:nil keyEquivalent:@""];
    NSMenu* menu = [[NSMenu alloc] init];
    [menu addItemWithTitle:@"Hide" action:@selector(hide:) keyEquivalent:@"h"];
    [menu addItem:[NSMenuItem separatorItem]];
    [menu addItemWithTitle:@"Close Window" action:@selector(performClose:) keyEquivalent:@"w"];
    [menu addItemWithTitle:@"Quit" action:@selector(terminate:) keyEquivalent:@"q"];
    item.submenu = menu;
    NSApp.mainMenu = bar;
}

// --- pictures of native layers ----------------------------------------------------------------

float half_to_float(uint16_t h) {
    const int exponent = h >> 10 & 31, mantissa = h & 1023;
    const float value = exponent == 0 ? std::ldexp(static_cast<float>(mantissa), -24)
                                      : exponent == 31 ? 1.0f : std::ldexp(static_cast<float>(mantissa + 1024), exponent - 25);
    return h & 0x8000 ? -value : value;
}

// The texture as opaque 0xAARRGGBB.
bool read_texture(id<MTLTexture> texture, std::vector<uint32_t>& pixels, int& width, int& height) {
    if (!texture || texture.framebufferOnly) return false;
    size_t bytes = 4;
    switch (texture.pixelFormat) {
        case MTLPixelFormatBGRA8Unorm:
        case MTLPixelFormatBGRA8Unorm_sRGB:
        case MTLPixelFormatRGBA8Unorm:
        case MTLPixelFormatRGBA8Unorm_sRGB:
        case MTLPixelFormatBGR10A2Unorm:
        case MTLPixelFormatRGB10A2Unorm: break;
        case MTLPixelFormatRGBA16Float: bytes = 8; break;
        default: LOGW("display", "no screenshot of pixel format %d", static_cast<int>(texture.pixelFormat)); return false;
    }
    const NSUInteger w = texture.width, h = texture.height, row = (w * bytes + 255) & ~NSUInteger{255};
    id<MTLCommandQueue> queue = [texture.device newCommandQueue];
    id<MTLBuffer> buffer = [texture.device newBufferWithLength:row * h options:MTLResourceStorageModeShared];
    id<MTLCommandBuffer> commands = [queue commandBuffer];
    id<MTLBlitCommandEncoder> copy = [commands blitCommandEncoder];
    if (!buffer || !copy) return false;
    [copy copyFromTexture:texture
                     sourceSlice:0
                     sourceLevel:0
                    sourceOrigin:MTLOriginMake(0, 0, 0)
                      sourceSize:MTLSizeMake(w, h, 1)
                        toBuffer:buffer
               destinationOffset:0
          destinationBytesPerRow:row
        destinationBytesPerImage:row * h];
    [copy endEncoding];
    [commands commit];
    [commands waitUntilCompleted];
    if (commands.status != MTLCommandBufferStatusCompleted) return false;

    width = static_cast<int>(w);
    height = static_cast<int>(h);
    pixels.resize(w * h);
    for (NSUInteger y = 0; y < h; ++y) {
        const auto* line = static_cast<const uint8_t*>(buffer.contents) + y * row;
        const auto* words = reinterpret_cast<const uint32_t*>(line);
        const auto* halves = reinterpret_cast<const uint16_t*>(line);
        uint32_t* out = pixels.data() + y * w;
        for (NSUInteger x = 0; x < w; ++x) {
            const uint32_t p = words[bytes == 4 ? x : 0];
            uint32_t rgb = 0;
            switch (texture.pixelFormat) {
                case MTLPixelFormatRGBA8Unorm:
                case MTLPixelFormatRGBA8Unorm_sRGB: rgb = (p & 0xff) << 16 | (p & 0xff00) | (p >> 16 & 0xff); break;
                case MTLPixelFormatBGR10A2Unorm: rgb = (p >> 22 & 0xff) << 16 | (p >> 12 & 0xff) << 8 | (p >> 2 & 0xff); break;
                case MTLPixelFormatRGB10A2Unorm: rgb = (p >> 2 & 0xff) << 16 | (p >> 12 & 0xff) << 8 | (p >> 22 & 0xff); break;
                case MTLPixelFormatRGBA16Float:
                    for (int c = 0; c < 3; ++c)
                        rgb = rgb << 8 | static_cast<uint32_t>(std::lround(std::clamp(half_to_float(halves[x * 4 + static_cast<NSUInteger>(c)]), 0.0f, 1.0f) * 255));
                    break;
                default: rgb = p & 0xffffff; break;
            }
            out[x] = 0xff000000u | rgb;
        }
    }
    return true;
}

bool capture_layer(AXRBSurfaceLayer* layer, std::vector<uint32_t>& pixels, int& width, int& height) {
    // A layer that is on no screen may never be told of its presented frames.
    id<MTLTexture> shown = layer.shownTexture;
    return read_texture(shown ? shown : layer.newestTexture, pixels, width, height);
}

// `source` scaled into `rect` of `out`.
void draw_into(std::vector<uint32_t>& out, int width, int height, const Rect& rect, const std::vector<uint32_t>& source, int w, int h) {
    for (int y = std::max(0, rect.top); y < std::min(height, rect.bottom); ++y) {
        const uint32_t* from = source.data() + static_cast<size_t>((y - rect.top) * static_cast<int64_t>(h) / rect.height()) * static_cast<size_t>(w);
        for (int x = std::max(0, rect.left); x < std::min(width, rect.right); ++x)
            out[static_cast<size_t>(y) * static_cast<size_t>(width) + static_cast<size_t>(x)] = from[(x - rect.left) * static_cast<int64_t>(w) / rect.width()];
    }
}

// The app's window as it is put together: its picture, its native layers, the UI above them.
bool capture_window(std::vector<uint32_t>& pixels, int width, int height) {
    Desktop& d = desktop();
    std::vector<Rect> holes;
    int w = 0, h = 0;
    if (!display_picture(pixels, w, h, holes) || w != width || h != height) return false;
    const CGFloat scale = scale_of(d.window);
    const auto draw_layers = [&](CGFloat z) {
        for (CALayer* sub in d.root.sublayers) {
            if (sub.hidden || sub.zPosition != z || ![sub isKindOfClass:[AXRBSurfaceLayer class]]) continue;
            std::vector<uint32_t> content;
            int cw = 0, ch = 0;
            if (!capture_layer(static_cast<AXRBSurfaceLayer*>(sub), content, cw, ch)) continue;
            const CGRect f = sub.frame;
            const Rect rect{static_cast<int>(std::lround(f.origin.x * scale)), static_cast<int>(std::lround(f.origin.y * scale)),
                            static_cast<int>(std::lround((f.origin.x + f.size.width) * scale)), static_cast<int>(std::lround((f.origin.y + f.size.height) * scale))};
            draw_into(pixels, width, height, rect, content, cw, ch);
        }
    };
    draw_layers(kLayerZ);
    std::vector<uint32_t> above;
    if (display_overlay_picture(above, w, h) && above.size() == pixels.size()) {
        for (size_t i = 0; i < pixels.size(); ++i) {
            const uint32_t s = above[i], b = pixels[i], k = 255 - (s >> 24);
            const uint32_t rb = ((b & 0xff00ff) * k + 0x800080) >> 8 & 0xff00ff, g = ((b >> 8 & 0xff) * k + 0x80) >> 8;
            if (k != 255 || s) pixels[i] = 0xff000000u | ((s & 0xffffff) + rb + (g << 8));
        }
    }
    draw_layers(kTopLayerZ);
    return true;
}

AXRBSurfaceLayer* make_surface_layer(CGRect frame, CGFloat scale) {
    AXRBSurfaceLayer* layer = [AXRBSurfaceLayer layer];
    layer.device = MTLCreateSystemDefaultDevice();
    layer.contentsScale = scale;
    layer.frame = frame;
    layer.opaque = YES;
    layer.framebufferOnly = YES;
    return layer;
}

}  // namespace
}  // namespace axrb::hle

using namespace axrb;
using namespace axrb::hle;

// --- the views -------------------------------------------------------------------------------

@implementation AXRBInputView
- (BOOL)isFlipped {
    return YES;
}
- (BOOL)acceptsFirstResponder {
    return YES;
}
- (BOOL)acceptsFirstMouse:(NSEvent*)event {
    return YES;
}

- (void)keyDown:(NSEvent*)event {
    if (event.modifierFlags & NSEventModifierFlagCommand) return [super keyDown:event];
    Desktop& d = desktop();
    if (event.keyCode == 0x35) {  // escape
        if (!event.isARepeat) push_back();
        return;
    }
    d.repeats = event.isARepeat ? d.repeats + 1 : 0;
    const int code = key_code_for_mac(event.keyCode), unicode = text_of(event, d.high_surrogate);
    if (!code && !unicode) return;
    d.keys_down[event.keyCode] = {code, unicode};
    push_key(0, code, unicode, d.repeats, event.modifierFlags);
}
- (void)keyUp:(NSEvent*)event {
    Desktop& d = desktop();
    const auto it = d.keys_down.find(event.keyCode);
    if (it == d.keys_down.end()) return;
    push_key(1, it->second.first, it->second.second, 0, event.modifierFlags);
    d.keys_down.erase(it);
}
// Shift, control, option, command and caps lock come as this.
- (void)flagsChanged:(NSEvent*)event {
    Desktop& d = desktop();
    const int code = key_code_for_mac(event.keyCode);
    if (!code) return;
    const auto it = d.keys_down.find(event.keyCode);
    if (it != d.keys_down.end()) {
        push_key(1, code, 0, 0, event.modifierFlags);
        d.keys_down.erase(it);
        return;
    }
    push_key(0, code, 0, 0, event.modifierFlags);
    if (event.keyCode == 0x39) push_key(1, code, 0, 0, event.modifierFlags);  // caps lock is only told when it changes
    else d.keys_down[event.keyCode] = {code, 0};
}
- (void)releaseKeys {
    Desktop& d = desktop();
    for (const auto& [key, down] : d.keys_down) push_key(1, down.first, down.second, 0, 0);
    d.keys_down.clear();
}

- (void)pushPointer:(int)action event:(NSEvent*)event {
    if (!self.takesPointer) return;
    const NSPoint at = [self convertPoint:event.locationInWindow fromView:nil];
    const CGFloat scale = scale_of(self.window);
    DisplayEvent e;
    e.action = action;
    e.x = static_cast<float>(at.x * scale);
    e.y = static_cast<float>(at.y * scale);
    e.time = display_now_ms();
    display_push_event(e);
}
- (void)mouseDown:(NSEvent*)event {
    [self pushPointer:0 event:event];
}
- (void)mouseDragged:(NSEvent*)event {
    [self pushPointer:2 event:event];
}
- (void)mouseUp:(NSEvent*)event {
    [self pushPointer:1 event:event];
}
- (void)otherMouseUp:(NSEvent*)event {
    if (event.buttonNumber == 3) push_back();  // the mouse's back button
}
- (void)scrollWheel:(NSEvent*)event {
    if (!self.takesPointer || event.scrollingDeltaY == 0) return;
    const NSPoint at = [self convertPoint:event.locationInWindow fromView:nil];
    const CGFloat scale = scale_of(self.window);
    DisplayEvent e;
    e.kind = DisplayEvent::kScroll;
    e.x = static_cast<float>(at.x * scale);
    e.y = static_cast<float>(at.y * scale);
    // Android moves its views by 64 dp for a scroll of 1: a trackpad's points
    // then move them exactly along. A wheel gives lines.
    e.scroll = static_cast<float>(event.hasPreciseScrollingDeltas ? event.scrollingDeltaY / 64 : event.scrollingDeltaY);
    e.time = display_now_ms();
    display_push_event(e);
}
@end

@implementation AXRBContentView
- (void)setFrameSize:(NSSize)size {
    [super setFrameSize:size];
    push_size();
}
- (void)viewDidChangeBackingProperties {
    [super viewDidChangeBackingProperties];
    // Another display: more or fewer pixels in the same points.
    push_size();
}
@end

@implementation AXRBKeyboardView
- (void)drawRect:(NSRect)dirty {
    const Desktop& d = desktop();
    [NSColor.windowBackgroundColor setFill];
    NSRectFill(self.bounds);
    NSRect area = NSInsetRect(self.bounds, 16, 12);
    NSString* text = string_of(d.entry.text);
    if (d.entry.secret) text = [@"" stringByPaddingToLength:text.length withString:@"\u2022" startingAtIndex:0];
    const BOOL empty = text.length == 0;
    text = empty ? string_of(d.entry.hint) : [text stringByAppendingString:@"|"];
    NSRect top = area;
    top.size.height -= 24;
    [text drawInRect:top
        withAttributes:@{
            NSFontAttributeName : [NSFont systemFontOfSize:20],
            NSForegroundColorAttributeName : empty ? NSColor.tertiaryLabelColor : NSColor.labelColor
        }];
    NSRect bottom = area;
    bottom.origin.y = NSMaxY(area) - 16;
    bottom.size.height = 16;
    [@"Return to confirm, Esc to cancel" drawInRect:bottom
                                     withAttributes:@{
                                         NSFontAttributeName : [NSFont systemFontOfSize:12],
                                         NSForegroundColorAttributeName : NSColor.secondaryLabelColor
                                     }];
}
@end

@implementation AXRBGameplayView
- (void)fit {
    const NSSize size = [self convertSizeToBacking:self.bounds.size];
    if (size.width < 1 || size.height < 1) return;
    self.metal.contentsScale = self.window ? self.window.backingScaleFactor : 1;
    self.metal.drawableSize = size;
}
- (void)setFrameSize:(NSSize)size {
    [super setFrameSize:size];
    [self fit];
}
- (void)viewDidChangeBackingProperties {
    [super viewDidChangeBackingProperties];
    [self fit];
}
- (void)viewDidMoveToWindow {
    [super viewDidMoveToWindow];
    [self fit];
}
@end

@implementation AXRBWindowDelegate
- (void)windowDidChangeOcclusionState:(NSNotification*)notification {
    if (NSWindow* window = notification.object; window == gameplay().window)
        gameplay().visible = (window.occlusionState & NSWindowOcclusionStateVisible) != 0;
}
- (BOOL)windowShouldClose:(NSWindow*)window {
    Desktop& d = desktop();
    if (window == d.keyboard) {  // no text after all; the app hides the keyboard
        push_back();
        display_keyboard_closed();
        [window orderOut:nil];
        return NO;
    }
    // The app decides (Activity.finish); display_close takes the window away.
    LOGI("display", "window closed");
    request_session_end("window closed");
    return NO;
}
- (void)windowDidResignKey:(NSNotification*)notification {
    if (NSWindow* window = notification.object; [window.contentView isKindOfClass:[AXRBInputView class]])
        [static_cast<AXRBInputView*>(window.contentView) releaseKeys];
}
@end

@implementation AXRBApplicationDelegate
- (NSApplicationTerminateReply)applicationShouldTerminate:(NSApplication*)application {
    request_session_end("quit");
    return NSTerminateCancel;
}
- (BOOL)applicationSupportsSecureRestorableState:(NSApplication*)application {
    return YES;
}
@end

namespace axrb {

// The mirror of a headset app's surface: a window of its own.
void* host_window_for(uint64_t native_window, int32_t width, int32_t height) {
    Desktop& d = desktop();
    void* result = nullptr;
    on_main_thread([&] {
        if (const auto it = d.mirrors.find(native_window); it != d.mirrors.end()) {
            result = it->second;
            return;
        }
        const double w = width > 0 ? width : 1920, h = height > 0 ? height : 1080;
        if (!d.has_application) {
            result = const_cast<void*>(CFBridgingRetain(make_surface_layer(CGRectMake(0, 0, w, h), 1)));
        } else {
            // Into three quarters of the screen, keeping the surface's aspect.
            const NSRect room = NSScreen.mainScreen ? NSScreen.mainScreen.visibleFrame : NSMakeRect(0, 0, 1440, 900);
            const CGFloat pixels = NSScreen.mainScreen ? NSScreen.mainScreen.backingScaleFactor : 1;
            const double scale = std::min({1 / pixels, room.size.width * 0.75 / w, room.size.height * 0.75 / h});
            const NSSize size = NSMakeSize(std::max(64.0, std::floor(w * scale)), std::max(64.0, std::floor(h * scale)));
            NSWindow* window = make_window(@"AXRB", size, NSWindowStyleMaskTitled | NSWindowStyleMaskClosable | NSWindowStyleMaskMiniaturizable | NSWindowStyleMaskResizable);
            AXRBInputView* view = [[AXRBInputView alloc] initWithFrame:NSMakeRect(0, 0, size.width, size.height)];
            AXRBSurfaceLayer* layer = make_surface_layer(CGRectMake(0, 0, size.width, size.height), window.backingScaleFactor);
            view.layer = layer;  // the view keeps its size
            view.wantsLayer = YES;
            window.contentView = view;
            become_regular();
            [window orderFrontRegardless];
            result = const_cast<void*>(CFBridgingRetain(layer));
        }
        d.mirrors[native_window] = result;
    });
    LOGI("window", "surface window %p for ANativeWindow %llx (%dx%d)", result, static_cast<unsigned long long>(native_window), width, height);
    return result;
}

namespace hle {

void display_wait_for_thread(os::Thread thread) {
    Desktop& d = desktop();
    const DisplayKind kind = display_info().kind;
    if (kind == DisplayKind::kHeadless) g_capture = true;
    // The app is at work although it may have no window in front, or none at
    // all: no naps, no coalesced timers.
    id<NSObject> activity = [NSProcessInfo.processInfo beginActivityWithOptions:NSActivityUserInitiated | NSActivityLatencyCritical
                                                                         reason:@"An Android app is running"];
    const bool application = kind != DisplayKind::kHeadless && has_window_server();
    if (application) {
        [NSApplication sharedApplication];
        d.application_delegate = [[AXRBApplicationDelegate alloc] init];
        NSApp.delegate = d.application_delegate;
        [NSApp setActivationPolicy:kind == DisplayKind::kWindow ? NSApplicationActivationPolicyRegular : NSApplicationActivationPolicyAccessory];
        make_menu();
        if (d.icon) NSApp.applicationIconImage = d.icon;
        [NSApp finishLaunching];
        d.has_application = true;
    } else if (kind == DisplayKind::kWindow) {
        LOGE("display", "no window server: windows need a login session at the Mac (or --display headless)");
    }
    struct Waiter {
        os::Thread thread;
        std::atomic<bool> done{false};
    };
    static Waiter waiter;  // outlives a thread that is still waiting when the process ends
    waiter.thread = thread;
    os::thread_close(os::thread_start(
        [](void*) {
            os::set_this_thread_name("AXRB end");
            os::thread_wait(waiter.thread);
            waiter.done = true;
            dispatch_async(dispatch_get_main_queue(), ^{
                if (desktop().has_application) {
                    [NSApp stop:nil];  // takes effect after an event
                    [NSApp postEvent:[NSEvent otherEventWithType:NSEventTypeApplicationDefined
                                                        location:NSZeroPoint
                                                   modifierFlags:0
                                                       timestamp:0
                                                    windowNumber:0
                                                         context:nil
                                                         subtype:0
                                                           data1:0
                                                           data2:0]
                             atStart:NO];
                }
                CFRunLoopStop(CFRunLoopGetMain());
            });
        },
        nullptr, 256u << 10, false, nullptr));
    while (!waiter.done) {
        @autoreleasepool {
            if (application) [NSApp run];
            else CFRunLoopRunInMode(kCFRunLoopDefaultMode, 1.0, false);
        }
    }
    [NSProcessInfo.processInfo endActivity:activity];
}

// --- the headset's picture ----------------------------------------------------------------

namespace {

constexpr const char* kGameplayShader = R"(
#include <metal_stdlib>
using namespace metal;
struct Corner { float4 position [[position]]; float2 at; };
vertex Corner corner(uint id [[vertex_id]], constant float4& part [[buffer(0)]]) {
    const float2 p = float2((id << 1) & 2, id & 2);  // one triangle over everything
    return {float4(p.x * 2 - 1, 1 - p.y * 2, 0, 1), part.xy + p * part.zw};
}
fragment float4 picture(Corner in [[stage_in]], texture2d<float> from [[texture(0)]], constant bool& linear_light [[buffer(0)]]) {
    constexpr sampler smooth(filter::linear, address::clamp_to_edge);
    float3 c = saturate(from.sample(smooth, in.at).rgb);
    if (linear_light) c = select(1.055 * pow(c, 1 / 2.4) - 0.055, c * 12.92, c <= 0.0031308);
    return float4(c, 1);
})";

// On the gameplay queue. False: there will be no window.
bool open_gameplay(const GameplayFrame& frame, const std::string& title) {
    Gameplay& g = gameplay();
    if (g.layer) return true;
    if (g.failed || !desktop().has_application) return false;
    g.failed = true;
    id<MTLDevice> device = MTLCreateSystemDefaultDevice();
    NSError* error = nil;
    id<MTLLibrary> library = [device newLibraryWithSource:@(kGameplayShader) options:nil error:&error];
    if (library) {
        MTLRenderPipelineDescriptor* d = [[MTLRenderPipelineDescriptor alloc] init];
        d.vertexFunction = [library newFunctionWithName:@"corner"];
        d.fragmentFunction = [library newFunctionWithName:@"picture"];
        d.colorAttachments[0].pixelFormat = MTLPixelFormatBGRA8Unorm;
        g.pipeline = [device newRenderPipelineStateWithDescriptor:d error:&error];
    }
    g.commands = [device newCommandQueue];
    if (!g.pipeline || !g.commands) {
        LOGW("display", "no gameplay window: %s", error ? error.localizedDescription.UTF8String : "no Metal device");
        return false;
    }
    on_main_thread([&] {
        // 4:3, half the screen's height or so.
        const NSRect room = NSScreen.mainScreen ? NSScreen.mainScreen.visibleFrame : NSMakeRect(0, 0, 1440, 900);
        const CGFloat height = std::floor(std::min(room.size.height * 0.65, room.size.width * 0.65 * 3 / 4));
        const NSSize size = NSMakeSize(std::floor(height * 4 / 3), height);
        g.window = make_window(string_of(title.empty() ? "AXRB" : title), size,
                               NSWindowStyleMaskTitled | NSWindowStyleMaskClosable | NSWindowStyleMaskMiniaturizable | NSWindowStyleMaskResizable);
        g.window.contentMinSize = NSMakeSize(240, 180);
        g.window.collectionBehavior = NSWindowCollectionBehaviorFullScreenPrimary;
        CAMetalLayer* layer = [CAMetalLayer layer];
        layer.device = device;
        layer.pixelFormat = MTLPixelFormatBGRA8Unorm;
        layer.colorspace = srgb();
        layer.opaque = YES;
        AXRBGameplayView* view = [[AXRBGameplayView alloc] initWithFrame:NSMakeRect(0, 0, size.width, size.height)];
        view.metal = layer;
        view.layer = layer;
        view.wantsLayer = YES;
        g.window.contentView = view;
        become_regular();
        [g.window orderFrontRegardless];  // the keys stay where they are
        g.layer = layer;
    });
    g.failed = false;
    LOGI("display", "gameplay window: the left eye, %dx%d", frame.width, frame.height);
    return true;
}

void draw_gameplay(const GameplayFrame& frame, const std::string& title) {
    Gameplay& g = gameplay();
    if (!open_gameplay(frame, title)) return;
    IOSurfaceRef surface = static_cast<IOSurfaceRef>(frame.surface);
    const size_t width = IOSurfaceGetWidth(surface), height = IOSurfaceGetHeight(surface);
    MTLTextureDescriptor* d = [MTLTextureDescriptor
        texture2DDescriptorWithPixelFormat:frame.linear ? MTLPixelFormatRGBA16Float : frame.rgba ? MTLPixelFormatRGBA8Unorm : MTLPixelFormatBGRA8Unorm
                                     width:width
                                    height:height
                                 mipmapped:NO];
    d.usage = MTLTextureUsageShaderRead;
    id<MTLTexture> from = [g.layer.device newTextureWithDescriptor:d iosurface:surface plane:0];
    id<CAMetalDrawable> drawable = from ? [g.layer nextDrawable] : nil;
    if (!drawable) return;
    // The middle of the eye's picture, in the window's shape.
    const float shape = static_cast<float>(drawable.texture.width) / static_cast<float>(drawable.texture.height);
    float w = static_cast<float>(frame.width), h = static_cast<float>(frame.height);
    if (w > h * shape) w = h * shape;
    else h = w / shape;
    const float part[4] = {(static_cast<float>(frame.x) + (static_cast<float>(frame.width) - w) / 2) / static_cast<float>(width),
                           (static_cast<float>(frame.y) + (static_cast<float>(frame.height) - h) / 2) / static_cast<float>(height),
                           w / static_cast<float>(width), h / static_cast<float>(height)};
    MTLRenderPassDescriptor* pass = [MTLRenderPassDescriptor renderPassDescriptor];
    pass.colorAttachments[0].texture = drawable.texture;
    pass.colorAttachments[0].loadAction = MTLLoadActionDontCare;
    pass.colorAttachments[0].storeAction = MTLStoreActionStore;
    id<MTLCommandBuffer> commands = [g.commands commandBuffer];
    id<MTLRenderCommandEncoder> encoder = [commands renderCommandEncoderWithDescriptor:pass];
    [encoder setRenderPipelineState:g.pipeline];
    [encoder setVertexBytes:part length:sizeof part atIndex:0];
    [encoder setFragmentTexture:from atIndex:0];
    [encoder setFragmentBytes:&frame.linear length:sizeof frame.linear atIndex:0];
    [encoder drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3];
    [encoder endEncoding];
    [commands presentDrawable:drawable];
    [commands commit];
}

}  // namespace

void display_gameplay(const GameplayFrame& frame, const std::string& title) {
    Gameplay& g = gameplay();
    if (!frame.surface || !g.visible || g.busy.exchange(true)) return;
    CFRetain(frame.surface);
    const GameplayFrame f = frame;
    const std::string name = title;
    dispatch_async(g.queue, ^{
        @autoreleasepool {
            draw_gameplay(f, name);
        }
        CFRelease(f.surface);
        gameplay().busy = false;
    });
}

// --- the app's window --------------------------------------------------------------------

void desktop_fit(DisplayOptions& options) {
    on_main_thread([&] {
        if (!has_window_server()) return;
        // A point is a density-independent pixel.
        NSScreen* screen = NSScreen.mainScreen;
        if (!screen) return;
        const CGFloat pixels = screen.backingScaleFactor;
        const NSRect room = [NSWindow contentRectForFrameRect:screen.visibleFrame styleMask:NSWindowStyleMaskTitled];
        const double scale = std::min({static_cast<double>(pixels), room.size.width * pixels / options.width, room.size.height * pixels / options.height});
        options.width = std::max(64, static_cast<int>(options.width * scale));
        options.height = std::max(64, static_cast<int>(options.height * scale));
        options.density = std::clamp(static_cast<int>(std::lround(options.density * scale)), 72, 960);
    });
}

bool desktop_is_open() { return desktop().open; }
bool desktop_is_minimized() { return false; }  // not asked for yet: only the main thread may

bool desktop_open(const std::string& title, int size[2], std::string& error) {
    Desktop& d = desktop();
    on_main_thread([&] {
        if (!d.has_application) {
            error = "there is no window server; use --display headless";
            return;
        }
        const CGFloat pixels = NSScreen.mainScreen ? NSScreen.mainScreen.backingScaleFactor : 1;
        const NSSize points = NSMakeSize(size[0] / pixels, size[1] / pixels);
        d.window = make_window(string_of(title), points, NSWindowStyleMaskTitled | NSWindowStyleMaskClosable | NSWindowStyleMaskMiniaturizable | NSWindowStyleMaskResizable);
        d.view = [[AXRBContentView alloc] initWithFrame:NSMakeRect(0, 0, points.width, points.height)];
        d.view.takesPointer = YES;
        d.root = [CALayer layer];
        d.root.geometryFlipped = YES;  // from the top left, as the display's rectangles
        d.root.backgroundColor = CGColorGetConstantColor(kCGColorBlack);
        d.picture = [CALayer layer];
        d.picture.zPosition = kPictureZ;
        d.picture.magnificationFilter = kCAFilterNearest;
        d.overlay = [CALayer layer];
        d.overlay.zPosition = kOverlayZ;
        d.overlay.hidden = YES;
        [d.root addSublayer:d.picture];
        [d.root addSublayer:d.overlay];
        d.view.layer = d.root;  // before wantsLayer: the view hosts these layers
        d.view.wantsLayer = YES;
        d.window.contentView = d.view;
        [d.window makeFirstResponder:d.view];
        // Not the size asked for on a small screen: the app takes what there is.
        const NSSize got = [d.view convertSizeToBacking:d.view.bounds.size];
        if (got.width >= 1 && got.height >= 1) {
            size[0] = static_cast<int>(std::lround(got.width));
            size[1] = static_cast<int>(std::lround(got.height));
        }
        d.open = true;
    });
    return d.open;
}

void desktop_show(bool activate) {
    Desktop& d = desktop();
    if (!activate) g_capture = true;  // a script has the display, which may want pictures
    on_main_thread([&] {
        if (!activate) return [d.window orderFrontRegardless];
        [d.window makeKeyAndOrderFront:nil];
        [NSApp activateIgnoringOtherApps:YES];
    });
}

void desktop_resize(int width, int height) {
    Desktop& d = desktop();
    on_main_thread([&] {
        const CGFloat scale = scale_of(d.window);
        // The title bar stays where it is.
        NSRect frame = [d.window frameRectForContentRect:NSMakeRect(0, 0, width / scale, height / scale)];
        frame.origin.x = NSMinX(d.window.frame);
        frame.origin.y = NSMaxY(d.window.frame) - frame.size.height;
        [d.window setFrame:frame display:YES];
    });
}

void desktop_set_title(const std::string& title) {
    Desktop& d = desktop();
    on_main_thread([&] { d.window.title = string_of(title); });
}

void desktop_set_icon(const std::vector<uint32_t>& pixels, int width, int height) {
    Desktop& d = desktop();
    on_main_thread([&] {
        CGImageRef image = image_of(std::vector<uint32_t>(pixels), width, height);
        d.icon = [[NSImage alloc] initWithCGImage:image size:NSZeroSize];
        CGImageRelease(image);
        if (d.has_application) NSApp.applicationIconImage = d.icon;  // in the Dock
    });
}

void desktop_repaint(const Rect*) {
    Desktop& d = desktop();
    if (!d.open || d.repaint_pending.exchange(true)) return;
    dispatch_async(dispatch_get_main_queue(), ^{
        desktop().repaint_pending = false;
        paint();
    });
}

void desktop_update_overlay() {
    on_main_thread([] { update_overlay(); });
}

void desktop_close() {
    Desktop& d = desktop();
    on_main_thread([&] {
        [d.view releaseKeys];
        d.window.delegate = nil;
        [d.window orderOut:nil];
        [d.window close];
        d.window = nil;
        d.view = nil;
        // The layers of native surfaces go as well: display.cpp forgets them.
        for (CALayer* sub in [d.root.sublayers copy])
            if ([sub isKindOfClass:[AXRBSurfaceLayer class]]) {
                [sub removeFromSuperlayer];
                CFRelease((__bridge CFTypeRef)sub);  // desktop_layer_open's
            }
        d.root = d.picture = d.overlay = nil;
        d.open = false;
    });
}

// --- native layers ---------------------------------------------------------------------------

void* desktop_layer_open(const Rect& rect) {
    Desktop& d = desktop();
    void* result = nullptr;
    on_main_thread([&] {
        const Unanimated change;
        const CGFloat scale = scale_of(d.window);
        AXRBSurfaceLayer* layer = make_surface_layer(points(rect, scale), scale);
        layer.hidden = d.window != nil;
        layer.zPosition = kLayerZ;
        [d.root addSublayer:layer];  // without a window: on no screen
        result = const_cast<void*>(CFBridgingRetain(layer));
    });
    return result;
}

void desktop_layer_place(void* handle, const Rect& rect, bool visible, bool on_top) {
    Desktop& d = desktop();
    on_main_thread([&] {
        {
            const Unanimated change;
            AXRBSurfaceLayer* layer = (__bridge AXRBSurfaceLayer*)handle;
            const CGFloat scale = scale_of(d.window);
            layer.contentsScale = scale;
            layer.frame = points(rect, scale);
            layer.hidden = d.window && !visible;
            layer.zPosition = on_top ? kTopLayerZ : kLayerZ;
            [d.root addSublayer:layer];  // above the others of its kind
        }
        update_overlay();
    });
}

void desktop_layer_close(void* handle) {
    on_main_thread([&] {
        {
            const Unanimated change;
            AXRBSurfaceLayer* layer = CFBridgingRelease(handle);
            [layer removeFromSuperlayer];
        }
        update_overlay();
    });
}

bool desktop_capture(void* handle, std::vector<uint32_t>& pixels, int& width, int& height) {
    bool ok = false;
    on_main_thread([&] {
        ok = handle ? capture_layer((__bridge AXRBSurfaceLayer*)handle, pixels, width, height) : capture_window(pixels, width, height);
    });
    if (!ok && width > 0 && height > 0) pixels.assign(static_cast<size_t>(width) * static_cast<size_t>(height), 0xff000000u);
    return ok;
}

// --- text entry ------------------------------------------------------------------------------

void desktop_show_keyboard(const TextEntry& entry, bool again) {
    Desktop& d = desktop();
    on_main_thread([&] {
        if (!d.has_application) return;
        d.entry = entry;
        if (!d.keyboard) {
            d.keyboard = make_window(@"Type here", NSMakeSize(560, 130), NSWindowStyleMaskTitled | NSWindowStyleMaskClosable);
            d.keyboard.level = NSFloatingWindowLevel;
            d.keyboard_view = [[AXRBKeyboardView alloc] initWithFrame:NSMakeRect(0, 0, 560, 130)];
            d.keyboard.contentView = d.keyboard_view;
            [d.keyboard makeFirstResponder:d.keyboard_view];
        }
        if (!again) {
            [d.keyboard makeKeyAndOrderFront:nil];
            [NSApp activateIgnoringOtherApps:YES];
        }
        d.keyboard_view.needsDisplay = YES;
    });
}

void desktop_hide_keyboard() {
    Desktop& d = desktop();
    on_main_thread([&] { [d.keyboard orderOut:nil]; });
}

}  // namespace hle
}  // namespace axrb
