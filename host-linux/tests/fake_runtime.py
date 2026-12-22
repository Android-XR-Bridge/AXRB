#!/usr/bin/env python3
"""Fake AXRB guest runtime for testing axrb-host (standard library only).

Behaves like runtime/src/pose_client.cpp and frame_transport.cpp: reads the
pose stream on TCP 38490 and sends ImageFrameHeader pixel frames on 38491.

Scenarios (all run by default, in order):
  poses       receive pose frames; check magic/version/rate/render extent
  projection  stereo projection frames (v2) with a known colour pattern
  quad        one quad (v4), then a legacy two-quad packet (v4)
  color       a projection with layer colour scale/bias
  stack       ordered pixel layer parts: projection + quad (reserved = n<<16|i)
  equirect    an equirect layer (v10)
  empty       an empty frame (v12): host must acknowledge with the sequence
  gpu         a Windows GPU frame (v3): host must refuse with UINT64_MAX
  reconnect   drop both connections, reconnect, send more projection frames

With --host-log, the host's stderr log is checked afterwards for the debug
upload probes (run axrb-host with AXRB_DEBUG_VERIFY_UPLOAD=all), submissions
and errors. Exit status 0 means every check passed.
"""

import argparse
import math
import os
import re
import socket
import struct
import sys
import time

POSE_MAGIC = 0x42525841
IMAGE_MAGIC = 0x49585241
POSE_RECORD_SIZES = {1: 112, 2: 160, 3: 2360, 4: 2368, 5: 2408, 6: 2448, 7: 2640}
HEADER = struct.Struct("<IHHIIIIIII4xQQQ")  # ImageFrameHeader, 64 bytes
assert HEADER.size == 64
PROJECTION_SIZE = 160
QUAD_BIT = 0x80000000
EQUIRECT = 0x40000001
TYPE_RGBA8, TYPE_GPU = 2, 3

# Colours as RGBA bytes. The wire carries rows bottom-up (OpenGL order).
RED, BLUE, GREEN, YELLOW = b"\xff\x00\x00\xff", b"\x00\x00\xff\xff", b"\x00\xff\x00\xff", b"\xff\xff\x00\xff"
CYAN, MAGENTA, GREY = b"\x00\xff\xff\xff", b"\xff\x00\xff\xff", b"\x80\x80\x80\xff"
# Expected probe values (top row, bottom row) per scenario, keyed by version/slice.
EYE_COLORS = [(RED, BLUE), (GREEN, YELLOW)]  # (wire bottom half, wire top half) per eye


def hexcolor(rgba):
    return rgba.hex()


class Failure(Exception):
    pass


def check(condition, message):
    if not condition:
        raise Failure(message)
    print(f"  ok: {message}")


def pose_bytes(x, y, z, qx=0.0, qy=0.0, qz=0.0, qw=1.0):
    return struct.pack("<7f", x, y, z, qx, qy, qz, qw)


IDENTITY_COLOR = struct.pack("<8f", 1, 1, 1, 1, 0, 0, 0, 0)


def color_bytes(scale, bias=(0, 0, 0, 0)):
    return struct.pack("<8f", *scale, *bias)


def projection_metadata(fov=0.8, colors=(IDENTITY_COLOR, IDENTITY_COLOR), view_space=False):
    views = b""
    for eye, x in enumerate((-0.032, 0.032)):
        views += pose_bytes(x, 1.6, 0.0) + struct.pack("<4f", -fov, fov, fov, -fov)
    flags = (1 << 3) if view_space else 0
    data = struct.pack("<II", 2, flags) + views + colors[0] + colors[1]
    assert len(data) == PROJECTION_SIZE
    return data


def quad_metadata(quads, colors=(IDENTITY_COLOR, IDENTITY_COLOR)):
    body = b""
    for (x, y, z, w, h) in quads:
        body += pose_bytes(x, y, z) + struct.pack("<2f2I", w, h, 0, 2)  # visibility both, blend alpha
    body = body.ljust(88, b"\0")
    data = struct.pack("<II", QUAD_BIT | len(quads), 0) + body + colors[0] + colors[1]
    assert len(data) == PROJECTION_SIZE
    return data


