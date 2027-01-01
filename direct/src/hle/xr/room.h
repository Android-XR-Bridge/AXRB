#pragma once
// Poses, and the room of the emulated scene (mixed_reality.h), without an
// OpenXR runtime: tests/meta_extensions.cpp runs them.

#include <openxr/openxr.h>

#include <algorithm>
#include <cstring>
#include <string>
#include <vector>

namespace axrb::hle::xrmixed {

inline XrVector3f cross(const XrVector3f& a, const XrVector3f& b) {
    return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x};
}
inline XrVector3f rotate(const XrQuaternionf& q, const XrVector3f& v) {
    const XrVector3f u{q.x, q.y, q.z};
    XrVector3f t = cross(u, v);
    t = {2 * t.x, 2 * t.y, 2 * t.z};
    const XrVector3f c = cross(u, t);
    return {v.x + q.w * t.x + c.x, v.y + q.w * t.y + c.y, v.z + q.w * t.z + c.z};
}
inline XrQuaternionf multiply(const XrQuaternionf& a, const XrQuaternionf& b) {
    return {a.w * b.x + a.x * b.w + a.y * b.z - a.z * b.y, a.w * b.y - a.x * b.z + a.y * b.w + a.z * b.x,
            a.w * b.z + a.x * b.y - a.y * b.x + a.z * b.w, a.w * b.w - a.x * b.x - a.y * b.y - a.z * b.z};
}
// `b`, given in `a`, in a's base.
inline XrPosef compose(const XrPosef& a, const XrPosef& b) {
    const XrVector3f p = rotate(a.orientation, b.position);
    return {multiply(a.orientation, b.orientation), {a.position.x + p.x, a.position.y + p.y, a.position.z + p.z}};
}

// One thing of the scene: a plane is the x-y plane of its pose with +z into the
// room and, on walls, +y up. (The public documents name the plane, but not
// which way the axes point.)
struct RoomPart {
    enum Kind { kRoom, kFloor, kCeiling, kWall, kMesh } kind;
    const char* label;
    XrPosef pose;      // in the stage space
    XrExtent2Df size;  // of a plane, centred on its pose
};
constexpr uint32_t kRoomParts = 8;
constexpr uint32_t kFirstWall = 3, kMeshPart = 7;

inline std::vector<RoomPart> room_parts(float width, float depth, float height) {
    constexpr float h = 0.70710678f;
    const XrPosef identity{{0, 0, 0, 1}, {0, 0, 0}};
    return {
        {RoomPart::kRoom, "", identity, {}},
        {RoomPart::kFloor, "FLOOR", {{-h, 0, 0, h}, {0, 0, 0}}, {width, depth}},
        {RoomPart::kCeiling, "CEILING", {{h, 0, 0, h}, {0, height, 0}}, {width, depth}},
        // Clockwise seen from above: ahead, right, behind, left.
        {RoomPart::kWall, "WALL_FACE", {{0, 0, 0, 1}, {0, height / 2, -depth / 2}}, {width, height}},
        {RoomPart::kWall, "WALL_FACE", {{0, -h, 0, h}, {width / 2, height / 2, 0}}, {depth, height}},
        {RoomPart::kWall, "WALL_FACE", {{0, 1, 0, 0}, {0, height / 2, depth / 2}}, {width, height}},
        {RoomPart::kWall, "WALL_FACE", {{0, h, 0, h}, {-width / 2, height / 2, 0}}, {depth, height}},
        {RoomPart::kMesh, "GLOBAL_MESH", identity, {}},
    };
}

// The planes as triangles, counter-clockwise seen from inside the room.
inline void room_mesh(const std::vector<RoomPart>& parts, std::vector<XrVector3f>* vertices, std::vector<uint32_t>* indices) {
    for (const RoomPart& part : parts) {
        if (part.kind == RoomPart::kRoom || part.kind == RoomPart::kMesh) continue;
        const uint32_t first = static_cast<uint32_t>(vertices->size());
        const float x = part.size.width / 2, y = part.size.height / 2;
        for (const XrVector3f corner : {XrVector3f{-x, -y, 0}, XrVector3f{x, -y, 0}, XrVector3f{x, y, 0}, XrVector3f{-x, y, 0}})
            vertices->push_back(compose(part.pose, {{0, 0, 0, 1}, corner}).position);
        for (uint32_t i : {0u, 1u, 2u, 0u, 2u, 3u}) indices->push_back(first + i);
    }
}

// The parts' names stay the same from run to run.
inline XrUuidEXT part_uuid(uint32_t part) {
    XrUuidEXT id{};
    std::memcpy(id.data, "axrb room part ", 15);
    id.data[15] = static_cast<uint8_t>(part + 1);
    return id;
}

}  // namespace axrb::hle::xrmixed
