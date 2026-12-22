// Host test of src/hle/xr/meta_extensions.h, haptic_player.h and room.h: what apps are
// told and what the PC's runtime is sent for Meta's OpenXR extensions it lacks.
#include "hle/xr/haptic_player.h"
#include "hle/xr/room.h"

#include <atomic>
#include <cstdio>
#include <limits>

using namespace axrb::hle::xrmeta;

namespace {

int failures = 0;
#define CHECK(x) ((x) ? void() : (std::printf("FAIL line %d: %s\n", __LINE__, #x), void(++failures)))
bool near(float a, float b) { return std::fabs(a - b) < 0.02f; }

void system_reports() {
    // As an app leaves them: the answers uninitialised.
    XrSystemFaceTrackingProperties2FB face{XR_TYPE_SYSTEM_FACE_TRACKING_PROPERTIES2_FB, nullptr, 0xcccccccc, 0xcccccccc};
    XrSystemPassthroughProperties2FB passthrough{XR_TYPE_SYSTEM_PASSTHROUGH_PROPERTIES2_FB, &face, ~0ull};
    XrSystemHandTrackingPropertiesEXT hands{XR_TYPE_SYSTEM_HAND_TRACKING_PROPERTIES_EXT, &passthrough, XR_TRUE};
    XrSystemSpaceWarpPropertiesFB other{XR_TYPE_SYSTEM_SPACE_WARP_PROPERTIES_FB, &hands, 464, 512};  // not in the table
    report_absent(&other, answered_by_host([](const char* name) { return std::strcmp(name, "XR_EXT_hand_tracking") == 0; }));
    CHECK(!face.supportsVisualFaceTracking && !face.supportsAudioFaceTracking && !face.next && face.type == XR_TYPE_SYSTEM_FACE_TRACKING_PROPERTIES2_FB);
    CHECK(passthrough.capabilities == 0 && passthrough.next == &face);
    CHECK(hands.supportsHandTracking == XR_TRUE);  // the host's answer
    CHECK(other.recommendedMotionVectorImageRectWidth == 464 && other.next == &hands);
    report_absent(&other, 0);
    CHECK(hands.supportsHandTracking == XR_FALSE);
    report_absent(nullptr, 0);
    for (const SystemReport& r : kSystemReports) CHECK(r.size > sizeof(XrBaseOutStructure));
}

void small_answers() {
    CHECK(set_color_space(XR_COLOR_SPACE_REC709_FB) == XR_SUCCESS && set_color_space(XR_COLOR_SPACE_P3_FB) == XR_ERROR_COLOR_SPACE_UNSUPPORTED_FB);
    CHECK(refresh_rate(0, 90) == 90 && refresh_rate(-5, 90) == 90 && refresh_rate(13888889, 90) == 72 && refresh_rate(8333333, 90) == 120);
    CHECK(request_refresh_rate(0, 90) == XR_SUCCESS && request_refresh_rate(90, 90) == XR_SUCCESS);
    CHECK(request_refresh_rate(120, 90) == XR_ERROR_DISPLAY_REFRESH_RATE_UNSUPPORTED_FB);
    CHECK(request_refresh_rate(std::numeric_limits<float>::quiet_NaN(), 90) == XR_ERROR_DISPLAY_REFRESH_RATE_UNSUPPORTED_FB);
    CHECK(performance_hint(1, 75) == XR_SUCCESS && performance_hint(3, 75) == XR_ERROR_VALIDATION_FAILURE && performance_hint(2, 1) == XR_ERROR_VALIDATION_FAILURE);
    const float rates[] = {72, 90};
    float out[2] = {};
    uint32_t n = 0;
    CHECK(enumerate(rates, 2, 0, &n, static_cast<float*>(nullptr)) == XR_SUCCESS && n == 2);
    CHECK(enumerate(rates, 2, 1, &n, out) == XR_ERROR_SIZE_INSUFFICIENT && out[0] == 0);
    CHECK(enumerate(rates, 2, 2, &n, out) == XR_SUCCESS && out[1] == 90);
    CHECK(enumerate(rates, 2, 2, nullptr, out) == XR_ERROR_VALIDATION_FAILURE);
}

XrDuration total(const std::vector<HapticSegment>& s) {
    XrDuration sum = 0;
    for (const auto& x : s) sum += x.duration;
    return sum;
}

void haptic_segments() {
    // Strong then weak, over 100 ms: two stretches of 50 ms, give or take a step.
    const float two[] = {1.0f, 0.25f};
    auto s = envelope_segments(two, 2, 100000000);
    CHECK(total(s) == 100000000 && s.size() >= 2 && s.front().amplitude == 1.0f && s.back().amplitude == 0.25f);
    s = envelope_segments(two, 2, XR_MIN_HAPTIC_DURATION);
    CHECK(s.size() == 1 && s[0].amplitude == 1.0f && s[0].duration == XR_MIN_HAPTIC_DURATION);
    const float bad[] = {std::numeric_limits<float>::quiet_NaN(), 7.0f};
    s = envelope_segments(bad, 2, 10000000);
    CHECK(s.size() == 1 && s[0].amplitude >= 0 && s[0].amplitude <= 1);
    CHECK(envelope_segments(nullptr, 2, 1).empty() && envelope_segments(two, 0, 1).empty());
    s = envelope_segments(two, 2, std::numeric_limits<XrDuration>::max() / 4);  // absurd, but bounded
    CHECK(s.size() <= 4001);

    // 100 ms at 2 kHz: silence, then a tone at half strength.
    std::vector<float> wave(200);
    for (int i = 100; i < 200; ++i) wave[i] = i % 2 ? 0.5f : -0.5f;
    s = pcm_segments(wave.data(), 200, 2000);
    CHECK(total(s) == 100000000 && s.size() >= 2 && s.front().amplitude == 0 && s.back().amplitude == 0.5f);
    CHECK(pcm_segments(wave.data(), 200, 0).empty() && pcm_segments(wave.data(), 200, std::numeric_limits<float>::quiet_NaN()).empty());
    CHECK(pcm_segments(wave.data(), 1, 1e9f).size() == 1);
    CHECK(pcm_room(5000, 0, 2000) == 4000 && pcm_room(100, 0, 2000) == 100);
    CHECK(pcm_room(5000, 1000000000, 2000) == 2000 && pcm_room(5000, 3000000000, 2000) == 0);
}

void hand_aim() {
    XrHandJointLocationEXT joints[XR_HAND_JOINT_COUNT_EXT]{};
    for (auto& j : joints) {
        j.locationFlags = XR_SPACE_LOCATION_POSITION_VALID_BIT | XR_SPACE_LOCATION_ORIENTATION_VALID_BIT;
        j.pose.orientation.w = 1;
        j.radius = 0.008f;
    }
    joints[XR_HAND_JOINT_PALM_EXT].pose.orientation = {0, 1, 0, 0};
    joints[XR_HAND_JOINT_INDEX_PROXIMAL_EXT].pose.position = {1, 2, 3};
    joints[XR_HAND_JOINT_INDEX_TIP_EXT].pose.position.x = 0.016f;   // skins touch
    joints[XR_HAND_JOINT_MIDDLE_TIP_EXT].pose.position.x = 0.046f;  // 3 cm apart
    joints[XR_HAND_JOINT_RING_TIP_EXT].pose.position.x = 0.2f;
    joints[XR_HAND_JOINT_LITTLE_TIP_EXT].locationFlags = 0;
    XrHandJointLocationsEXT hand{XR_TYPE_HAND_JOINT_LOCATIONS_EXT, nullptr, XR_TRUE, XR_HAND_JOINT_COUNT_EXT, joints};
    XrHandTrackingAimStateFB aim{XR_TYPE_HAND_TRACKING_AIM_STATE_FB};
    aim_from_joints(hand, aim);
    CHECK(aim.status == (XR_HAND_TRACKING_AIM_COMPUTED_BIT_FB | XR_HAND_TRACKING_AIM_VALID_BIT_FB | XR_HAND_TRACKING_AIM_INDEX_PINCHING_BIT_FB));
    CHECK(aim.aimPose.orientation.y == 1 && aim.aimPose.position.z == 3);
    CHECK(aim.pinchStrengthIndex == 1 && near(aim.pinchStrengthMiddle, 0.444f) && aim.pinchStrengthRing == 0 && aim.pinchStrengthLittle == 0);
    joints[XR_HAND_JOINT_PALM_EXT].locationFlags = 0;
    aim_from_joints(hand, aim);
    CHECK(aim.status == 0 && aim.pinchStrengthIndex == 0);
    joints[XR_HAND_JOINT_PALM_EXT].locationFlags = joints[0 + 1].locationFlags;
    hand.isActive = XR_FALSE;
    aim_from_joints(hand, aim);
    CHECK(aim.status == 0);
}

struct Sent {
    HapticTarget target;
    float amplitude;
    XrDuration duration;
};
void player() {
    std::mutex lock;
    std::vector<Sent> sent;
    std::atomic<int> answer{XR_SUCCESS};
    auto count = [&] {
        std::lock_guard<std::mutex> held(lock);
        return sent.size();
    };
    auto wait_for = [&](size_t n) {
        for (int i = 0; i < 400 && count() < n; ++i) std::this_thread::sleep_for(std::chrono::milliseconds(5));
        return count() >= n;
    };
    const HapticTarget left{1, 2, 3}, right{1, 2, 4};
    constexpr XrDuration ms = 1000000;
    {
        HapticPlayer p([&](const HapticTarget& t, float a, XrDuration d) {
            std::lock_guard<std::mutex> held(lock);
            sent.push_back({t, a, d});
            return static_cast<XrResult>(answer.load());
        });
        // The first stretch at once, the others in order, the last with its own length.
        CHECK(p.play(left, {{1.0f, 30 * ms}, {0.5f, 30 * ms}, {0.2f, 30 * ms}}, false) == XR_SUCCESS);
        CHECK(count() >= 1 && p.pending(left) > 0 && p.pending(right) == 0);
        CHECK(wait_for(3));
        CHECK(sent[0].amplitude == 1.0f && sent[1].amplitude == 0.5f && sent[2].amplitude == 0.2f);
        CHECK(sent[0].duration == 40 * ms && sent[2].duration == 30 * ms);

        // Appended: after what plays; replaced: at once, and the rest is dropped.
        sent.clear();
        CHECK(p.play(left, {{0.3f, 400 * ms}, {0.4f, 400 * ms}}, false) == XR_SUCCESS);
        CHECK(p.play(left, {{0.9f, 400 * ms}}, true) == XR_SUCCESS && count() == 1 && p.pending(left) > 800 * ms);
        CHECK(p.play(left, {{0.7f, 30 * ms}}, false) == XR_SUCCESS && count() == 2 && sent[1].amplitude == 0.7f && p.pending(left) <= 30 * ms);

        // Nothing comes after a stop, an action's end or a failure.
        p.play(left, {{0.1f, 30 * ms}, {0.2f, 30 * ms}}, false);
        p.play(right, {{0.1f, 30 * ms}, {0.2f, 30 * ms}}, false);
        p.stop(left);
        p.stop_action(2);
        CHECK(p.pending(right) == 0);
        answer = XR_SESSION_NOT_FOCUSED;
        CHECK(p.play(left, {{0.1f, 30 * ms}, {0.2f, 30 * ms}}, false) == XR_SESSION_NOT_FOCUSED && p.pending(left) == 0);
        const size_t before = count();
        std::this_thread::sleep_for(std::chrono::milliseconds(120));
        CHECK(count() == before);
        answer = XR_SUCCESS;
        p.play(left, {{0.1f, 10000 * ms}, {0.2f, 30 * ms}}, false);
    }  // the player ends without waiting for the effect
}

// Every surface of the emulated room encloses it, and faces inwards.
void scene_room() {
    using namespace axrb::hle::xrmixed;
    const float w = 4, d = 3, h = 2.6f;
    const std::vector<RoomPart> parts = room_parts(w, d, h);
    CHECK(parts.size() == kRoomParts && parts[kFirstWall].kind == RoomPart::kWall && parts[kMeshPart].kind == RoomPart::kMesh);
    const XrVector3f middle{0, h / 2, 0};
    float area = 0;
    for (const RoomPart& part : parts) {
        if (part.kind == RoomPart::kRoom || part.kind == RoomPart::kMesh) continue;
        area += part.size.width * part.size.height;
        const XrVector3f in = rotate(part.pose.orientation, {0, 0, 1});
        const XrVector3f to{middle.x - part.pose.position.x, middle.y - part.pose.position.y, middle.z - part.pose.position.z};
        const float distance = std::sqrt(to.x * to.x + to.y * to.y + to.z * to.z);
        CHECK(near(in.x * to.x + in.y * to.y + in.z * to.z, distance));
        if (part.kind == RoomPart::kWall) CHECK(near(rotate(part.pose.orientation, {0, 1, 0}).y, 1));
    }
    CHECK(near(area, 2 * (w * d + w * h + d * h)));

    std::vector<XrVector3f> points;
    std::vector<uint32_t> indices;
    room_mesh(parts, &points, &indices);
    CHECK(points.size() == 24 && indices.size() == 36);
    for (const XrVector3f& p : points) CHECK(near(std::fabs(p.x), w / 2) && near(std::fabs(p.z), d / 2) && (near(p.y, 0) || near(p.y, h)));
    for (size_t i = 0; i < indices.size(); i += 3) {
        const XrVector3f &a = points[indices[i]], &b = points[indices[i + 1]], &c = points[indices[i + 2]];
        const XrVector3f n = cross({b.x - a.x, b.y - a.y, b.z - a.z}, {c.x - a.x, c.y - a.y, c.z - a.z});
        CHECK(n.x * (middle.x - a.x) + n.y * (middle.y - a.y) + n.z * (middle.z - a.z) > 0);
    }

    CHECK(std::memcmp(part_uuid(1).data, part_uuid(1).data, 16) == 0 && std::memcmp(part_uuid(1).data, part_uuid(2).data, 16) != 0);
    // A pose within a turned one.
    const XrPosef turned{{0, 0.70710678f, 0, 0.70710678f}, {1, 0, 0}};  // a quarter to the left
    const XrVector3f at = compose(turned, {{0, 0, 0, 1}, {0, 0, -2}}).position;
    CHECK(near(at.x, -1) && near(at.y, 0) && near(at.z, 0));
}

}  // namespace

int main() {
    system_reports();
    small_answers();
    haptic_segments();
    hand_aim();
    player();
    scene_room();
    if (failures) {
        std::printf("META_EXTENSIONS_FAIL (%d)\n", failures);
        return 1;
    }
    std::puts("META_EXTENSIONS_PASS");
}