def equirect_metadata():
    body = pose_bytes(0, 1.6, 0) + struct.pack("<4f2I", 10.0, math.pi, 0.6, -0.6, 0, 0)
    data = struct.pack("<II", EQUIRECT, 0) + body.ljust(88, b"\0") + IDENTITY_COLOR + IDENTITY_COLOR
    assert len(data) == PROJECTION_SIZE
    return data


def two_tone_image(width, height, bottom, top):
    """One slice: the lower half of the picture (first wire rows) `bottom`."""
    lower = height // 2
    return bottom * (width * lower) + top * (width * (height - lower))


def header(version, width, height, layers, sequence, payload, projected=True, type_=TYPE_RGBA8, reserved=0):
    size = 64 + (PROJECTION_SIZE if projected else 0)
    return HEADER.pack(IMAGE_MAGIC, version, type_, size, width, height, layers, 1, 4, reserved,
                       sequence, time.monotonic_ns(), payload)


class PoseReader:
    """Mirrors protocol::PoseStreamDecoder: newest complete record wins."""

    def __init__(self, host, port):
        self.sock = socket.create_connection((host, port), timeout=5)
        self.buffer = b""
        self.records = 0
        self.latest = None

    def pump(self, seconds):
        deadline = time.monotonic() + seconds
        while time.monotonic() < deadline:
            self.sock.settimeout(max(0.01, deadline - time.monotonic()))
            try:
                chunk = self.sock.recv(65536)
            except socket.timeout:
                break
            if not chunk:
                raise Failure("pose stream closed by the host")
            self.buffer += chunk
            while len(self.buffer) >= 8:
                magic, version, type_ = struct.unpack_from("<IHH", self.buffer)
                if magic != POSE_MAGIC or version not in POSE_RECORD_SIZES or type_ != 1:
                    raise Failure(f"invalid pose record magic={magic:#x} version={version} type={type_}")
                size = POSE_RECORD_SIZES[version]
                if len(self.buffer) < size:
                    break
                self.latest = self.decode(self.buffer[:size], version)
                self.buffer = self.buffer[size:]
                self.records += 1

    @staticmethod
    def decode(record, version):
        out = {"version": version}
        out["sequence"], out["monotonic_ns"] = struct.unpack_from("<QQ", record, 8)
        out["hmd"] = struct.unpack_from("<7f", record, 24)
        out["left"] = struct.unpack_from("<7f", record, 52)
        out["right"] = struct.unpack_from("<7f", record, 80)
        out["controllers"] = [struct.unpack_from("<II4f", record, 112 + 24 * i) for i in range(2)]
        if version >= 7:
            out["hand_tracking_supported"], out["display_period_ns"] = struct.unpack_from("<II", record, 2352)
            out["render_width"], out["render_height"] = struct.unpack_from("<II", record, 2360)
            out["local_origin_flags"], out["hmd_flags"], out["display_lead_ns"] = struct.unpack_from("<III", record, 2396)
            out["view_fov"] = [struct.unpack_from("<4f", record, 2408 + 16 * i) for i in range(2)]
            out["view_fov_valid"] = struct.unpack_from("<I", record, 2440)[0]
        return out

    def close(self):
        self.sock.close()


class ImageSender:
    def __init__(self, host, port):
        self.host, self.port = host, port
        self.sock = None
        self.connect()

    def connect(self):
        self.sock = socket.create_connection((self.host, self.port), timeout=5)
        self.sock.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)

    def send(self, *parts):
        self.sock.sendall(b"".join(parts))

    def ack(self):
        data = b""
        while len(data) < 8:
            chunk = self.sock.recv(8 - len(data))
            if not chunk:
                raise Failure("frame stream closed while waiting for an acknowledgment")
            data += chunk
        return struct.unpack("<Q", data)[0]

    def close(self):
        if self.sock:
            self.sock.close()
            self.sock = None


