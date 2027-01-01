#pragma once
// XR_FB_hand_tracking_mesh and XR_FB_hand_tracking_capsules on a PC runtime
// that tracks hands but has no shape for them: the hand of vrapi_hands.h, on
// OpenXR's joints (registry.khronos.org/OpenXR/specs/1.1).

#include "vrapi_hands.h"

#include <algorithm>
#include <memory>

namespace axrb::hle::xrmeta {

struct HandShape {
    XrPosef bind[XR_HAND_JOINT_COUNT_EXT];  // against the wrist
    float radius[XR_HAND_JOINT_COUNT_EXT];
    XrHandJointEXT parent[XR_HAND_JOINT_COUNT_EXT];
    vrapi::HandMesh mesh;
};

inline std::unique_ptr<HandShape> hand_shape(bool left) {
    using namespace vrapi;
    auto out = std::make_unique<HandShape>();
    for (int j = 0; j < XR_HAND_JOINT_COUNT_EXT; ++j) {
        out->bind[j] = {{0, 0, 0, 1}, {0, 0, 0}};
        out->radius[j] = 0.008f;
    }
    // (The thumb's first two bones share a joint: the second is where it is.)
    for (int b = 0; b < kBones; ++b) {
        out->bind[kRestBones[b].joint] = bone_in_wrist(left, b);
        if (kRestBones[b].radius > 0) out->radius[kRestBones[b].joint] = kRestBones[b].radius;
    }
    const auto between = [&](int joint, int far_joint, float part) {
        const XrVector3f to = out->bind[far_joint].position;
        out->bind[joint] = {out->bind[far_joint].orientation, {to.x * part, to.y * part, to.z * part}};
        out->radius[joint] = 0.012f;
    };
    between(XR_HAND_JOINT_PALM_EXT, XR_HAND_JOINT_MIDDLE_PROXIMAL_EXT, 0.6f);
    between(XR_HAND_JOINT_INDEX_METACARPAL_EXT, XR_HAND_JOINT_INDEX_PROXIMAL_EXT, 0.35f);
    between(XR_HAND_JOINT_MIDDLE_METACARPAL_EXT, XR_HAND_JOINT_MIDDLE_PROXIMAL_EXT, 0.35f);
    between(XR_HAND_JOINT_RING_METACARPAL_EXT, XR_HAND_JOINT_RING_PROXIMAL_EXT, 0.35f);
    for (int j = 0; j < XR_HAND_JOINT_COUNT_EXT; ++j) {
        const bool first = j == XR_HAND_JOINT_PALM_EXT || j == XR_HAND_JOINT_THUMB_METACARPAL_EXT || j == XR_HAND_JOINT_INDEX_METACARPAL_EXT ||
                           j == XR_HAND_JOINT_MIDDLE_METACARPAL_EXT || j == XR_HAND_JOINT_RING_METACARPAL_EXT || j == XR_HAND_JOINT_LITTLE_METACARPAL_EXT;
        out->parent[j] = j == XR_HAND_JOINT_WRIST_EXT ? XR_HAND_JOINT_MAX_ENUM_EXT : first ? XR_HAND_JOINT_WRIST_EXT : static_cast<XrHandJointEXT>(j - 1);
    }
    fill_mesh(left, &out->mesh);
    return out;
}

// xrGetHandMeshFB: the counts, and the arrays once all three fit.
inline XrResult get_hand_mesh(const HandShape& shape, XrHandTrackingMeshFB* out) {
    if (!out) return XR_ERROR_VALIDATION_FAILURE;
    out->jointCountOutput = XR_HAND_JOINT_COUNT_EXT;
    out->vertexCountOutput = shape.mesh.vertex_count;
    out->indexCountOutput = shape.mesh.index_count;
    if (!out->jointCapacityInput && !out->vertexCapacityInput && !out->indexCapacityInput) return XR_SUCCESS;
    if (out->jointCapacityInput < out->jointCountOutput || out->vertexCapacityInput < out->vertexCountOutput || out->indexCapacityInput < out->indexCountOutput)
        return XR_ERROR_SIZE_INSUFFICIENT;
    if (!out->jointBindPoses || !out->jointRadii || !out->jointParents || !out->vertexPositions || !out->vertexNormals || !out->vertexUVs ||
        !out->vertexBlendIndices || !out->vertexBlendWeights || !out->indices)
        return XR_ERROR_VALIDATION_FAILURE;
    std::copy_n(shape.bind, XR_HAND_JOINT_COUNT_EXT, out->jointBindPoses);
    std::copy_n(shape.radius, XR_HAND_JOINT_COUNT_EXT, out->jointRadii);
    std::copy_n(shape.parent, XR_HAND_JOINT_COUNT_EXT, out->jointParents);
    for (uint32_t i = 0; i < shape.mesh.vertex_count; ++i) {
        const auto& p = shape.mesh.positions[i];
        const auto& n = shape.mesh.normals[i];
        out->vertexPositions[i] = {p.x, p.y, p.z};
        out->vertexNormals[i] = {n.x, n.y, n.z};
        out->vertexUVs[i] = {shape.mesh.uv[i].x, shape.mesh.uv[i].y};
        // Every vertex is one bone's.
        out->vertexBlendIndices[i] = {vrapi::kRestBones[shape.mesh.blend_indices[i].x].joint, 0, 0, 0};
        out->vertexBlendWeights[i] = {1, 0, 0, 0};
    }
    std::copy_n(shape.mesh.indices, shape.mesh.index_count, out->indices);
    return XR_SUCCESS;
}

// The capsules of a hand whose joints were located, in the same space.
inline void capsules_from_joints(const XrHandJointLocationsEXT& hand, XrHandTrackingCapsulesStateFB* out) {
    static_assert(vrapi::kMaxCapsules == XR_HAND_TRACKING_CAPSULE_COUNT_FB);
    for (uint32_t i = 0; i < XR_HAND_TRACKING_CAPSULE_COUNT_FB; ++i) {
        const auto& from = vrapi::kRestBones[vrapi::kCapsuleEnds[i][0]];
        const auto& to = vrapi::kRestBones[vrapi::kCapsuleEnds[i][1]];
        XrHandCapsuleFB& c = out->capsules[i];
        c = {{{0, 0, 0}, {0, 0, 0}}, from.radius, static_cast<XrHandJointEXT>(from.joint)};
        if (!hand.isActive || !hand.jointLocations || hand.jointCount < XR_HAND_JOINT_COUNT_EXT) continue;
        c.points[0] = hand.jointLocations[from.joint].pose.position;
        c.points[1] = hand.jointLocations[to.joint].pose.position;
    }
}

}  // namespace axrb::hle::xrmeta
