#pragma once
// Rigid transforms and motion for the RinCast runtime, on the quaternion
// helpers of the layer compositor (layer_shapes.h).

#include "../layer_shapes.h"
#include "../rincast_axrb_bridge.h"

#include <openxr/openxr.h>

#include <algorithm>
#include <cmath>

namespace axrb::hle::rincast {

using xrlayers::conjugate;
using xrlayers::multiply;
using xrlayers::rotate;

inline constexpr XrPosef kIdentity{{0, 0, 0, 1}, {0, 0, 0}};

inline XrVector3f add(const XrVector3f& a, const XrVector3f& b) { return {a.x + b.x, a.y + b.y, a.z + b.z}; }
inline XrVector3f subtract(const XrVector3f& a, const XrVector3f& b) { return {a.x - b.x, a.y - b.y, a.z - b.z}; }
inline XrVector3f scale(const XrVector3f& a, float s) { return {a.x * s, a.y * s, a.z * s}; }
inline XrVector3f cross(const XrVector3f& a, const XrVector3f& b) { return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x}; }
inline float dot(const XrQuaternionf& a, const XrQuaternionf& b) { return a.x * b.x + a.y * b.y + a.z * b.z + a.w * b.w; }

inline XrQuaternionf normalize(const XrQuaternionf& q) {
    const float length = std::sqrt(dot(q, q));
    if (!(length > 1e-6f)) return {0, 0, 0, 1};
    return {q.x / length, q.y / length, q.z / length, q.w / length};
}

// The pose of b's frame, given in a's, in the frame a is given in.
inline XrPosef compose(const XrPosef& a, const XrPosef& b) { return {multiply(a.orientation, b.orientation), add(a.position, rotate(a.orientation, b.position))}; }
inline XrPosef inverse(const XrPosef& p) {
    const XrQuaternionf c = conjugate(p.orientation);
    return {c, scale(rotate(c, p.position), -1)};
}

inline XrPosef from_rcax(const RcaxPose& p) {
    return {normalize({p.orientation[0], p.orientation[1], p.orientation[2], p.orientation[3]}), {p.position[0], p.position[1], p.position[2]}};
}
// Upright, ahead where the pose looks. Straight up or down, ahead is where the
// top of the head points, or the chin.
inline XrPosef level(const XrPosef& p) {
    XrVector3f ahead = rotate(p.orientation, {0, 0, -1});
    if (ahead.x * ahead.x + ahead.z * ahead.z < 0.05f) {
        const XrVector3f up = rotate(p.orientation, {0, 1, 0});
        ahead = ahead.y < 0 ? up : scale(up, -1);
    }
    const float half = std::atan2(-ahead.x, -ahead.z) / 2;
    return {{0, std::sin(half), 0, std::cos(half)}, p.position};
}
inline RcaxPose to_rcax(const XrPosef& p) {
    return {{p.orientation.x, p.orientation.y, p.orientation.z, p.orientation.w}, {p.position.x, p.position.y, p.position.z}};
}
inline XrFovf from_rcax(const RcaxFov& f) { return {f.left, f.right, f.up, f.down}; }
inline RcaxFov to_rcax(const XrFovf& f) { return {f.angleLeft, f.angleRight, f.angleUp, f.angleDown}; }

// The rotation of `angular` (rad/s, axes of the frame the pose is in) over `seconds`.
inline XrQuaternionf turned(const XrVector3f& angular, float seconds) {
    const float speed = std::sqrt(angular.x * angular.x + angular.y * angular.y + angular.z * angular.z);
    const float half = speed * seconds / 2;
    if (std::fabs(half) < 1e-7f) return {0, 0, 0, 1};
    const float s = std::sin(half) / speed;
    return {angular.x * s, angular.y * s, angular.z * s, std::cos(half)};
}

// Something that moves, as the runtime uses it: in stage space, with the
// velocities of its origin. `flags` are RCAX_POSE_*.
struct Motion {
    XrPosef pose = kIdentity;
    XrVector3f linear{}, angular{};
    uint32_t flags = 0;
};
inline Motion from_rcax(const RcaxMotion& m) {
    Motion out;
    out.pose = from_rcax(m.pose);
    out.flags = m.flags;
    if (m.flags & RCAX_POSE_LINEAR_VELOCITY_VALID) out.linear = {m.linear_velocity[0], m.linear_velocity[1], m.linear_velocity[2]};
    if (m.flags & RCAX_POSE_ANGULAR_VELOCITY_VALID) out.angular = {m.angular_velocity[0], m.angular_velocity[1], m.angular_velocity[2]};
    return out;
}

// Where it is `seconds` later if it goes on like this.
inline Motion moved(Motion m, float seconds) {
    m.pose.position = add(m.pose.position, scale(m.linear, seconds));
    m.pose.orientation = normalize(multiply(turned(m.angular, seconds), m.pose.orientation));
    return m;
}
// Between two samples, t from 0 to 1.
inline Motion between(const Motion& a, const Motion& b, float t) {
    Motion m = t < 0.5f ? a : b;
    m.flags = a.flags & b.flags;
    m.pose.position = add(scale(a.pose.position, 1 - t), scale(b.pose.position, t));
    const XrQuaternionf& p = a.pose.orientation;
    const XrQuaternionf& q = b.pose.orientation;
    const float s = dot(p, q) < 0 ? -t : t;
    m.pose.orientation = normalize({p.x * (1 - t) + q.x * s, p.y * (1 - t) + q.y * s, p.z * (1 - t) + q.z * s, p.w * (1 - t) + q.w * s});
    return m;
}

// The motion of a frame that is fixed to `m` at `offset`.
inline Motion attached(const Motion& m, const XrPosef& offset) {
    Motion out = m;
    const XrVector3f arm = rotate(m.pose.orientation, offset.position);
    out.pose = compose(m.pose, offset);
    out.linear = add(m.linear, cross(m.angular, arm));
    return out;
}
// The motion of `m` as `base`, which moves too, sees it.
inline Motion relative(const Motion& base, const Motion& m) {
    Motion out;
    const XrQuaternionf turn = conjugate(base.pose.orientation);
    const XrVector3f arm = subtract(m.pose.position, base.pose.position);
    out.pose = compose(inverse(base.pose), m.pose);
    out.linear = rotate(turn, subtract(subtract(m.linear, base.linear), cross(base.angular, arm)));
    out.angular = rotate(turn, subtract(m.angular, base.angular));
    out.flags = base.flags & m.flags;
    return out;
}

}  // namespace axrb::hle::rincast
