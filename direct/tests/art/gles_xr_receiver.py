"""Receives AXRB image frames (pixel transfer, port 38491), as the host bridge
does, and checks the eyes of gles_xr_selftest: rows bottom-up, left eye red
below green, right eye blue below white. Prints GLES_XR_RECEIVER_PASS after
--frames frames. --any only counts frames (any application)."""
import argparse
import socket
import struct
import sys
import zlib

HEADER = struct.Struct('<IHHIIIIIII4xQQQ')  # ImageFrameHeader, 64 bytes
MAGIC = 0x49585241


def recv_all(connection, size):
    data = bytearray()
    while len(data) < size:
        chunk = connection.recv(min(size - len(data), 1 << 20))
        if not chunk:
            raise EOFError
        data += chunk
    return bytes(data)


def pixel(payload, eye, width, height, x, y):
    offset = ((eye * height + y) * width + x) * 4
    return tuple(payload[offset:offset + 4])


def near(actual, expected):
    return all(abs(a - e) <= 8 for a, e in zip(actual, expected))


def save_png(path, payload, width, height):
    """Both eyes side by side, top row first (the payload is bottom-up)."""
    rows = []
    for y in range(height - 1, -1, -1):
        row = bytearray(1)
        for eye in (0, 1):
            start = (eye * height + y) * width * 4
            row += payload[start:start + width * 4]
        rows.append(bytes(row))

    def chunk(kind, data):
        return struct.pack('>I', len(data)) + kind + data + struct.pack('>I', zlib.crc32(kind + data) & 0xffffffff)

    png = bytes([0x89]) + b'PNG' + bytes([13, 10, 26, 10])
    png += chunk(b'IHDR', struct.pack('>IIBBBBB', width * 2, height, 8, 6, 0, 0, 0))
    png += chunk(b'IDAT', zlib.compress(b''.join(rows), 6)) + chunk(b'IEND', b'')
    with open(path, 'wb') as output:
        output.write(png)


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument('--frames', type=int, default=30)
    parser.add_argument('--timeout', type=float, default=120)
    parser.add_argument('--any', action='store_true', help='accept any content and only count frames')
    parser.add_argument('--png', help='save frame --png-frame as a PNG')
    parser.add_argument('--png-frame', type=int, default=0)
    args = parser.parse_args()
    server = socket.socket()
    server.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
    server.bind(('0.0.0.0', 38491))
    server.listen(1)
    server.settimeout(args.timeout)
    connection, _ = server.accept()
    connection.settimeout(args.timeout)
    good = 0
    expected = {0: ((255, 0, 0, 255), (0, 255, 0, 255)), 1: ((0, 0, 255, 255), (255, 255, 255, 255))}
    while good < args.frames:
        header = HEADER.unpack(recv_all(connection, HEADER.size))
        magic, version, kind, header_size, width, height, layers, fmt, bpp, reserved, sequence, _, payload_size = header
        if magic != MAGIC:
            sys.exit(f'bad magic {magic:x}')
        recv_all(connection, header_size - HEADER.size)
        payload = recv_all(connection, payload_size)
        if payload_size != width * height * 4 * 2:
            print(f'frame {sequence}: version {version} type {kind} {width}x{height} payload {payload_size} (not two RGBA eyes)')
            continue
        if args.png and good == args.png_frame:
            save_png(args.png, payload, width, height)
        if args.any:
            if good == 0:
                print(f'frame {sequence}: {width}x{height} v{version}', flush=True)
            good += 1
            continue
        ok = True
        report = []
        for eye in (0, 1):
            bottom = pixel(payload, eye, width, height, width // 2, height // 8)
            top = pixel(payload, eye, width, height, width // 2, height - 1 - height // 8)
            report.append(f'eye {eye} bottom {bottom} top {top}')
            ok = ok and near(bottom, expected[eye][0]) and near(top, expected[eye][1])
        if good == 0 or not ok:
            print(f'frame {sequence}: {width}x{height} v{version}: ' + '; '.join(report), flush=True)
        if not ok:
            sys.exit('GLES_XR_RECEIVER_FAIL')
        good += 1
    print(f'{good} frames received' if args.any else f'{good} frames correct')
    print('GLES_XR_RECEIVER_PASS')


if __name__ == '__main__':
    main()
