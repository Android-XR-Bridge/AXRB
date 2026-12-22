// Host test of what VrApi's layers and hands mean in OpenXR's terms
// (src/hle/xr/vrapi_layers.h, vrapi_hands.h): matrices made as Meta's public
// helper functions are documented to make them, and where they have to land.

#include <optional>

#include "hle/xr/vrapi_hands.h"

#include <cstdio>
#include <memory>

using namespace axrb::hle::vrapi;

namespace {

int g_failures = 0;
void check(bool ok, const char* what, int line) {
    if (ok) return;
    ++g_failures;
    std::printf("FAIL line %d: %s\n", line, what);
}
#define CHECK(x) check((x), #x, __LINE__)
bool near_(float a, float b, float slack = 1e-4f) { return std::fabs(a - b) < slack; }
bool same(const XrVector3f& a, const XrVector3f& b, float slack = 1e-4f) { return near_(a.x, b.x, slack) && near_(a.y, b.y, slack) && near_(a.z, b.z, slack); }

Matrix4 times(const Matrix4& a, const Matrix4& b) {
    Matrix4 r{};
    for (int i = 0; i < 4; ++i)
        for (int j = 0; j < 4; ++j)
            for (int k = 0; k < 4; ++k) r.m[i][j] += a.m[i][k] * b.m[k][j];
    return r;
}
Matrix4 scaling(float x, float y, float z) { return {{{x, 0, 0, 0}, {0, y, 0, 0}, {0, 0, z, 0}, {0, 0, 0, 1}}}; }
// ovrMatrix4f_TanAngleMatrixFromProjection
Matrix4 tan_from_projection(const Matrix4& p) { return {{{0.5f * p.m[0][0], 0, 0.5f * p.m[0][2] - 0.5f, 0}, {0, 0.5f * p.m[1][1], 0.5f * p.m[1][2] - 0.5f, 0}, {0, 0, -1, 0}, {0, 0, -1, 0}}}; }
// Where a point in the eye's space is in the texture.
void project(const Matrix4& t, const XrVector3f& p, float* u, float* v) {
    const float x = p.x / -p.z, y = p.y / -p.z;
    const float w = t.m[2][0] * x + t.m[2][1] * y - t.m[2][2];
    *u = (t.m[0][0] * x + t.m[0][1] * y - t.m[0][2]) / w;
    *v = (t.m[1][0] * x + t.m[1][1] * y - t.m[1][2]) / w;
}

void poses() {
    const XrPosef a{{0, 0.6f, 0, 0.8f}, {1, 2, 3}}, b{{0.6f, 0, 0, 0.8f}, {-1, 0, 5}};
    const XrPosef back = compose(inverse(a), compose(a, b));
    CHECK(same(back.position, b.position) && near_(back.orientation.x, 0.6f));
    const Matrix4 m = times(matrix_of(a), matrix_of(b)), n = matrix_of(compose(a, b));
    for (int i = 0; i < 16; ++i) CHECK(near_(m.m[i / 4][i % 4], n.m[i / 4][i % 4]));
    const XrQuaternionf q = quaternion_of({m.m[0][0], m.m[1][0], m.m[2][0]}, {m.m[0][1], m.m[1][1], m.m[2][1]}, {m.m[0][2], m.m[1][2], m.m[2][2]});
    const XrQuaternionf want = compose(a, b).orientation;
    CHECK(near_(std::fabs(q.x * want.x + q.y * want.y + q.z * want.z + q.w * want.w), 1));
}

void projections() {
    const XrFovf fov{-0.94f, 0.75f, 0.84f, -0.9f};
    const auto p = as_projection(tan_from_projection(projection_of(fov)), {0, 0, 1, 1});
    CHECK(p && !p->first_row_up);  // OpenGL's rows
    CHECK(p && near_(p->fov.angleLeft, fov.angleLeft) && near_(p->fov.angleRight, fov.angleRight) && near_(p->fov.angleUp, fov.angleUp) && near_(p->fov.angleDown, fov.angleDown));
    // The right half of the texture shows the right half of the view.
    const auto half = as_projection(tan_from_projection(projection_of({-0.7f, 0.7f, 0.7f, -0.7f})), {0.5f, 0, 0.5f, 1});
    CHECK(half && near_(half->fov.angleLeft, 0) && near_(half->fov.angleRight, 0.7f));
    CHECK(!as_projection(Matrix4{}, {0, 0, 1, 1}));
}

void quads() {
    // A square of 2 x 1 metres, turned and three metres away: any distance on
    // the same rays will do, so its corners' directions are compared.
    const XrPosef at{{0, std::sin(0.2f), 0, std::cos(0.2f)}, {0.5f, 0.3f, -3}};
    const Matrix4 inv = times(scaling(1 / 1.0f, 1 / 0.5f, 1), matrix_of(inverse(at)));  // the unit square goes from -1 to 1
    Matrix4 t{};
    for (int j = 0; j < 3; ++j) {
        const float mx = inv.m[0][j] * inv.m[2][3] - inv.m[0][3] * inv.m[2][j], my = inv.m[1][j] * inv.m[2][3] - inv.m[1][3] * inv.m[2][j], mz = -inv.m[2][j];
        t.m[0][j] = 0.5f * mx + 0.5f * mz;
        t.m[1][j] = -0.5f * my + 0.5f * mz;
        t.m[2][j] = mz;
    }
    // The documented matrix takes (tan x, tan y, -1); checks that this one is right.
    const auto q = as_quad(t, {0, 0, 1, 1});
    CHECK(q && q->first_row_up);
    if (!q) return;
    CHECK(near_(q->size.width / q->size.height, 2, 1e-2f));
    for (const float x : {-0.5f, 0.5f})
        for (const float y : {-0.5f, 0.5f}) {
            const XrVector3f corner = compose(q->pose, {{0, 0, 0, 1}, {x * q->size.width, y * q->size.height, 0}}).position;
            const XrVector3f real = compose(at, {{0, 0, 0, 1}, {x * 2, y * 1, 0}}).position;
            CHECK(same(detail::times(corner, 1 / detail::length(corner)), detail::times(real, 1 / detail::length(real)), 1e-3f));
        }
}

void rectangles() {
    const XrRect2Di r = pixels({0.5f, 0.25f, 0.5f, 0.25f}, 100, 80, false), turned = pixels({0.5f, 0.25f, 0.5f, 0.25f}, 100, 80, true);
    CHECK(r.offset.x == 50 && r.offset.y == 20 && r.extent.width == 50 && r.extent.height == 20);
    CHECK(turned.offset.x == 50 && turned.offset.y == 40 && turned.extent.height == 20);
    const XrRect2Di all = pixels(usable({0, 0, 0, 0}), 7, 5, true);
    CHECK(!all.offset.x && !all.offset.y && all.extent.width == 7 && all.extent.height == 5);
}

void spheres_and_cylinders() {
    Matrix4 identity = scaling(1, 1, 1);
    const auto whole = window_of(identity, {0, 0, 1, 1});
    CHECK(whole && whole->first_row_up);
    const Sphere s = as_sphere(identity, *whole);
    CHECK(near_(s.horizontal, 2 * kPi) && near_(s.upper, kPi / 2) && near_(s.lower, -kPi / 2) && near_(std::fabs(s.rotation.w), 1));
    // 180 degrees ahead in the left half of a side-by-side picture.
    const Matrix4 sbs{{{1, 0, -0.25f, 0}, {0, 1, 0, 0}, {0, 0, 1, 0}, {0, 0, 0, 1}}};
    const auto window = window_of(sbs, {0, 0, 0.5f, 1});
    CHECK(window && near_(window->u0, 0.25f) && near_(window->u1, 0.75f) && near_(window->rect.x, 0) && near_(window->rect.width, 0.5f));
    if (window) CHECK(near_(as_sphere(identity, *window).horizontal, kPi) && near_(std::fabs(as_sphere(identity, *window).rotation.w), 1));

    const XrPosef at{{0, std::sin(0.3f), 0, std::cos(0.3f)}, {0.2f, 0.1f, -1}};
    const Matrix4 t = times(scaling(1 / 2.0f, 1 / 1.5f, 1 / 2.0f), matrix_of(inverse(at)));  // two metres of radius
    const auto c = as_cylinder(t, *whole);
    CHECK(c && near_(c->radius, 2) && near_(c->angle, kPi) && same(c->pose.position, at.position) && near_(c->pose.orientation.y, at.orientation.y));
    if (c) CHECK(near_(c->radius * c->angle / c->aspect, 2 * std::tan(kPi / 6) * 1.5f));
}

void hands() {
    auto mesh = std::make_unique<HandMesh>();
    for (const bool left : {true, false}) {
        HandSkeleton skeleton;
        fill_skeleton(left, &skeleton);
        CHECK(skeleton.bone_count == kBones && skeleton.parents[0] == -1);
        for (int i = 1; i < kBones; ++i) CHECK(skeleton.parents[i] >= 0 && skeleton.parents[i] < i);
        CHECK((bone_in_wrist(left, kThumbTip).position.x > 0) == left);
        fill_mesh(left, mesh.get());
        CHECK(mesh->vertex_count && mesh->vertex_count <= kMaxVertices && mesh->index_count && mesh->index_count % 3 == 0 && mesh->index_count <= kMaxIndices);
        int outwards = 0;
        for (uint32_t i = 0; i < mesh->index_count; i += 3) {
            const auto at = [&](uint32_t k) { const Vector3& p = mesh->positions[mesh->indices[i + k]]; return XrVector3f{p.x, p.y, p.z}; };
            const Vector3& n = mesh->normals[mesh->indices[i]];
            const XrVector3f a = at(0), face = detail::cross(detail::plus(at(1), detail::times(a, -1)), detail::plus(at(2), detail::times(a, -1)));
            outwards += detail::dot(face, {n.x, n.y, n.z}) > -1e-9f;
        }
        CHECK(outwards == static_cast<int>(mesh->index_count / 3));  // counterclockwise from outside

        // Joints in the rest pose give the rest pose back, wherever the hand is.
        const XrPosef wrist{{0, 0.6f, 0, 0.8f}, {1, 1, -1}};
        XrHandJointLocationEXT joints[XR_HAND_JOINT_COUNT_EXT]{};
        for (int i = 0; i < kBones; ++i) joints[kRestBones[i].joint] = {15, compose(wrist, bone_in_wrist(left, i)), 0.01f};
        HandPose pose{};
        CHECK(fill_hand(left, joints, &pose));
        CHECK(near_(pose.scale, 1) && near_(pose.root.position.x, 1) && pose.status == 1);
        for (int i = 0; i < kSkinnable; ++i) {
            const Quat q = pose.bones[i];
            const XrQuaternionf rest = rest_pose(left, i).orientation;
            CHECK(near_(std::fabs(q.x * rest.x + q.y * rest.y + q.z * rest.z + q.w * rest.w), 1));
        }
        joints[XR_HAND_JOINT_WRIST_EXT].locationFlags = 0;
        CHECK(!fill_hand(left, joints, &pose));
    }
}

}  // namespace

int main() {
    poses();
    projections();
    quads();
    rectangles();
    spheres_and_cylinders();
    hands();
    std::printf("vrapi layers test: %d failure(s)\n", g_failures);
    return g_failures != 0;
}
