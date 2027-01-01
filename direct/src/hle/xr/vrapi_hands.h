#pragma once
// VrApi's hands from the joints of XR_EXT_hand_tracking, kept free of process
// state for tests/vrapi_layers.cpp. The skeleton and mesh are this runtime's
// own, of common proportions, with OpenXR's joint axes: -Z to the fingertip,
// +Y out of the back of the hand. What an app gets fits together (mesh,
// skeleton, poses); a model rigged to Meta's own skeleton does not fit it.

#include "vrapi_layers.h"

#include <cstring>
#include <vector>

namespace axrb::hle::vrapi {

struct RestBone {
    int8_t parent;
    int8_t joint;    // XrHandJointEXT
    float x, y, z;   // from the parent, of a right hand
    float yaw;       // against the parent
    float radius;
};
inline constexpr RestBone kRestBones[kBones] = {
    {-1, XR_HAND_JOINT_WRIST_EXT, 0, 0, 0, 0, 0.022f},
    {0, XR_HAND_JOINT_WRIST_EXT, 0, 0, 0, 0, 0.026f},
    {0, XR_HAND_JOINT_THUMB_METACARPAL_EXT, -0.018f, -0.010f, -0.022f, 0.75f, 0.012f},
    {2, XR_HAND_JOINT_THUMB_METACARPAL_EXT, 0, 0, -0.012f, 0, 0.012f},
    {3, XR_HAND_JOINT_THUMB_PROXIMAL_EXT, 0, 0, -0.036f, -0.20f, 0.011f},
    {4, XR_HAND_JOINT_THUMB_DISTAL_EXT, 0, 0, -0.032f, -0.10f, 0.010f},
    {0, XR_HAND_JOINT_INDEX_PROXIMAL_EXT, -0.024f, 0, -0.092f, 0.06f, 0.010f},
    {6, XR_HAND_JOINT_INDEX_INTERMEDIATE_EXT, 0, 0, -0.038f, 0, 0.009f},
    {7, XR_HAND_JOINT_INDEX_DISTAL_EXT, 0, 0, -0.024f, 0, 0.008f},
    {0, XR_HAND_JOINT_MIDDLE_PROXIMAL_EXT, -0.002f, 0.002f, -0.093f, 0, 0.010f},
    {9, XR_HAND_JOINT_MIDDLE_INTERMEDIATE_EXT, 0, 0, -0.043f, 0, 0.009f},
    {10, XR_HAND_JOINT_MIDDLE_DISTAL_EXT, 0, 0, -0.027f, 0, 0.008f},
    {0, XR_HAND_JOINT_RING_PROXIMAL_EXT, 0.018f, 0, -0.086f, -0.05f, 0.009f},
    {12, XR_HAND_JOINT_RING_INTERMEDIATE_EXT, 0, 0, -0.039f, 0, 0.008f},
    {13, XR_HAND_JOINT_RING_DISTAL_EXT, 0, 0, -0.026f, 0, 0.0075f},
    {0, XR_HAND_JOINT_LITTLE_METACARPAL_EXT, 0.018f, -0.004f, -0.034f, -0.15f, 0.010f},
    {15, XR_HAND_JOINT_LITTLE_PROXIMAL_EXT, 0.008f, 0, -0.044f, 0, 0.008f},
    {16, XR_HAND_JOINT_LITTLE_INTERMEDIATE_EXT, 0, 0, -0.031f, 0, 0.007f},
    {17, XR_HAND_JOINT_LITTLE_DISTAL_EXT, 0, 0, -0.020f, 0, 0.0065f},
    {5, XR_HAND_JOINT_THUMB_TIP_EXT, 0, 0, -0.026f, 0, 0},
    {8, XR_HAND_JOINT_INDEX_TIP_EXT, 0, 0, -0.022f, 0, 0},
    {11, XR_HAND_JOINT_MIDDLE_TIP_EXT, 0, 0, -0.023f, 0, 0},
    {14, XR_HAND_JOINT_RING_TIP_EXT, 0, 0, -0.022f, 0, 0},
    {18, XR_HAND_JOINT_LITTLE_TIP_EXT, 0, 0, -0.020f, 0, 0},
};

inline XrPosef rest_pose(bool left, int bone) {
    const RestBone& b = kRestBones[bone];
    const float side = left ? -1.0f : 1.0f, half = b.yaw * side / 2;
    return {{0, std::sin(half), 0, std::cos(half)}, {b.x * side, b.y, b.z}};
}
// The bone a capsule of the skeleton ends at.
inline constexpr int8_t kCapsuleEnds[][2] = {{0, 6}, {0, 9}, {0, 12}, {15, 16}, {3, 4}, {4, 5}, {5, 19}, {6, 7}, {7, 8}, {8, 20}, {9, 10},
                                             {10, 11}, {11, 21}, {12, 13}, {13, 14}, {14, 22}, {16, 17}, {17, 18}, {18, 23}};
static_assert(sizeof kCapsuleEnds / sizeof kCapsuleEnds[0] == kMaxCapsules);

inline XrPosef bone_in_wrist(bool left, int bone) {
    XrPosef p = rest_pose(left, bone);
    for (int at = kRestBones[bone].parent; at >= 0; at = kRestBones[at].parent) p = compose(rest_pose(left, at), p);
    return p;
}

inline void fill_skeleton(bool left, HandSkeleton* out) {
    std::memset(out, 0, sizeof *out);
    out->version = kHandVersion1;
    out->bone_count = kBones;
    out->capsule_count = kMaxCapsules;
    for (int i = 0; i < kBones; ++i) {
        out->bones[i] = from_xr(rest_pose(left, i));
        out->parents[i] = kRestBones[i].parent;
    }
    for (uint32_t i = 0; i < kMaxCapsules; ++i) {
        const int from = kCapsuleEnds[i][0], to = kCapsuleEnds[i][1];
        const XrVector3f end = compose(inverse(bone_in_wrist(left, from)), bone_in_wrist(left, to)).position;
        out->capsules[i] = {static_cast<int16_t>(from), {{0, 0, 0}, {end.x, end.y, end.z}}, kRestBones[from].radius};
    }
}

// A tube with round ends around each capsule, bound to its bone.
inline void fill_mesh(bool left, HandMesh* out) {
    constexpr int kAround = 10, kRings = 6;  // three of them at either end
    static_assert(kMaxCapsules * kAround * kRings <= kMaxVertices);
    std::memset(out, 0, sizeof *out);
    out->version = kHandVersion1;
    HandSkeleton skeleton;
    fill_skeleton(left, &skeleton);
    uint32_t vertex = 0, index = 0;
    for (const BoneCapsule& c : skeleton.capsules) {
        const XrPosef bone = bone_in_wrist(left, c.bone);
        const XrVector3f end{c.points[1].x, c.points[1].y, c.points[1].z};
        const float long_ = detail::length(end);
        const XrVector3f z = detail::times(end, -1 / long_);
        XrVector3f x = detail::cross({0, 1, 0}, z);
        x = detail::times(x, 1 / detail::length(x));
        const XrVector3f y = detail::cross(z, x);
        const uint32_t first = vertex;
        for (int ring = 0; ring < kRings; ++ring) {
            const bool far_end = ring >= kRings / 2;
            const float tilt = kPi / 2 * (far_end ? static_cast<float>(ring - kRings / 2) / 2.05f : static_cast<float>(ring - kRings / 2 + 1) / 2.05f);
            for (int i = 0; i < kAround; ++i, ++vertex) {
                const float turn = 2 * kPi * static_cast<float>(i) / kAround;
                XrVector3f n = detail::plus(detail::times(x, std::cos(turn) * std::cos(tilt)), detail::times(y, std::sin(turn) * std::cos(tilt)));
                n = detail::plus(n, detail::times(z, -std::sin(tilt)));
                XrVector3f p = detail::plus(detail::times(n, c.radius), far_end ? end : XrVector3f{0, 0, 0});
                p = compose(bone, {{0, 0, 0, 1}, p}).position;
                n = rotate(bone.orientation, n);
                out->positions[vertex] = {p.x, p.y, p.z};
                out->normals[vertex] = {n.x, n.y, n.z};
                out->uv[vertex] = {static_cast<float>(i) / kAround, static_cast<float>(ring) / (kRings - 1)};
                out->blend_indices[vertex] = {c.bone, -1, -1, -1};
                out->blend_weights[vertex] = {1, 0, 0, 0};
            }
        }
        const auto triangle = [&](uint32_t a, uint32_t b, uint32_t d) {
            for (const uint32_t v : {a, b, d}) out->indices[index++] = static_cast<int16_t>(first + v);
        };
        for (uint32_t ring = 0; ring + 1 < kRings; ++ring)
            for (uint32_t i = 0; i < kAround; ++i) {
                const uint32_t a = ring * kAround + i, b = ring * kAround + (i + 1) % kAround;
                triangle(a, a + kAround, b);
                triangle(b, a + kAround, b + kAround);
            }
        for (uint32_t i = 1; i + 1 < kAround; ++i) {
            triangle(0, i, i + 1);
            triangle((kRings - 1) * kAround, (kRings - 1) * kAround + i + 1, (kRings - 1) * kAround + i);
        }
    }
    out->vertex_count = vertex;
    out->index_count = index;
}

// `joints` in the app's space. False: the hand is not tracked.
inline bool fill_hand(bool left, const XrHandJointLocationEXT* joints, HandPose* out) {
    const auto valid = [&](int joint) {
        constexpr XrSpaceLocationFlags both = XR_SPACE_LOCATION_POSITION_VALID_BIT | XR_SPACE_LOCATION_ORIENTATION_VALID_BIT;
        return (joints[joint].locationFlags & both) == both;
    };
    if (!valid(XR_HAND_JOINT_WRIST_EXT)) return false;
    XrQuaternionf world[kBones];
    for (int i = 0; i < kBones; ++i) {
        const RestBone& b = kRestBones[i];
        const XrQuaternionf rest = rest_pose(left, i).orientation;
        // Tips have positions only; the stretch before the thumb's first joint does not turn.
        const bool own = i < kSkinnable && valid(b.joint);
        world[i] = own ? joints[b.joint].pose.orientation : b.parent < 0 ? XrQuaternionf{0, 0, 0, 1} : multiply(world[b.parent], rest);
        const XrQuaternionf local = b.parent < 0 ? XrQuaternionf{0, 0, 0, 1} : multiply(conjugate(world[b.parent]), world[i]);
        out->bones[i] = {local.x, local.y, local.z, local.w};
    }
    out->root = from_xr(joints[XR_HAND_JOINT_WRIST_EXT].pose);
    out->scale = 1;
    if (valid(XR_HAND_JOINT_MIDDLE_PROXIMAL_EXT)) {
        const XrVector3f a = joints[XR_HAND_JOINT_WRIST_EXT].pose.position, b = joints[XR_HAND_JOINT_MIDDLE_PROXIMAL_EXT].pose.position;
        const float palm = detail::length({b.x - a.x, b.y - a.y, b.z - a.z}) / detail::length(bone_in_wrist(left, kMiddle1).position);
        if (palm > 0.5f && palm < 2.0f) out->scale = palm;
    }
    out->status = 1;
    out->confidence = kConfidenceHigh;
    for (int32_t& f : out->fingers) f = kConfidenceHigh;
    return true;
}

}  // namespace axrb::hle::vrapi
