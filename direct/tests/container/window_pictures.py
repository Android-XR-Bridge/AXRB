"""What Windows shows of a program's window: its own pixels, those of the
windows in it and of their swapchains, as the desktop has put them together."""

import ctypes
from ctypes import wintypes

user32, gdi32 = ctypes.WinDLL("user32"), ctypes.WinDLL("gdi32")
for function in (user32.GetDC, gdi32.CreateCompatibleDC, gdi32.CreateDIBSection, gdi32.SelectObject):
    function.restype = ctypes.c_void_p
WindowFound = ctypes.WINFUNCTYPE(wintypes.BOOL, wintypes.HWND, wintypes.LPARAM)


class BitmapInfo(ctypes.Structure):
    _fields_ = [("size", wintypes.DWORD), ("width", wintypes.LONG), ("height", wintypes.LONG), ("planes", wintypes.WORD), ("bits", wintypes.WORD),
                ("rest", wintypes.DWORD * 7)]


def window_of(pid, name="AXRBContainerWindow"):
    found = []

    @WindowFound
    def each(window, _):
        owner, its_name = wintypes.DWORD(), ctypes.create_unicode_buffer(64)
        user32.GetWindowThreadProcessId(window, ctypes.byref(owner))
        user32.GetClassNameW(window, its_name, 64)
        if owner.value == pid and its_name.value == name and user32.IsWindowVisible(window):
            found.append(window)
        return True

    user32.EnumWindows(each, 0)
    return found[0] if found else None


def picture_of(window):
    """(width, height, rows of B, G, R, x bytes) of what is inside the window's frame."""
    user32.SetThreadDpiAwarenessContext(ctypes.c_void_p(-4))  # pixels are pixels
    size = wintypes.RECT()
    user32.GetClientRect(window, ctypes.byref(size))
    width, height = size.right, size.bottom
    if width <= 0 or height <= 0:
        return 0, 0, []
    dc, bits = ctypes.c_void_p(gdi32.CreateCompatibleDC(None)), ctypes.c_void_p()
    info = BitmapInfo(40, width, -height, 1, 32)
    bitmap = ctypes.c_void_p(gdi32.CreateDIBSection(None, ctypes.byref(info), 0, ctypes.byref(bits), None, 0))
    before = ctypes.c_void_p(gdi32.SelectObject(dc, bitmap))
    user32.PrintWindow(window, dc, 3)  # PW_CLIENTONLY | PW_RENDERFULLCONTENT
    gdi32.GdiFlush()
    data = ctypes.string_at(bits, width * height * 4)
    gdi32.SelectObject(dc, before)
    gdi32.DeleteObject(bitmap)
    gdi32.DeleteDC(dc)
    return width, height, [data[y * width * 4:(y + 1) * width * 4] for y in range(height)]


def pixels_that_differ(picture, image, limit=2):
    """How many pixels of a picture are not those of an image (read_png), and where the first one is."""
    width, height, rows = picture
    if (width, height) != image[:2]:
        return width * height, f"{width}x{height} instead of {image[0]}x{image[1]}"
    count, first = 0, None
    for y, row in enumerate(rows):
        wanted = [image[2](x, y) for x in range(width)]
        got = list(zip(row[2::4], row[1::4], row[0::4]))
        if got == wanted:
            continue
        for x in range(width):
            if max(abs(a - b) for a, b in zip(got[x], wanted[x])) > limit:
                count += 1
                first = first or f"{got[x]} instead of {wanted[x]} at {x},{y}"
    return count, first