class Scenario:
    def __init__(self, args):
        self.args = args
        self.sequence = 1000
        self.poses = None
        self.images = None
        self.width = args.width
        self.height = args.height
        self.expect = []  # (description, version, slice, top, bottom)

    def next_sequence(self):
        self.sequence += 1
        return self.sequence

    def pace(self, count, send_one):
        interval = 1.0 / self.args.fps
        start = time.monotonic()
        for i in range(count):
            send_one(i)
            self.poses.pump(0)
            delay = start + (i + 1) * interval - time.monotonic()
            if delay > 0:
                self.poses.pump(delay)

    def run_poses(self):
        print("[poses]")
        self.poses = PoseReader(self.args.host, self.args.pose_port)
        start = time.monotonic()
        self.poses.pump(2.0)
        elapsed = time.monotonic() - start
        latest = self.poses.latest
        check(latest is not None, f"received {self.poses.records} pose records in {elapsed:.1f}s")
        rate = self.poses.records / elapsed
        check(rate >= self.args.min_pose_rate, f"pose rate {rate:.1f}/s >= {self.args.min_pose_rate}")
        check(latest["version"] == 7, "pose records are version 7 (2640 bytes)")
        check(latest["render_width"] > 0 and latest["render_height"] > 0,
              f"render extent {latest['render_width']}x{latest['render_height']}")
        print(f"  info: hmd={tuple(round(v, 3) for v in latest['hmd'])} hmd_flags={latest['hmd_flags']:#x} "
              f"view_fov_valid={latest['view_fov_valid']} display_period_ns={latest['display_period_ns']} "
              f"display_lead_ns={latest['display_lead_ns']} controllers_active="
              f"{[c[0] for c in latest['controllers']]}")
        if self.width == 0:
            self.width, self.height = latest["render_width"], latest["render_height"]
        self.render_extent = (latest["render_width"], latest["render_height"])

    def projection_frame(self, colors=(IDENTITY_COLOR, IDENTITY_COLOR), reserved=0, width=None, height=None):
        width, height = width or self.width, height or self.height
        eyes = b"".join(two_tone_image(width, height, *EYE_COLORS[e]) for e in range(2))
        meta = projection_metadata(colors=colors)
        return header(2, width, height, 2, self.next_sequence(), len(eyes), reserved=reserved), meta, eyes

    def run_projection(self):
        print("[projection]")
        self.images = ImageSender(self.args.host, self.args.image_port)
        cache = {}

        def send(i):
            if "eyes" not in cache:
                cache["eyes"] = b"".join(two_tone_image(self.width, self.height, *EYE_COLORS[e]) for e in range(2))
                cache["meta"] = projection_metadata()
            self.images.send(header(2, self.width, self.height, 2, self.next_sequence(), len(cache["eyes"])),
                             cache["meta"], cache["eyes"])
        self.pace(self.args.frames, send)
        check(True, f"sent {self.args.frames} projection frames {self.width}x{self.height} at {self.args.fps} fps")
        for eye, (bottom, top) in enumerate(EYE_COLORS):
            self.expect.append(("projection eye %d" % eye, 2, eye, top, bottom, False))

    def run_quad(self):
        print("[quad]")
        w, h = 512, 256
        single = two_tone_image(w, h, CYAN, MAGENTA)
        meta = quad_metadata([(0.0, 1.5, -1.5, 1.0, 0.5)])
        for _ in range(10):
            self.images.send(header(4, w, h, 2, self.next_sequence(), len(single) * 2), meta, single, single)
            self.poses.pump(1.0 / self.args.fps)
        self.expect.append(("quad", 4, 0, MAGENTA, CYAN, False))
        pair = two_tone_image(w, h, CYAN, MAGENTA) + two_tone_image(w, h, GREY, RED)
        meta = quad_metadata([(-0.6, 1.5, -1.5, 0.5, 0.25), (0.6, 1.5, -1.5, 0.5, 0.25)])
        for _ in range(10):
            self.images.send(header(4, w, h, 2, self.next_sequence(), len(pair)), meta, pair)
            self.poses.pump(1.0 / self.args.fps)
        self.expect.append(("quad pair second", 4, 1, RED, GREY, False))
        check(True, "sent single-quad and two-quad v4 frames")

    def run_color(self):
        print("[color]")
        half = color_bytes((0.5, 0.5, 0.5, 1.0))
        for _ in range(10):
            self.images.send(*self.projection_frame(colors=(half, half)))
            self.poses.pump(1.0 / self.args.fps)
        # With XR_KHR_composition_layer_color_scale_bias the runtime applies the
        # colour (pixels unchanged); otherwise the host halves RGB on the CPU.
        self.expect.append(("color projection eye 0", 2, 0, BLUE, RED, True))
        check(True, "sent projection frames with color scale 0.5")

    def run_stack(self):
        print("[stack]")
        w, h = 256, 256
        quad = two_tone_image(w, h, GREEN, BLUE)
        for _ in range(10):
            hdr, meta, eyes = self.projection_frame(reserved=(2 << 16) | 0)
            self.images.send(hdr, meta, eyes)
            self.images.send(header(4, w, h, 2, self.next_sequence(), len(quad) * 2, reserved=(2 << 16) | 1),
                             quad_metadata([(0.0, 1.2, -1.0, 0.4, 0.4)]), quad, quad)
            self.poses.pump(1.0 / self.args.fps)
        # A broken stack (part 1 without part 0) must be dropped, not crash.
        self.images.send(header(4, w, h, 2, self.next_sequence(), len(quad) * 2, reserved=(2 << 16) | 1),
                         quad_metadata([(0.0, 1.2, -1.0, 0.4, 0.4)]), quad, quad)
        self.expect.append(("stack quad part", 4, 0, BLUE, GREEN, False))
        check(True, "sent 10 two-part layer stacks and one orphan part")

    def run_equirect(self):
        print("[equirect]")
        w, h = 512, 256
        image = two_tone_image(w, h, YELLOW, GREEN)
        for _ in range(5):
            self.images.send(header(10, w, h, 2, self.next_sequence(), len(image) * 2), equirect_metadata(), image, image)
            self.poses.pump(1.0 / self.args.fps)
        self.expect.append(("equirect", 10, 0, GREEN, YELLOW, False))
        check(True, "sent equirect v10 frames")

    def run_empty(self):
        print("[empty]")
        sequence = self.next_sequence()
        self.images.send(HEADER.pack(IMAGE_MAGIC, 12, TYPE_GPU, 64, 0, 0, 0, 1, 4, 0, sequence, time.monotonic_ns(), 0))
        ack = self.images.ack()
        check(ack == sequence, f"empty frame acknowledged with its sequence ({ack})")

    def run_gpu(self):
        print("[gpu]")
        sequence = self.next_sequence()
        gpu = struct.pack("<Q2I", 12345, 43, 43)
        self.images.send(header(3, self.width, self.height, 2, sequence, len(gpu), type_=TYPE_GPU), projection_metadata(), gpu)
        ack = self.images.ack()
        check(ack == 0xFFFFFFFFFFFFFFFF, "GPU frame refused with UINT64_MAX")
        # The guest closes and reconnects after a refusal; so do we.
        self.images.close()
        time.sleep(0.2)
        self.images.connect()
        self.images.send(*self.projection_frame())
        check(True, "pixel frame accepted on a new connection after the refusal")

    def run_reconnect(self):
        print("[reconnect]")
        self.images.close()
        self.poses.close()
        time.sleep(1.0)
        self.poses = PoseReader(self.args.host, self.args.pose_port)
        self.poses.pump(1.0)
        check(self.poses.records >= self.args.min_pose_rate * 0.5, f"pose stream resumed after reconnect ({self.poses.records} records in 1s)")
        self.images = ImageSender(self.args.host, self.args.image_port)
        cache = {}

        def send(i):
            if "frame" not in cache:
                cache["frame"] = self.projection_frame()
            hdr = header(2, self.width, self.height, 2, self.next_sequence(), len(cache["frame"][2]))
            self.images.send(hdr, cache["frame"][1], cache["frame"][2])
        self.pace(self.args.frames // 2, send)
        check(True, f"sent {self.args.frames // 2} projection frames after reconnecting")
        # A second frame connection replaces the first (game restart).
        stale = self.images
        self.images = ImageSender(self.args.host, self.args.image_port)
        self.images.send(*self.projection_frame())
        time.sleep(0.3)
        stale.close()
        self.poses.pump(0.5)

    def finish(self):
        if self.images:
            self.images.close()
        if self.poses:
            self.poses.close()


def check_host_log(path, scenario, require_submit):
    print("[host log]")
    deadline = time.monotonic() + 5
    text = ""
    while time.monotonic() < deadline:
        with open(path, "r", errors="replace") as log:
            text = log.read()
        if "AXRB Submitted" in text or not require_submit:
            break
        time.sleep(0.25)
    errors = [line for line in text.splitlines()
              if re.search(r"xrEndFrame failed|invalid image header|invalid projection metadata|Segmentation|Assertion", line)]
    check(not errors, "no frame submission or protocol errors" + ("" if not errors else ": " + errors[0]))
    if require_submit:
        submitted = re.findall(r"AXRB Submitted: unique=(\d+) repeats=(\d+) total=(\d+)", text)
        check(bool(submitted), "host submitted frames to the OpenXR runtime" +
              (f" (last report unique={submitted[-1][0]} total={submitted[-1][2]})" if submitted else ""))
    probes = re.findall(r"AXRB Debug upload: layer=(\d+) slice=(\d+) seq=(\d+) version=(\d+) (\d+)x(\d+) "
                        r"top=([0-9a-f]{8}) bottom=([0-9a-f]{8}) runtime_color=(\d)", text)
    if not probes:
        print("  note: no upload probes in the log (run the host with AXRB_DEBUG_VERIFY_UPLOAD=all to verify pixels)")
        return
    for description, version, slice_, top, bottom, colored in scenario.expect:
        matches = [p for p in probes if int(p[3]) == version and int(p[1]) == slice_]
        if colored:
            # Colour frames are recognised by a halved or unchanged probe.
            halved = (bytes(min(255, int(c * 0.5 + 0.5)) if i < 3 else c for i, c in enumerate(top)),
                      bytes(min(255, int(c * 0.5 + 0.5)) if i < 3 else c for i, c in enumerate(bottom)))
            hits = [p for p in matches if (p[8] == "1" and p[6] == hexcolor(top) and p[7] == hexcolor(bottom)) or
                    (p[8] == "0" and p[6] == hexcolor(halved[0]) and p[7] == hexcolor(halved[1]))]
            check(bool(hits), f"{description}: colour applied ({'runtime' if hits and hits[0][8] == '1' else 'CPU'}), "
                              f"rows flipped (top={hits[0][6] if hits else '?'})")
            continue
        hits = [p for p in matches if p[6] == hexcolor(top) and p[7] == hexcolor(bottom)]
        seen = sorted({(p[6], p[7]) for p in matches})
        check(bool(hits), f"{description}: swapchain top row {hexcolor(top)}, bottom row {hexcolor(bottom)}"
                          + ("" if hits else f" (saw {seen})"))


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--host", default="127.0.0.1")
    parser.add_argument("--pose-port", type=int, default=38490)
    parser.add_argument("--image-port", type=int, default=38491)
    parser.add_argument("--width", type=int, default=0, help="eye width (default: host render extent)")
    parser.add_argument("--height", type=int, default=0)
    parser.add_argument("--frames", type=int, default=360, help="projection frames in the main scenario")
    parser.add_argument("--fps", type=float, default=72.0)
    parser.add_argument("--min-pose-rate", type=float, default=30.0)
    parser.add_argument("--host-log", help="axrb-host stderr log to verify afterwards")
    parser.add_argument("--no-xr", action="store_true", help="the host runs with --no-xr (no submissions)")
    parser.add_argument("--scenarios", default="poses,projection,quad,color,stack,equirect,empty,gpu,reconnect")
    args = parser.parse_args()

    scenario = Scenario(args)
    names = args.scenarios.split(",")
    try:
        for name in names:
            getattr(scenario, "run_" + name)()
        scenario.finish()
        time.sleep(0.5)
        if args.host_log:
            check_host_log(args.host_log, scenario, require_submit=not args.no_xr)
    except (Failure, OSError) as error:
        print(f"FAIL: {error}")
        return 1
    finally:
        scenario.finish()
    print("PASS")
    return 0


if __name__ == "__main__":
    sys.exit(main())
