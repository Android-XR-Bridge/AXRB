#include "mixed_reality.h"

#include "meta_extensions.h"
#include "room.h"
#include "xr_api.h"

#include "../app_traits.h"

#include "../../log.h"
#include "../../platform/host_fs.h"
#include "../../platform/os.h"
#include "../../sysroot.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <deque>
#include <filesystem>
#include <fstream>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <sstream>

namespace axrb::hle::xrmixed {

namespace {

uint64_t result(XrResult r) { return static_cast<uint64_t>(static_cast<int64_t>(r)); }
template <class T>
T* p(uint64_t v) {
    return reinterpret_cast<T*>(v);
}

// One lock for everything here: nothing of the PC runtime's is called with it
// held but the making of spaces, which calls nothing back.
std::mutex g_lock;
XrInstance g_instance = XR_NULL_HANDLE;
bool g_resumed_events = false;
int g_see_through = -1;  // not asked yet
std::deque<XrEventDataBuffer> g_events;
uint64_t g_next = 0x4d520001;  // handles and request ids

template <class T>
void push(const T& event) {
    static_assert(sizeof(T) <= sizeof(XrEventDataBuffer));
    XrEventDataBuffer buffer{};
    std::memcpy(static_cast<void*>(&buffer), &event, sizeof event);
    g_events.push_back(buffer);
}
template <class T>
T handle() {
    return reinterpret_cast<T>(g_next++);
}

// --- passthrough ------------------------------------------------------------------------

struct Passthrough {
    bool running;
};
struct Layer {
    XrPassthroughFB passthrough;
    bool running;
};
struct Mesh {
    bool updatable;
    std::vector<XrVector3f> vertices;
    std::vector<uint32_t> indices;
};
std::map<XrPassthroughFB, Passthrough> g_passthroughs;
std::map<XrPassthroughLayerFB, Layer> g_layers;
std::map<XrTriangleMeshFB, std::unique_ptr<Mesh>> g_meshes;
std::set<XrGeometryInstanceFB> g_geometry;
std::set<XrPassthroughColorLutMETA> g_luts;
constexpr uint32_t kMaxLut = 64;

bool forced() {
    static const bool on = [] {
        const char* v = std::getenv("AXRB_XR_PASSTHROUGH");
        return v && v[0] == '1';
    }();
    return on;
}
bool passthrough_works(XrInstance instance, XrSystemId system) {
    return wish().passthrough_required || forced() || see_through(instance, system);
}

uint64_t CreatePassthrough(const uint64_t* a) {
    const auto* info = p<const XrPassthroughCreateInfoFB>(a[1]);
    auto* out = p<XrPassthroughFB>(a[2]);
    if (!info || !out) return result(XR_ERROR_VALIDATION_FAILURE);
    if (!passthrough_works(g_instance, XR_NULL_SYSTEM_ID)) return result(XR_ERROR_FEATURE_UNSUPPORTED);
    std::lock_guard<std::mutex> held(g_lock);
    *out = handle<XrPassthroughFB>();
    g_passthroughs[*out] = {(info->flags & XR_PASSTHROUGH_IS_RUNNING_AT_CREATION_BIT_FB) != 0};
    return result(XR_SUCCESS);
}
uint64_t DestroyPassthrough(const uint64_t* a) {
    std::lock_guard<std::mutex> held(g_lock);
    const auto gone = reinterpret_cast<XrPassthroughFB>(a[0]);
    for (auto it = g_layers.begin(); it != g_layers.end();) it = it->second.passthrough == gone ? g_layers.erase(it) : std::next(it);
    return result(g_passthroughs.erase(gone) ? XR_SUCCESS : XR_ERROR_HANDLE_INVALID);
}
template <bool Running>
uint64_t RunPassthrough(const uint64_t* a) {
    std::lock_guard<std::mutex> held(g_lock);
    const auto it = g_passthroughs.find(reinterpret_cast<XrPassthroughFB>(a[0]));
    if (it == g_passthroughs.end()) return result(XR_ERROR_HANDLE_INVALID);
    it->second.running = Running;
    return result(XR_SUCCESS);
}
void resumed(XrPassthroughLayerFB layer) {
    if (g_resumed_events) push(XrEventDataPassthroughLayerResumedMETA{XR_TYPE_EVENT_DATA_PASSTHROUGH_LAYER_RESUMED_META, nullptr, layer});
}
uint64_t CreateLayer(const uint64_t* a) {
    const auto* info = p<const XrPassthroughLayerCreateInfoFB>(a[1]);
    auto* out = p<XrPassthroughLayerFB>(a[2]);
    if (!info || !out) return result(XR_ERROR_VALIDATION_FAILURE);
    std::lock_guard<std::mutex> held(g_lock);
    if (!g_passthroughs.count(info->passthrough)) return result(XR_ERROR_HANDLE_INVALID);
    *out = handle<XrPassthroughLayerFB>();
    const bool running = (info->flags & XR_PASSTHROUGH_IS_RUNNING_AT_CREATION_BIT_FB) != 0;
    g_layers[*out] = {info->passthrough, running};
    if (running) resumed(*out);
    return result(XR_SUCCESS);
}
uint64_t DestroyLayer(const uint64_t* a) {
    std::lock_guard<std::mutex> held(g_lock);
    return result(g_layers.erase(reinterpret_cast<XrPassthroughLayerFB>(a[0])) ? XR_SUCCESS : XR_ERROR_HANDLE_INVALID);
}
template <bool Running>
uint64_t RunLayer(const uint64_t* a) {
    std::lock_guard<std::mutex> held(g_lock);
    const auto it = g_layers.find(reinterpret_cast<XrPassthroughLayerFB>(a[0]));
    if (it == g_layers.end()) return result(XR_ERROR_HANDLE_INVALID);
    if (Running && !it->second.running) resumed(it->first);
    it->second.running = Running;
    return result(XR_SUCCESS);
}
// Looks (tint, edges, colour maps) have no counterpart on a PC.
uint64_t StyleLayer(const uint64_t* a) {
    if (!a[1]) return result(XR_ERROR_VALIDATION_FAILURE);
    std::lock_guard<std::mutex> held(g_lock);
    return result(g_layers.count(reinterpret_cast<XrPassthroughLayerFB>(a[0])) ? XR_SUCCESS : XR_ERROR_HANDLE_INVALID);
}
uint64_t Preferences(const uint64_t* a) {
    auto* out = p<XrPassthroughPreferencesMETA>(a[1]);
    if (!out) return result(XR_ERROR_VALIDATION_FAILURE);
    out->flags = see_through(g_instance, XR_NULL_SYSTEM_ID) ? XR_PASSTHROUGH_PREFERENCE_DEFAULT_TO_ACTIVE_BIT_META : 0;
    return result(XR_SUCCESS);
}
uint64_t CreateGeometry(const uint64_t* a) {
    const auto* info = p<const XrGeometryInstanceCreateInfoFB>(a[1]);
    auto* out = p<XrGeometryInstanceFB>(a[2]);
    if (!info || !out) return result(XR_ERROR_VALIDATION_FAILURE);
    std::lock_guard<std::mutex> held(g_lock);
    if (!g_layers.count(info->layer) || !g_meshes.count(info->mesh)) return result(XR_ERROR_HANDLE_INVALID);
    *out = handle<XrGeometryInstanceFB>();
    g_geometry.insert(*out);
    return result(XR_SUCCESS);
}
uint64_t DestroyGeometry(const uint64_t* a) {
    std::lock_guard<std::mutex> held(g_lock);
    return result(g_geometry.erase(reinterpret_cast<XrGeometryInstanceFB>(a[0])) ? XR_SUCCESS : XR_ERROR_HANDLE_INVALID);
}
uint64_t MoveGeometry(const uint64_t* a) {
    std::lock_guard<std::mutex> held(g_lock);
    return result(g_geometry.count(reinterpret_cast<XrGeometryInstanceFB>(a[0])) ? XR_SUCCESS : XR_ERROR_HANDLE_INVALID);
}
uint64_t CreateLut(const uint64_t* a) {
    const auto* info = p<const XrPassthroughColorLutCreateInfoMETA>(a[1]);
    auto* out = p<XrPassthroughColorLutMETA>(a[2]);
    if (!info || !out) return result(XR_ERROR_VALIDATION_FAILURE);
    if (!info->resolution || info->resolution > kMaxLut || (info->resolution & (info->resolution - 1))) return result(XR_ERROR_VALIDATION_FAILURE);
    std::lock_guard<std::mutex> held(g_lock);
    if (!g_passthroughs.count(reinterpret_cast<XrPassthroughFB>(a[0]))) return result(XR_ERROR_HANDLE_INVALID);
    *out = handle<XrPassthroughColorLutMETA>();
    g_luts.insert(*out);
    return result(XR_SUCCESS);
}
uint64_t DestroyLut(const uint64_t* a) {
    std::lock_guard<std::mutex> held(g_lock);
    return result(g_luts.erase(reinterpret_cast<XrPassthroughColorLutMETA>(a[0])) ? XR_SUCCESS : XR_ERROR_HANDLE_INVALID);
}
uint64_t UpdateLut(const uint64_t* a) {
    std::lock_guard<std::mutex> held(g_lock);
    return result(g_luts.count(reinterpret_cast<XrPassthroughColorLutMETA>(a[0])) ? XR_SUCCESS : XR_ERROR_HANDLE_INVALID);
}

// --- XR_FB_triangle_mesh ----------------------------------------------------------------

uint64_t CreateMesh(const uint64_t* a) {
    const auto* info = p<const XrTriangleMeshCreateInfoFB>(a[1]);
    auto* out = p<XrTriangleMeshFB>(a[2]);
    if (!info || !out) return result(XR_ERROR_VALIDATION_FAILURE);
    const bool updatable = (info->flags & XR_TRIANGLE_MESH_MUTABLE_BIT_FB) != 0;
    if (!updatable && (!info->vertexBuffer || !info->indexBuffer)) return result(XR_ERROR_VALIDATION_FAILURE);
    auto mesh = std::make_unique<Mesh>();
    mesh->updatable = updatable;
    mesh->vertices.resize(info->vertexCount);
    mesh->indices.resize(static_cast<size_t>(info->triangleCount) * 3);
    if (info->vertexBuffer) std::copy_n(info->vertexBuffer, mesh->vertices.size(), mesh->vertices.begin());
    if (info->indexBuffer) std::copy_n(info->indexBuffer, mesh->indices.size(), mesh->indices.begin());
    std::lock_guard<std::mutex> held(g_lock);
    *out = handle<XrTriangleMeshFB>();
    g_meshes[*out] = std::move(mesh);
    return result(XR_SUCCESS);
}
uint64_t DestroyMesh(const uint64_t* a) {
    std::lock_guard<std::mutex> held(g_lock);
    return result(g_meshes.erase(reinterpret_cast<XrTriangleMeshFB>(a[0])) ? XR_SUCCESS : XR_ERROR_HANDLE_INVALID);
}
template <class F>
uint64_t with_mesh(uint64_t mesh, F&& f) {
    std::lock_guard<std::mutex> held(g_lock);
    const auto it = g_meshes.find(reinterpret_cast<XrTriangleMeshFB>(mesh));
    if (it == g_meshes.end()) return result(XR_ERROR_HANDLE_INVALID);
    if (!it->second->updatable) return result(XR_ERROR_CALL_ORDER_INVALID);
    f(*it->second);
    return result(XR_SUCCESS);
}
uint64_t MeshVertices(const uint64_t* a) {
    if (!a[1]) return result(XR_ERROR_VALIDATION_FAILURE);
    return with_mesh(a[0], [&](Mesh& m) { *p<XrVector3f*>(a[1]) = m.vertices.data(); });
}
uint64_t MeshIndices(const uint64_t* a) {
    if (!a[1]) return result(XR_ERROR_VALIDATION_FAILURE);
    return with_mesh(a[0], [&](Mesh& m) { *p<uint32_t*>(a[1]) = m.indices.data(); });
}
uint64_t MeshTouched(const uint64_t* a) {
    return with_mesh(a[0], [](Mesh&) {});
}
uint64_t MeshBeginVertices(const uint64_t* a) {
    if (!a[1]) return result(XR_ERROR_VALIDATION_FAILURE);
    return with_mesh(a[0], [&](Mesh& m) { *p<uint32_t>(a[1]) = static_cast<uint32_t>(m.vertices.size()); });
}

// --- spatial entities -------------------------------------------------------------------

using Uuid = std::string;  // the 16 bytes
Uuid uuid_of(const XrUuidEXT& id) { return Uuid(reinterpret_cast<const char*>(id.data), sizeof id.data); }
XrUuidEXT uuid_from(const Uuid& id) {
    XrUuidEXT out{};
    std::memcpy(out.data, id.data(), std::min(id.size(), sizeof out.data));
    return out;
}

using Component = XrSpaceComponentTypeFB;
struct Entity {
    XrPosef pose;     // in the stage space
    bool saved;       // found again in the next run
    int part = -1;    // of the room; -1: an anchor of the app's
    std::vector<Component> components;
    bool has(Component c) const { return std::find(components.begin(), components.end(), c) != components.end(); }
};
struct Open {  // a space the app has of an entity
    Uuid uuid;
    std::set<Component> enabled;
};
struct Answer {  // of a query or discovery, until it is retrieved
    std::vector<std::pair<XrSpace, XrUuidEXT>> spaces;
};
std::map<Uuid, Entity> g_entities;
std::map<XrSpace, Open> g_open;
std::map<XrAsyncRequestIdFB, Answer> g_answers;
std::vector<RoomPart> g_room;
bool g_loaded = false;

std::filesystem::path anchors_file() {
    const std::wstring& root = running_app().data_directory;
    return root.empty() ? std::filesystem::path() : os::fs_path(root) / L"axrb-anchors.txt";
}
void load_anchors() {
    if (g_loaded) return;
    g_loaded = true;
    std::ifstream in(anchors_file());
    for (std::string line; std::getline(in, line);) {
        std::istringstream fields(line);
        std::string hex;
        XrPosef pose{};
        if (!(fields >> hex >> pose.position.x >> pose.position.y >> pose.position.z >> pose.orientation.x >> pose.orientation.y >> pose.orientation.z >>
              pose.orientation.w) || hex.size() != 32 || hex.find_first_not_of("0123456789abcdef") != std::string::npos)
            continue;
        Uuid id;
        for (size_t i = 0; i < 32; i += 2) id += static_cast<char>(std::stoi(hex.substr(i, 2), nullptr, 16));
        g_entities[id] = {pose, true, -1, {XR_SPACE_COMPONENT_TYPE_LOCATABLE_FB, XR_SPACE_COMPONENT_TYPE_STORABLE_FB}};
    }
}
// Whole or not at all: a run that ends meanwhile leaves the old file.
bool store_anchors() {
    const std::filesystem::path file = anchors_file();
    if (file.empty()) return false;
    std::error_code ec;
    std::filesystem::create_directories(file.parent_path(), ec);
    std::filesystem::path next = file;
    next += L".new";
    {
        std::ofstream out(next, std::ios::trunc);
        out.precision(9);
        for (const auto& [id, e] : g_entities) {
            if (!e.saved || e.part >= 0) continue;
            for (const char c : id) {
                char hex[3];
                std::snprintf(hex, sizeof hex, "%02x", static_cast<unsigned>(static_cast<unsigned char>(c)));
                out << hex;
            }
            const XrPosef& q = e.pose;
            for (const float v : {q.position.x, q.position.y, q.position.z, q.orientation.x, q.orientation.y, q.orientation.z, q.orientation.w}) out << ' ' << v;
            out << '\n';
        }
        out.close();
        if (!out) return false;
    }
    std::filesystem::rename(next, file, ec);
    if (ec) LOGW("xr", "anchors not saved: %s", ec.message().c_str());
    return !ec;
}

// AXRB_XR_ROOM=<width>x<depth>x<height> in metres; otherwise the play area.
void make_room(XrSession session) {
    if (!wish().scene || !g_room.empty()) return;
    float width = 0, depth = 0, height = 0;
    const char* given = std::getenv("AXRB_XR_ROOM");
    if (!given || std::sscanf(given, "%fx%fx%f", &width, &depth, &height) != 3) {
        XrExtent2Df area{};
        if (XR_FAILED(XR_APP(xrGetReferenceSpaceBoundsRect)(session, XR_REFERENCE_SPACE_TYPE_STAGE, &area))) area = {};
        width = area.width, depth = area.height, height = 2.6f;
    }
    width = std::clamp(width, 3.0f, 20.0f), depth = std::clamp(depth, 3.0f, 20.0f), height = std::clamp(height, 2.0f, 10.0f);
    g_room = room_parts(width, depth, height);
    for (uint32_t i = 0; i < g_room.size(); ++i) {
        Entity e{g_room[i].pose, true, static_cast<int>(i), {}};
        switch (g_room[i].kind) {
        case RoomPart::kRoom: e.components = {XR_SPACE_COMPONENT_TYPE_ROOM_LAYOUT_FB, XR_SPACE_COMPONENT_TYPE_SPACE_CONTAINER_FB}; break;
        case RoomPart::kMesh: e.components = {XR_SPACE_COMPONENT_TYPE_LOCATABLE_FB, XR_SPACE_COMPONENT_TYPE_SEMANTIC_LABELS_FB, XR_SPACE_COMPONENT_TYPE_TRIANGLE_MESH_META}; break;
        default: e.components = {XR_SPACE_COMPONENT_TYPE_LOCATABLE_FB, XR_SPACE_COMPONENT_TYPE_BOUNDED_2D_FB, XR_SPACE_COMPONENT_TYPE_SEMANTIC_LABELS_FB}; break;
        }
        g_entities[uuid_of(part_uuid(i))] = e;
    }
    LOGI("xr", "the scene is an empty room of %.1f x %.1f x %.1f m", width, depth, height);
}

XrResult stage_space(XrSession session, const XrPosef& pose, XrSpace* out) {
    const XrReferenceSpaceCreateInfo info{XR_TYPE_REFERENCE_SPACE_CREATE_INFO, nullptr, XR_REFERENCE_SPACE_TYPE_STAGE, pose};
    return XR_APP(xrCreateReferenceSpace)(session, &info, out);
}
// The app's space of an entity: the one it has, or a new one.
XrSpace open_entity(XrSession session, const Uuid& id, const Entity& e) {
    for (const auto& [space, open] : g_open)
        if (open.uuid == id) return space;
    XrSpace space = XR_NULL_HANDLE;
    if (XR_FAILED(stage_space(session, e.pose, &space))) return XR_NULL_HANDLE;
    Open open{id, {}};
    // What a thing of the room is, it is from the start.
    if (e.part >= 0)
        for (const Component c : e.components)
            if (c != XR_SPACE_COMPONENT_TYPE_LOCATABLE_FB) open.enabled.insert(c);
    g_open[space] = std::move(open);
    return space;
}
struct Found {
    Open* open;
    Entity* entity;
    explicit operator bool() const { return entity != nullptr; }
};
Found find(uint64_t space) {
    const auto it = g_open.find(reinterpret_cast<XrSpace>(space));
    if (it == g_open.end()) return {nullptr, nullptr};
    const auto e = g_entities.find(it->second.uuid);
    return e == g_entities.end() ? Found{nullptr, nullptr} : Found{&it->second, &e->second};
}
const RoomPart* part_with(uint64_t space, Component component, XrResult* r) {
    const Found f = find(space);
    *r = !f ? XR_ERROR_HANDLE_INVALID : !f.entity->has(component) ? XR_ERROR_SPACE_COMPONENT_NOT_SUPPORTED_FB : XR_SUCCESS;
    return *r == XR_SUCCESS && f.entity->part >= 0 ? &g_room[static_cast<size_t>(f.entity->part)] : nullptr;
}
XrAsyncRequestIdFB request(uint64_t out) { return *p<XrAsyncRequestIdFB>(out) = g_next++; }

uint64_t CreateAnchor(const uint64_t* a) {
    const auto* info = p<const XrSpatialAnchorCreateInfoFB>(a[1]);
    if (!info || !a[2]) return result(XR_ERROR_VALIDATION_FAILURE);
    const auto session = reinterpret_cast<XrSession>(a[0]);
    XrSpace stage = XR_NULL_HANDLE;
    if (const XrResult r = stage_space(session, {{0, 0, 0, 1}, {0, 0, 0}}, &stage); XR_FAILED(r)) return result(r);
    XrSpaceLocation at{XR_TYPE_SPACE_LOCATION};
    const XrResult located = XR_APP(xrLocateSpace)(info->space, stage, info->time, &at);
    XR_APP(xrDestroySpace)(stage);
    if (XR_FAILED(located)) return result(located);
    constexpr XrSpaceLocationFlags valid = XR_SPACE_LOCATION_ORIENTATION_VALID_BIT | XR_SPACE_LOCATION_POSITION_VALID_BIT;
    XrEventDataSpatialAnchorCreateCompleteFB done{XR_TYPE_EVENT_DATA_SPATIAL_ANCHOR_CREATE_COMPLETE_FB};
    done.result = XR_ERROR_RUNTIME_FAILURE;
    const XrPosef pose = compose(at.pose, info->poseInSpace);
    XrSpace space = XR_NULL_HANDLE;
    if ((at.locationFlags & valid) == valid && XR_SUCCEEDED(stage_space(session, pose, &space))) {
        os::random_bytes(done.uuid.data, sizeof done.uuid.data);
        done.uuid.data[6] = static_cast<uint8_t>((done.uuid.data[6] & 0x0f) | 0x40);  // a random UUID (RFC 9562)
        done.uuid.data[8] = static_cast<uint8_t>((done.uuid.data[8] & 0x3f) | 0x80);
        done.result = XR_SUCCESS;
        done.space = space;
    }
    std::lock_guard<std::mutex> held(g_lock);
    if (done.space) {
        g_entities[uuid_of(done.uuid)] = {pose, false, -1, {XR_SPACE_COMPONENT_TYPE_LOCATABLE_FB, XR_SPACE_COMPONENT_TYPE_STORABLE_FB}};
        g_open[space] = {uuid_of(done.uuid), {XR_SPACE_COMPONENT_TYPE_LOCATABLE_FB}};
    }
    done.requestId = request(a[2]);
    push(done);
    return result(XR_SUCCESS);
}
uint64_t SpaceUuid(const uint64_t* a) {
    if (!a[1]) return result(XR_ERROR_VALIDATION_FAILURE);
    std::lock_guard<std::mutex> held(g_lock);
    const Found f = find(a[0]);
    if (!f) return result(XR_ERROR_HANDLE_INVALID);
    *p<XrUuidEXT>(a[1]) = uuid_from(f.open->uuid);
    return result(XR_SUCCESS);
}
uint64_t SupportedComponents(const uint64_t* a) {
    std::lock_guard<std::mutex> held(g_lock);
    const Found f = find(a[0]);
    if (!f) return result(XR_ERROR_HANDLE_INVALID);
    return result(xrmeta::enumerate(f.entity->components.data(), static_cast<uint32_t>(f.entity->components.size()), static_cast<uint32_t>(a[1]), p<uint32_t>(a[2]),
                                    p<Component>(a[3])));
}
uint64_t SetComponent(const uint64_t* a) {
    const auto* info = p<const XrSpaceComponentStatusSetInfoFB>(a[1]);
    if (!info || !a[2]) return result(XR_ERROR_VALIDATION_FAILURE);
    std::lock_guard<std::mutex> held(g_lock);
    const Found f = find(a[0]);
    if (!f) return result(XR_ERROR_HANDLE_INVALID);
    if (!f.entity->has(info->componentType)) return result(XR_ERROR_SPACE_COMPONENT_NOT_SUPPORTED_FB);
    if ((f.open->enabled.count(info->componentType) != 0) == (info->enabled != XR_FALSE)) return result(XR_ERROR_SPACE_COMPONENT_STATUS_ALREADY_SET_FB);
    if (info->enabled) f.open->enabled.insert(info->componentType);
    else f.open->enabled.erase(info->componentType);
    push(XrEventDataSpaceSetStatusCompleteFB{XR_TYPE_EVENT_DATA_SPACE_SET_STATUS_COMPLETE_FB, nullptr, request(a[2]), XR_SUCCESS, reinterpret_cast<XrSpace>(a[0]),
                                             uuid_from(f.open->uuid), info->componentType, info->enabled});
    return result(XR_SUCCESS);
}
uint64_t ComponentStatus(const uint64_t* a) {
    auto* out = p<XrSpaceComponentStatusFB>(a[2]);
    if (!out) return result(XR_ERROR_VALIDATION_FAILURE);
    std::lock_guard<std::mutex> held(g_lock);
    const Found f = find(a[0]);
    if (!f) return result(XR_ERROR_HANDLE_INVALID);
    const auto type = static_cast<Component>(a[1]);
    if (!f.entity->has(type)) return result(XR_ERROR_SPACE_COMPONENT_NOT_SUPPORTED_FB);
    out->enabled = f.open->enabled.count(type) != 0;
    out->changePending = XR_FALSE;
    return result(XR_SUCCESS);
}

// The entities a query is about, opened.
template <class Match>
Answer collect(XrSession session, uint32_t most, Match&& match) {
    load_anchors();
    make_room(session);
    Answer answer;
    for (const auto& [id, e] : g_entities) {
        if (answer.spaces.size() >= most) break;
        if (!e.saved || !match(id, e)) continue;
        if (const XrSpace space = open_entity(session, id, e)) answer.spaces.emplace_back(space, uuid_from(id));
    }
    return answer;
}
bool one_of(const Uuid& id, const XrUuidEXT* ids, uint32_t count) {
    for (uint32_t i = 0; ids && i < count; ++i)
        if (uuid_of(ids[i]) == id) return true;
    return false;
}
// Answers nobody retrieves are dropped in the end.
void keep(XrAsyncRequestIdFB id, Answer answer) {
    g_answers[id] = std::move(answer);
    while (g_answers.size() > 64) g_answers.erase(g_answers.begin());
}

uint64_t QuerySpaces(const uint64_t* a) {
    const auto* info = p<const XrSpaceQueryInfoFB>(a[1]);
    if (!info || !a[2] || info->type != XR_TYPE_SPACE_QUERY_INFO_FB) return result(XR_ERROR_VALIDATION_FAILURE);
    const auto matches = [](const XrSpaceFilterInfoBaseHeaderFB* filter, const Uuid& id, const Entity& e) {
        for (auto* f = reinterpret_cast<const XrBaseInStructure*>(filter); f; f = f->next) {
            if (f->type == XR_TYPE_SPACE_UUID_FILTER_INFO_FB) {
                const auto* u = reinterpret_cast<const XrSpaceUuidFilterInfoFB*>(f);
                if (!one_of(id, u->uuids, u->uuidCount)) return false;
            } else if (f->type == XR_TYPE_SPACE_COMPONENT_FILTER_INFO_FB) {
                if (!e.has(reinterpret_cast<const XrSpaceComponentFilterInfoFB*>(f)->componentType)) return false;
            } else if (f->type == XR_TYPE_SPACE_STORAGE_LOCATION_FILTER_INFO_FB) {
                if (reinterpret_cast<const XrSpaceStorageLocationFilterInfoFB*>(f)->location != XR_SPACE_STORAGE_LOCATION_LOCAL_FB) return false;
            }
        }
        return true;
    };
    std::lock_guard<std::mutex> held(g_lock);
    Answer answer = collect(reinterpret_cast<XrSession>(a[0]), info->maxResultCount, [&](const Uuid& id, const Entity& e) {
        return matches(info->filter, id, e) && !(info->excludeFilter && matches(info->excludeFilter, id, e));
    });
    const XrAsyncRequestIdFB id = request(a[2]);
    if (!answer.spaces.empty()) push(XrEventDataSpaceQueryResultsAvailableFB{XR_TYPE_EVENT_DATA_SPACE_QUERY_RESULTS_AVAILABLE_FB, nullptr, id});
    keep(id, std::move(answer));
    push(XrEventDataSpaceQueryCompleteFB{XR_TYPE_EVENT_DATA_SPACE_QUERY_COMPLETE_FB, nullptr, id, XR_SUCCESS});
    return result(XR_SUCCESS);
}
uint64_t DiscoverSpaces(const uint64_t* a) {
    const auto* info = p<const XrSpaceDiscoveryInfoMETA>(a[1]);
    if (!info || !a[2] || (info->filterCount && !info->filters)) return result(XR_ERROR_VALIDATION_FAILURE);
    std::lock_guard<std::mutex> held(g_lock);
    Answer answer = collect(reinterpret_cast<XrSession>(a[0]), UINT32_MAX, [&](const Uuid& id, const Entity& e) {
        for (uint32_t i = 0; i < info->filterCount; ++i) {
            const auto* f = reinterpret_cast<const XrBaseInStructure*>(info->filters[i]);
            if (f->type == XR_TYPE_SPACE_FILTER_UUID_META) {
                const auto* u = reinterpret_cast<const XrSpaceFilterUuidMETA*>(f);
                if (!one_of(id, u->uuids, u->uuidCount)) return false;
            } else if (f->type == XR_TYPE_SPACE_FILTER_COMPONENT_META) {
                if (!e.has(reinterpret_cast<const XrSpaceFilterComponentMETA*>(f)->componentType)) return false;
            }
        }
        return true;
    });
    const XrAsyncRequestIdFB id = request(a[2]);
    if (!answer.spaces.empty()) push(XrEventDataSpaceDiscoveryResultsAvailableMETA{XR_TYPE_EVENT_DATA_SPACE_DISCOVERY_RESULTS_AVAILABLE_META, nullptr, id});
    keep(id, std::move(answer));
    push(XrEventDataSpaceDiscoveryCompleteMETA{XR_TYPE_EVENT_DATA_SPACE_DISCOVERY_COMPLETE_META, nullptr, id, XR_SUCCESS});
    return result(XR_SUCCESS);
}
// Both kinds of results: two calls, the second takes them.
template <class Results>
uint64_t Retrieve(const uint64_t* a) {
    auto* out = p<Results>(a[2]);
    if (!out) return result(XR_ERROR_VALIDATION_FAILURE);
    std::lock_guard<std::mutex> held(g_lock);
    const auto it = g_answers.find(a[1]);
    if (it == g_answers.end()) return result(XR_ERROR_VALIDATION_FAILURE);
    const auto& spaces = it->second.spaces;
    out->resultCountOutput = static_cast<uint32_t>(spaces.size());
    if (!out->resultCapacityInput) return result(XR_SUCCESS);
    if (out->resultCapacityInput < spaces.size()) return result(XR_ERROR_SIZE_INSUFFICIENT);
    if (!out->results && !spaces.empty()) return result(XR_ERROR_VALIDATION_FAILURE);
    for (size_t i = 0; i < spaces.size(); ++i) out->results[i] = {spaces[i].first, spaces[i].second};
    g_answers.erase(it);
    return result(XR_SUCCESS);
}

// Saves or forgets what `list` names; the scene is the system's and stays.
XrResult change_saved(const XrSpace* spaces, uint32_t count, bool saved) {
    load_anchors();
    for (uint32_t i = 0; i < count; ++i) {
        const Found f = find(reinterpret_cast<uint64_t>(spaces[i]));
        if (!f) return XR_ERROR_HANDLE_INVALID;
        if (!f.entity->has(XR_SPACE_COMPONENT_TYPE_STORABLE_FB)) return XR_ERROR_SPACE_COMPONENT_NOT_SUPPORTED_FB;
    }
    for (uint32_t i = 0; i < count; ++i) find(reinterpret_cast<uint64_t>(spaces[i])).entity->saved = saved;
    return XR_SUCCESS;
}
XrResult stored() { return store_anchors() ? XR_SUCCESS : XR_ERROR_RUNTIME_FAILURE; }

uint64_t SaveSpace(const uint64_t* a) {
    const auto* info = p<const XrSpaceSaveInfoFB>(a[1]);
    if (!info || !a[2]) return result(XR_ERROR_VALIDATION_FAILURE);
    std::lock_guard<std::mutex> held(g_lock);
    const bool local = info->location == XR_SPACE_STORAGE_LOCATION_LOCAL_FB;
    if (local)
        if (const XrResult r = change_saved(&info->space, 1, true); XR_FAILED(r)) return result(r);
    const Found f = find(reinterpret_cast<uint64_t>(info->space));
    if (!f) return result(XR_ERROR_HANDLE_INVALID);
    push(XrEventDataSpaceSaveCompleteFB{XR_TYPE_EVENT_DATA_SPACE_SAVE_COMPLETE_FB, nullptr, request(a[2]),
                                        local ? stored() : XR_ERROR_SPACE_CLOUD_STORAGE_DISABLED_FB, info->space, uuid_from(f.open->uuid), info->location});
    return result(XR_SUCCESS);
}
uint64_t EraseSpace(const uint64_t* a) {
    const auto* info = p<const XrSpaceEraseInfoFB>(a[1]);
    if (!info || !a[2]) return result(XR_ERROR_VALIDATION_FAILURE);
    std::lock_guard<std::mutex> held(g_lock);
    const bool local = info->location == XR_SPACE_STORAGE_LOCATION_LOCAL_FB;
    if (local)
        if (const XrResult r = change_saved(&info->space, 1, false); XR_FAILED(r)) return result(r);
    const Found f = find(reinterpret_cast<uint64_t>(info->space));
    if (!f) return result(XR_ERROR_HANDLE_INVALID);
    push(XrEventDataSpaceEraseCompleteFB{XR_TYPE_EVENT_DATA_SPACE_ERASE_COMPLETE_FB, nullptr, request(a[2]),
                                         local ? stored() : XR_ERROR_SPACE_CLOUD_STORAGE_DISABLED_FB, info->space, uuid_from(f.open->uuid), info->location});
    return result(XR_SUCCESS);
}
uint64_t SaveSpaceList(const uint64_t* a) {
    const auto* info = p<const XrSpaceListSaveInfoFB>(a[1]);
    if (!info || !a[2] || !info->spaceCount || !info->spaces) return result(XR_ERROR_VALIDATION_FAILURE);
    std::lock_guard<std::mutex> held(g_lock);
    const bool local = info->location == XR_SPACE_STORAGE_LOCATION_LOCAL_FB;
    if (local)
        if (const XrResult r = change_saved(info->spaces, info->spaceCount, true); XR_FAILED(r)) return result(r);
    push(XrEventDataSpaceListSaveCompleteFB{XR_TYPE_EVENT_DATA_SPACE_LIST_SAVE_COMPLETE_FB, nullptr, request(a[2]),
                                            local ? stored() : XR_ERROR_SPACE_CLOUD_STORAGE_DISABLED_FB});
    return result(XR_SUCCESS);
}
uint64_t SaveSpaces(const uint64_t* a) {
    const auto* info = p<const XrSpacesSaveInfoMETA>(a[1]);
    if (!info || !a[2] || !info->spaceCount || !info->spaces) return result(XR_ERROR_VALIDATION_FAILURE);
    std::lock_guard<std::mutex> held(g_lock);
    if (const XrResult r = change_saved(info->spaces, info->spaceCount, true); XR_FAILED(r)) return result(r);
    push(XrEventDataSpacesSaveResultMETA{XR_TYPE_EVENT_DATA_SPACES_SAVE_RESULT_META, nullptr, request(a[2]), stored()});
    return result(XR_SUCCESS);
}
uint64_t EraseSpaces(const uint64_t* a) {
    const auto* info = p<const XrSpacesEraseInfoMETA>(a[1]);
    if (!info || !a[2] || (info->spaceCount && !info->spaces) || (info->uuidCount && !info->uuids)) return result(XR_ERROR_VALIDATION_FAILURE);
    std::lock_guard<std::mutex> held(g_lock);
    if (const XrResult r = change_saved(info->spaces, info->spaceCount, false); XR_FAILED(r)) return result(r);
    for (uint32_t i = 0; i < info->uuidCount; ++i)
        if (const auto it = g_entities.find(uuid_of(info->uuids[i])); it != g_entities.end() && it->second.part < 0) it->second.saved = false;
    push(XrEventDataSpacesEraseResultMETA{XR_TYPE_EVENT_DATA_SPACES_ERASE_RESULT_META, nullptr, request(a[2]), stored()});
    return result(XR_SUCCESS);
}

// --- the scene --------------------------------------------------------------------------

uint64_t BoundingBox2D(const uint64_t* a) {
    if (!a[2]) return result(XR_ERROR_VALIDATION_FAILURE);
    std::lock_guard<std::mutex> held(g_lock);
    XrResult r;
    if (const RoomPart* part = part_with(a[1], XR_SPACE_COMPONENT_TYPE_BOUNDED_2D_FB, &r))
        *p<XrRect2Df>(a[2]) = {{-part->size.width / 2, -part->size.height / 2}, part->size};
    return result(r);
}
uint64_t BoundingBox3D(const uint64_t* a) {
    std::lock_guard<std::mutex> held(g_lock);
    return result(find(a[1]) ? XR_ERROR_SPACE_COMPONENT_NOT_SUPPORTED_FB : XR_ERROR_HANDLE_INVALID);  // the room is empty
}
uint64_t Boundary2D(const uint64_t* a) {
    auto* out = p<XrBoundary2DFB>(a[2]);
    if (!out) return result(XR_ERROR_VALIDATION_FAILURE);
    std::lock_guard<std::mutex> held(g_lock);
    XrResult r;
    const RoomPart* part = part_with(a[1], XR_SPACE_COMPONENT_TYPE_BOUNDED_2D_FB, &r);
    if (!part) return result(r);
    const float x = part->size.width / 2, y = part->size.height / 2;
    const XrVector2f corners[] = {{-x, -y}, {x, -y}, {x, y}, {-x, y}};
    return result(xrmeta::enumerate(corners, 4, out->vertexCapacityInput, &out->vertexCountOutput, out->vertices));
}
uint64_t SemanticLabels(const uint64_t* a) {
    auto* out = p<XrSemanticLabelsFB>(a[2]);
    if (!out) return result(XR_ERROR_VALIDATION_FAILURE);
    std::lock_guard<std::mutex> held(g_lock);
    XrResult r;
    const RoomPart* part = part_with(a[1], XR_SPACE_COMPONENT_TYPE_SEMANTIC_LABELS_FB, &r);
    if (!part) return result(r);
    return result(xrmeta::enumerate(part->label, static_cast<uint32_t>(std::strlen(part->label)), out->bufferCapacityInput, &out->bufferCountOutput, out->buffer));
}
uint64_t RoomLayout(const uint64_t* a) {
    auto* out = p<XrRoomLayoutFB>(a[2]);
    if (!out) return result(XR_ERROR_VALIDATION_FAILURE);
    std::lock_guard<std::mutex> held(g_lock);
    XrResult r;
    if (!part_with(a[1], XR_SPACE_COMPONENT_TYPE_ROOM_LAYOUT_FB, &r)) return result(r);
    out->floorUuid = part_uuid(1);
    out->ceilingUuid = part_uuid(2);
    XrUuidEXT walls[4];
    for (uint32_t i = 0; i < 4; ++i) walls[i] = part_uuid(kFirstWall + i);
    return result(xrmeta::enumerate(walls, 4, out->wallUuidCapacityInput, &out->wallUuidCountOutput, out->wallUuids));
}
uint64_t Container(const uint64_t* a) {
    auto* out = p<XrSpaceContainerFB>(a[2]);
    if (!out) return result(XR_ERROR_VALIDATION_FAILURE);
    std::lock_guard<std::mutex> held(g_lock);
    XrResult r;
    if (!part_with(a[1], XR_SPACE_COMPONENT_TYPE_SPACE_CONTAINER_FB, &r)) return result(r);
    XrUuidEXT parts[kRoomParts - 1];
    for (uint32_t i = 1; i < kRoomParts; ++i) parts[i - 1] = part_uuid(i);
    return result(xrmeta::enumerate(parts, kRoomParts - 1, out->uuidCapacityInput, &out->uuidCountOutput, out->uuids));
}
uint64_t TriangleMesh(const uint64_t* a) {
    auto* out = p<XrSpaceTriangleMeshMETA>(a[2]);
    if (!out) return result(XR_ERROR_VALIDATION_FAILURE);
    std::lock_guard<std::mutex> held(g_lock);
    XrResult r;
    if (!part_with(a[0], XR_SPACE_COMPONENT_TYPE_TRIANGLE_MESH_META, &r)) return result(r);
    std::vector<XrVector3f> vertices;
    std::vector<uint32_t> indices;
    room_mesh(g_room, &vertices, &indices);
    r = xrmeta::enumerate(vertices.data(), static_cast<uint32_t>(vertices.size()), out->vertexCapacityInput, &out->vertexCountOutput, out->vertices);
    const XrResult i = xrmeta::enumerate(indices.data(), static_cast<uint32_t>(indices.size()), out->indexCapacityInput, &out->indexCountOutput, out->indices);
    return result(XR_FAILED(r) ? r : i);
}
// There is nothing to walk through: the room is known.
uint64_t SceneCapture(const uint64_t* a) {
    if (!a[1] || !a[2]) return result(XR_ERROR_VALIDATION_FAILURE);
    std::lock_guard<std::mutex> held(g_lock);
    push(XrEventDataSceneCaptureCompleteFB{XR_TYPE_EVENT_DATA_SCENE_CAPTURE_COMPLETE_FB, nullptr, request(a[2]), XR_SUCCESS});
    return result(XR_SUCCESS);
}

const std::pair<const char*, Command> kCommands[] = {
    {"xrCreatePassthroughFB", CreatePassthrough},
    {"xrDestroyPassthroughFB", DestroyPassthrough},
    {"xrPassthroughStartFB", RunPassthrough<true>},
    {"xrPassthroughPauseFB", RunPassthrough<false>},
    {"xrCreatePassthroughLayerFB", CreateLayer},
    {"xrDestroyPassthroughLayerFB", DestroyLayer},
    {"xrPassthroughLayerPauseFB", RunLayer<false>},
    {"xrPassthroughLayerResumeFB", RunLayer<true>},
    {"xrPassthroughLayerSetStyleFB", StyleLayer},
    {"xrPassthroughLayerSetKeyboardHandsIntensityFB", StyleLayer},
    {"xrCreateGeometryInstanceFB", CreateGeometry},
    {"xrDestroyGeometryInstanceFB", DestroyGeometry},
    {"xrGeometryInstanceSetTransformFB", MoveGeometry},
    {"xrGetPassthroughPreferencesMETA", Preferences},
    {"xrCreatePassthroughColorLutMETA", CreateLut},
    {"xrDestroyPassthroughColorLutMETA", DestroyLut},
    {"xrUpdatePassthroughColorLutMETA", UpdateLut},
    {"xrCreateTriangleMeshFB", CreateMesh},
    {"xrDestroyTriangleMeshFB", DestroyMesh},
    {"xrTriangleMeshGetVertexBufferFB", MeshVertices},
    {"xrTriangleMeshGetIndexBufferFB", MeshIndices},
    {"xrTriangleMeshBeginUpdateFB", MeshTouched},
    {"xrTriangleMeshEndUpdateFB", MeshTouched},
    {"xrTriangleMeshBeginVertexBufferUpdateFB", MeshBeginVertices},
    {"xrTriangleMeshEndVertexBufferUpdateFB", MeshTouched},
    {"xrCreateSpatialAnchorFB", CreateAnchor},
    {"xrGetSpaceUuidFB", SpaceUuid},
    {"xrEnumerateSpaceSupportedComponentsFB", SupportedComponents},
    {"xrSetSpaceComponentStatusFB", SetComponent},
    {"xrGetSpaceComponentStatusFB", ComponentStatus},
    {"xrQuerySpacesFB", QuerySpaces},
    {"xrRetrieveSpaceQueryResultsFB", Retrieve<XrSpaceQueryResultsFB>},
    {"xrSaveSpaceFB", SaveSpace},
    {"xrEraseSpaceFB", EraseSpace},
    {"xrSaveSpaceListFB", SaveSpaceList},
    {"xrGetSpaceContainerFB", Container},
    {"xrGetSpaceBoundingBox2DFB", BoundingBox2D},
    {"xrGetSpaceBoundingBox3DFB", BoundingBox3D},
    {"xrGetSpaceSemanticLabelsFB", SemanticLabels},
    {"xrGetSpaceBoundary2DFB", Boundary2D},
    {"xrGetSpaceRoomLayoutFB", RoomLayout},
    {"xrRequestSceneCaptureFB", SceneCapture},
    {"xrDiscoverSpacesMETA", DiscoverSpaces},
    {"xrRetrieveSpaceDiscoveryResultsMETA", Retrieve<XrSpaceDiscoveryResultsMETA>},
    {"xrSaveSpacesMETA", SaveSpaces},
    {"xrEraseSpacesMETA", EraseSpaces},
    {"xrGetSpaceTriangleMeshMETA", TriangleMesh},
};

}  // namespace

Command command(const char* name) {
    for (const auto& [known, fn] : kCommands)
        if (std::strcmp(known, name) == 0) return fn;
    return nullptr;
}

const Wish& wish() {
    static const Wish w = [] {
        const AppTraits& app = running_app();
        const auto lists = [](const std::vector<std::string>& all, const char* name) { return std::find(all.begin(), all.end(), name) != all.end(); };
        Wish out;
        out.passthrough_required = lists(app.required_features, "com.oculus.feature.PASSTHROUGH");
        out.passthrough = app.has_feature("com.oculus.feature.PASSTHROUGH") || lists(app.permissions, "com.oculus.permission.PASSTHROUGH") || forced();
        out.scene = lists(app.permissions, "com.oculus.permission.USE_SCENE");
        out.anchors = out.scene || lists(app.permissions, "com.oculus.permission.USE_ANCHOR_API");
        return out;
    }();
    return w;
}

void session_ended() {
    std::lock_guard<std::mutex> held(g_lock);
    g_passthroughs.clear();
    g_layers.clear();
    g_meshes.clear();
    g_geometry.clear();
    g_luts.clear();
    g_open.clear();  // the PC's runtime destroys the spaces themselves
    g_answers.clear();
    g_events.clear();
    for (auto it = g_entities.begin(); it != g_entities.end();) it = it->second.saved ? std::next(it) : g_entities.erase(it);
}
void begin(XrInstance instance, bool resumed_events) {
    session_ended();
    std::lock_guard<std::mutex> held(g_lock);
    g_instance = instance;
    g_resumed_events = resumed_events;
    g_see_through = -1;
}
void space_destroyed(XrSpace space) {
    std::lock_guard<std::mutex> held(g_lock);
    const auto it = g_open.find(space);
    if (it == g_open.end()) return;
    if (const auto e = g_entities.find(it->second.uuid); e != g_entities.end() && !e->second.saved) g_entities.erase(e);
    g_open.erase(it);
}

bool see_through(XrInstance instance, XrSystemId system) {
    {
        std::lock_guard<std::mutex> held(g_lock);
        if (g_see_through >= 0) return g_see_through != 0;
    }
    if (!instance) return false;
    const XrSystemGetInfo headset{XR_TYPE_SYSTEM_GET_INFO, nullptr, XR_FORM_FACTOR_HEAD_MOUNTED_DISPLAY};
    if (!system && XR_FAILED(XR_APP(xrGetSystem)(instance, &headset, &system))) return false;
    XrEnvironmentBlendMode modes[8];
    uint32_t n = 0;
    if (XR_FAILED(XR_APP(xrEnumerateEnvironmentBlendModes)(instance, system, XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO, 8, &n, modes))) return false;
    const bool found = std::find(modes, modes + n, XR_ENVIRONMENT_BLEND_MODE_ALPHA_BLEND) != modes + n;
    LOGI("xr", "passthrough: %s", found ? "the PC runtime's see-through picture" : "a plain backdrop, as the PC's runtime has no see-through picture");
    std::lock_guard<std::mutex> held(g_lock);
    g_see_through = found;
    return found;
}

void report(XrInstance instance, XrSystemId system, void* chain, const xrframe::Emulation& emulation) {
    for (auto* s = static_cast<XrBaseOutStructure*>(chain); s; s = s->next) {
        if (emulation.passthrough && passthrough_works(instance, system)) {
            if (s->type == XR_TYPE_SYSTEM_PASSTHROUGH_PROPERTIES_FB) reinterpret_cast<XrSystemPassthroughPropertiesFB*>(s)->supportsPassthrough = XR_TRUE;
            if (s->type == XR_TYPE_SYSTEM_PASSTHROUGH_PROPERTIES2_FB)
                reinterpret_cast<XrSystemPassthroughProperties2FB*>(s)->capabilities = XR_PASSTHROUGH_CAPABILITY_BIT_FB | XR_PASSTHROUGH_CAPABILITY_COLOR_BIT_FB;
            if (s->type == XR_TYPE_SYSTEM_PASSTHROUGH_COLOR_LUT_PROPERTIES_META)
                reinterpret_cast<XrSystemPassthroughColorLutPropertiesMETA*>(s)->maxColorLutResolution = kMaxLut;
        }
        if (emulation.anchors) {
            if (s->type == XR_TYPE_SYSTEM_SPATIAL_ENTITY_PROPERTIES_FB) reinterpret_cast<XrSystemSpatialEntityPropertiesFB*>(s)->supportsSpatialEntity = XR_TRUE;
            if (s->type == XR_TYPE_SYSTEM_SPACE_DISCOVERY_PROPERTIES_META)
                reinterpret_cast<XrSystemSpaceDiscoveryPropertiesMETA*>(s)->supportsSpaceDiscovery = XR_TRUE;
            if (s->type == XR_TYPE_SYSTEM_SPACE_PERSISTENCE_PROPERTIES_META)
                reinterpret_cast<XrSystemSpacePersistencePropertiesMETA*>(s)->supportsSpacePersistence = XR_TRUE;
        }
    }
}

bool poll(XrEventDataBuffer* out) {
    std::lock_guard<std::mutex> held(g_lock);
    if (!out || g_events.empty()) return false;
    *out = g_events.front();
    g_events.pop_front();
    return true;
}

const XrFrameEndInfo* prepare(const XrFrameEndInfo* info, bool* backdrop) {
    *backdrop = false;
    if (!info || !info->layers) return info;
    const auto is_ours = [](const XrCompositionLayerBaseHeader* l) { return l && l->type == XR_TYPE_COMPOSITION_LAYER_PASSTHROUGH_FB; };
    if (std::none_of(info->layers, info->layers + info->layerCount, is_ours)) return info;
    thread_local XrFrameEndInfo copy;
    thread_local std::vector<const XrCompositionLayerBaseHeader*> layers;
    layers.clear();
    bool shown = false;
    {
        std::lock_guard<std::mutex> held(g_lock);
        for (uint32_t i = 0; i < info->layerCount; ++i) {
            if (!is_ours(info->layers[i])) {
                layers.push_back(info->layers[i]);
                continue;
            }
            const auto it = g_layers.find(reinterpret_cast<const XrCompositionLayerPassthroughFB*>(info->layers[i])->layerHandle);
            if (it == g_layers.end() || !it->second.running) continue;
            const auto owner = g_passthroughs.find(it->second.passthrough);
            shown |= owner != g_passthroughs.end() && owner->second.running;
        }
    }
    copy = *info;
    copy.layers = layers.data();
    copy.layerCount = static_cast<uint32_t>(layers.size());
    if (shown) {
        if (see_through(g_instance, XR_NULL_SYSTEM_ID)) copy.environmentBlendMode = XR_ENVIRONMENT_BLEND_MODE_ALPHA_BLEND;
        else *backdrop = true;
    }
    return &copy;
}

XrColor4f backdrop_color() {
    static const XrColor4f color = [] {
        const char* given = std::getenv("AXRB_XR_PASSTHROUGH_COLOR");
        char* end = nullptr;
        unsigned long rgb = given ? std::strtoul(given[0] == '#' ? given + 1 : given, &end, 16) : 0;
        if (!given || *end || rgb > 0xffffff) rgb = 0x30343a;
        return XrColor4f{static_cast<float>(rgb >> 16) / 255.0f, static_cast<float>(rgb >> 8 & 255) / 255.0f, static_cast<float>(rgb & 255) / 255.0f, 1};
    }();
    return color;
}

}  // namespace axrb::hle::xrmixed
