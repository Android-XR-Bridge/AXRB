#pragma once
// What VrApi's layers mean in OpenXR's terms, kept free of process state so
// that tests/vrapi_layers.cpp can check it.
//
// VrApi describes a layer by a matrix from a point on the screen, the vector
// (tan x, tan y, -1) of the eye, to the texture; OpenXR by where a shape is.
// Texture coordinates count from an image's first row in memory. Whether that
// row is the upper or the lower edge of what is seen follows from the matrix.

#include "layer_shapes.h"
#include "vrapi_types.h"

#include <array>

namespace axrb::hle::vrapi {

using xrlayers::conjugate;
using xrlayers::kPi;
using xrlayers::multiply;
using xrlayers::rotate;

// --- poses and matrices --------------------------------------------------------------

inline XrPosef compose(const XrPosef& a, const XrPosef& b) {
    const XrVector3f p = rotate(a.orientation, b.position);
    return {multiply(a.orientation, b.orientation), {a.position.x + p.x, a.position.y + p.y, a.position.z + p.z}};
}
inline XrPosef inverse(const XrPosef& p) {
    const XrQuaternionf q = conjugate(p.orientation);
    const XrVector3f v = rotate(q, p.position);
    return {q, {-v.x, -v.y, -v.z}};
}
inline XrPosef to_xr(const Pose& p) {
    const Quat& q = p.orientation;
    const float n = std::sqrt(q.x * q.x + q.y * q.y + q.z * q.z + q.w * q.w);
    if (!(n > 1e-6f)) return {{0, 0, 0, 1}, {p.position.x, p.position.y, p.position.z}};
    return {{q.x / n, q.y / n, q.z / n, q.w / n}, {p.position.x, p.position.y, p.position.z}};
}
inline Pose from_xr(const XrPosef& p) {
    return {{p.orientation.x, p.orientation.y, p.orientation.z, p.orientation.w}, {p.position.x, p.position.y, p.position.z}};
}
// The part of a rotation around the vertical axis.
inline XrQuaternionf yaw_of(const XrQuaternionf& q) {
    const XrVector3f ahead = rotate(q, {0, 0, -1});
    const float half = std::atan2(-ahead.x, -ahead.z) / 2;
    return {0, std::sin(half), 0, std::cos(half)};
}
inline Matrix4 matrix_of(const XrPosef& p) {
    const XrVector3f x = rotate(p.orientation, {1, 0, 0}), y = rotate(p.orientation, {0, 1, 0}), z = rotate(p.orientation, {0, 0, 1});
    return {{{x.x, y.x, z.x, p.position.x}, {x.y, y.y, z.y, p.position.y}, {x.z, y.z, z.z, p.position.z}, {0, 0, 0, 1}}};
}
// From -1 to 1 in depth, the far plane at infinity.
inline Matrix4 projection_of(const XrFovf& f, float near_z = 0.1f) {
    const float l = std::tan(f.angleLeft), r = std::tan(f.angleRight), d = std::tan(f.angleDown), u = std::tan(f.angleUp);
    return {{{2 / (r - l), 0, (r + l) / (r - l), 0}, {0, 2 / (u - d), (u + d) / (u - d), 0}, {0, 0, -1, -2 * near_z}, {0, 0, -1, 0}}};
}
inline XrQuaternionf quaternion_of(const XrVector3f& x, const XrVector3f& y, const XrVector3f& z) {  // columns
    const float trace = x.x + y.y + z.z;
    XrQuaternionf q;
    if (trace > 0) {
        const float s = std::sqrt(trace + 1) * 2;
        q = {(y.z - z.y) / s, (z.x - x.z) / s, (x.y - y.x) / s, s / 4};
    } else if (x.x > y.y && x.x > z.z) {
        const float s = std::sqrt(1 + x.x - y.y - z.z) * 2;
        q = {s / 4, (y.x + x.y) / s, (z.x + x.z) / s, (y.z - z.y) / s};
    } else if (y.y > z.z) {
        const float s = std::sqrt(1 + y.y - x.x - z.z) * 2;
        q = {(y.x + x.y) / s, s / 4, (z.y + y.z) / s, (z.x - x.z) / s};
    } else {
        const float s = std::sqrt(1 + z.z - x.x - y.y) * 2;
        q = {(z.x + x.z) / s, (z.y + y.z) / s, s / 4, (x.y - y.x) / s};
    }
    return q;
}

namespace detail {
inline XrVector3f cross(const XrVector3f& a, const XrVector3f& b) { return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x}; }
inline float dot(const XrVector3f& a, const XrVector3f& b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
inline float length(const XrVector3f& a) { return std::sqrt(dot(a, a)); }
inline XrVector3f times(const XrVector3f& a, float s) { return {a.x * s, a.y * s, a.z * s}; }
inline XrVector3f plus(const XrVector3f& a, const XrVector3f& b) { return {a.x + b.x, a.y + b.y, a.z + b.z}; }
// The columns of the inverse of the upper left 3x3 part; false: there is none.
inline bool invert3(const Matrix4& m, XrVector3f (&columns)[3]) {
    const XrVector3f r0{m.m[0][0], m.m[0][1], m.m[0][2]}, r1{m.m[1][0], m.m[1][1], m.m[1][2]}, r2{m.m[2][0], m.m[2][1], m.m[2][2]};
    const XrVector3f a = cross(r1, r2), b = cross(r2, r0), c = cross(r0, r1);
    const float det = dot(r0, a);
    if (!(std::fabs(det) > 1e-12f) || !std::isfinite(det)) return false;
    columns[0] = times(a, 1 / det), columns[1] = times(b, 1 / det), columns[2] = times(c, 1 / det);
    return true;
}
}  // namespace detail

// The part of the texture a layer shows; nothing given: all of it.
inline Rect usable(const Rect& r) {
    if (!(r.width > 0) || !(r.height > 0)) return {0, 0, 1, 1};
    const float x = std::clamp(r.x, 0.0f, 1.0f), y = std::clamp(r.y, 0.0f, 1.0f);
    const Rect out{x, y, std::min(r.width, 1 - x), std::min(r.height, 1 - y)};
    return out.width > 0 && out.height > 0 ? out : Rect{0, 0, 1, 1};
}
// In pixels, at least one. `turned`: the image was turned upside down.
inline XrRect2Di pixels(const Rect& rect, uint32_t width, uint32_t height, bool turned) {
    const Rect r{rect.x, turned ? 1 - rect.y - rect.height : rect.y, rect.width, rect.height};
    const auto whole = [](float at, uint32_t size) { return static_cast<int32_t>(std::lround(std::clamp(at, 0.0f, 1.0f) * static_cast<float>(size))); };
    XrRect2Di out;
    out.offset = {std::min(whole(r.x, width), static_cast<int32_t>(width) - 1), std::min(whole(r.y, height), static_cast<int32_t>(height) - 1)};
    out.extent = {std::max(whole(r.x + r.width, width) - out.offset.x, 1), std::max(whole(r.y + r.height, height) - out.offset.y, 1)};
    return out;
}

// --- shapes -------------------------------------------------------------------------------

// A texture that covers the eye's view, as projection matrices give it
// (ovrMatrix4f_TanAngleMatrixFromProjection).
struct Projected {
    XrFovf fov;
    bool first_row_up;  // the image's first row is the upper edge
};
inline std::optional<Projected> as_projection(const Matrix4& t, const Rect& rect) {
    const float q = -t.m[2][2], sx = t.m[0][0], sy = t.m[1][1];
    const float slack = 1e-4f * std::fabs(q);
    if (!(q > 1e-9f) || std::fabs(t.m[2][0]) > slack || std::fabs(t.m[2][1]) > slack || std::fabs(t.m[0][1]) > slack || std::fabs(t.m[1][0]) > slack ||
        !(sx > 1e-6f) || !(std::fabs(sy) > 1e-6f))
        return std::nullopt;
    const Rect r = usable(rect);
    const auto x = [&](float s) { return std::atan((s * q + t.m[0][2]) / sx); };
    const auto y = [&](float v) { return std::atan((v * q + t.m[1][2]) / sy); };
    const float a = y(r.y), b = y(r.y + r.height);
    return Projected{{x(r.x), x(r.x + r.width), std::max(a, b), std::min(a, b)}, a > b};
}

// A flat piece in front of the eye, as ovrMatrix4f_TanAngleMatrixFromUnitSquare
// gives it. How far away it is the matrix does not tell; what one eye sees is
// the same at any distance.
struct Quad {
    XrPosef pose;  // in the eye's space
    XrExtent2Df size;
    bool first_row_up;
};
inline std::optional<Quad> as_quad(const Matrix4& t, const Rect& rect, float distance = 2) {
    using namespace detail;
    XrVector3f g[3];
    if (!invert3(t, g)) return std::nullopt;
    const Rect r = usable(rect);
    const auto at = [&](float s, float v) { return plus(plus(times(g[0], s), times(g[1], v)), g[2]); };
    const XrVector3f centre = at(r.x + r.width / 2, r.y + r.height / 2);
    const float away = length(centre);
    if (!(away > 1e-9f)) return std::nullopt;
    const float k = distance / away;
    const XrVector3f across = times(g[0], r.width * k), along = times(g[1], r.height * k);
    const float width = length(across), height = length(along);
    if (!(width > 1e-6f) || !(height > 1e-6f)) return std::nullopt;
    const XrVector3f x = times(across, 1 / width);
    XrVector3f y = plus(along, times(x, -dot(along, x)));
    y = times(y, 1 / length(y));
    XrVector3f z = cross(x, y);
    // Seen from its front the image's rows run down or up; the shape faces the eye.
    const bool down = dot(z, centre) > 0;
    if (down) y = times(y, -1), z = times(z, -1);
    return Quad{{quaternion_of(x, y, z), times(centre, k)}, {width, height}, down};
}

// The part of a mapping (0 to 1 around and from the upper edge down) that
// shows the rectangle, after `m` (scale and offset, ovrLayerEquirect2::TextureMatrix).
struct Window {
    float u0, u1, v0, v1;
    Rect rect;  // what of the texture is left of it
    bool first_row_up;
};
inline std::optional<Window> window_of(const Matrix4& m, const Rect& rect) {
    const float sx = m.m[0][0], sy = m.m[1][1], tx = m.m[0][2], ty = m.m[1][2];
    if (!(sx > 1e-6f) || !(std::fabs(sy) > 1e-6f)) return std::nullopt;
    const Rect r = usable(rect);
    Window w;
    w.u0 = std::clamp((r.x - tx) / sx, 0.0f, 1.0f), w.u1 = std::clamp((r.x + r.width - tx) / sx, 0.0f, 1.0f);
    const float a = std::clamp((r.y - ty) / sy, 0.0f, 1.0f), b = std::clamp((r.y + r.height - ty) / sy, 0.0f, 1.0f);
    w.v0 = std::min(a, b), w.v1 = std::max(a, b);
    if (!(w.u1 - w.u0 > 1e-4f) || !(w.v1 - w.v0 > 1e-4f)) return std::nullopt;
    const float top = w.v0 * sy + ty, bottom = w.v1 * sy + ty;
    w.rect = usable({w.u0 * sx + tx, std::min(top, bottom), (w.u1 - w.u0) * sx, std::fabs(bottom - top)});
    w.first_row_up = sy > 0;
    return w;
}

inline XrQuaternionf turned_right(float angle) { return {0, std::sin(-angle / 2), 0, std::cos(-angle / 2)}; }

// Directions to texture directions, as for cube maps: the layer's rotation in the eye's space.
inline XrQuaternionf rotation_of_directions(const Matrix4& t) {
    using namespace detail;
    XrVector3f x{t.m[0][0], t.m[0][1], t.m[0][2]}, y{t.m[1][0], t.m[1][1], t.m[1][2]};
    if (!(length(x) > 1e-6f) || !(length(y) > 1e-6f)) return {0, 0, 0, 1};
    x = times(x, 1 / length(x));
    y = plus(y, times(x, -dot(x, y)));
    if (!(length(y) > 1e-6f)) return {0, 0, 0, 1};
    y = times(y, 1 / length(y));
    return quaternion_of(x, y, cross(x, y));
}

// All around: u 0.5 is ahead, v 0 straight up.
struct Sphere {
    XrQuaternionf rotation;  // in the eye's space
    float horizontal, upper, lower;
};
inline Sphere as_sphere(const Matrix4& t, const Window& w) {
    return {multiply(rotation_of_directions(t), turned_right(((w.u0 + w.u1) / 2 - 0.5f) * 2 * kPi)), (w.u1 - w.u0) * 2 * kPi, (0.5f - w.v0) * kPi, (0.5f - w.v1) * kPi};
}

// The inside of a cylinder: u covers 180 degrees around, v 60 degrees seen from its axis.
struct Cylinder {
    XrPosef pose;  // in the eye's space
    float radius, angle, aspect;
};
inline std::optional<Cylinder> as_cylinder(const Matrix4& t, const Window& w) {
    using namespace detail;
    // Points of the eye's space from ones of the cylinder's, whose radius is 1.
    XrVector3f c[3];
    if (!invert3(t, c)) return std::nullopt;
    const float radius = length(c[0]), tall = length(c[1]);
    if (!(radius > 1e-6f) || !(tall > 1e-6f)) return std::nullopt;
    const XrVector3f x = times(c[0], 1 / radius);
    XrVector3f y = plus(c[1], times(x, -dot(x, c[1])));
    if (!(length(y) > 1e-6f)) return std::nullopt;
    y = times(y, 1 / length(y));
    const XrVector3f offset{t.m[0][3], t.m[1][3], t.m[2][3]};
    const XrVector3f origin = times(plus(plus(times(c[0], offset.x), times(c[1], offset.y)), times(c[2], offset.z)), -1);
    const float whole = 2 * std::tan(kPi / 6) * tall;
    Cylinder out;
    out.radius = radius;
    out.angle = (w.u1 - w.u0) * kPi;
    out.aspect = radius * out.angle / ((w.v1 - w.v0) * whole);
    out.pose.orientation = multiply(quaternion_of(x, y, cross(x, y)), turned_right(((w.u0 + w.u1) / 2 - 0.5f) * kPi));
    out.pose.position = plus(origin, times(y, (0.5f - (w.v0 + w.v1) / 2) * whole));
    return out;
}

}  // namespace axrb::hle::vrapi
