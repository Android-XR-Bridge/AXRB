// Host natives of AXRB's Android framework (direct/framework), called by
// HotSpot directly (host ABI). Resource natives are Androitainer's resource
// host (direct/vm/framework-host/src/resources_host.cc) ported to JNI.

#include "jni_bridge.h"

#include "asset_stream.h"
#include "display.h"
#include "jni_util.h"
#include "media/hardware_buffer.h"
#include "libandroid.h"
#include "libc.h"
#include "package_cookies.h"

#include "../app.h"
#include "../files.h"
#include "../log.h"
#include "../platform/host_fs.h"
#include "../platform/os.h"
#include "../vfs.h"

#include "arun/asset_set.h"
#include "arun/axml.h"
#include "arun/res_string_pool.h"
#include "arun/res_table.h"
#include "arun/zip_reader.h"

#include <jni.h>

#ifdef _WIN32
#include <windows.h>
#else
#include <fcntl.h>
#include <unistd.h>
#endif

#include <algorithm>
#include <atomic>
#include <map>
#include <memory>
#include <mutex>
#include <set>

namespace axrb::hle {
using namespace linux_abi;

namespace {

AppEnvironment g_app;

// --- resources -------------------------------------------------------------------

constexpr uint64_t kMaxResourceFileBytes = 64ull << 20;

struct Resources {
    std::shared_ptr<arun::pkg::ZipReader> apks[kPackageCount];
    std::unique_ptr<arun::res::ResourceTable> tables[kPackageCount];
    arun::res::AssetSet assets;
    PackageCookies cookies;  // the asset set's cookies are table indices, not package indices
    std::vector<std::string> locales;  // of both tables, the app's first; NumberLocales
    size_t app_locales = 0;
    std::unique_ptr<std::vector<int32_t>> locale_ranks;  // the asset set's configuration points here
};
Resources* g_res = nullptr;

jintArray int_array(JNIEnv* env, const std::vector<int32_t>& values) {
    jintArray a = env->NewIntArray(static_cast<jsize>(values.size()));
    if (a && !values.empty()) env->SetIntArrayRegion(a, 0, static_cast<jsize>(values.size()), reinterpret_cast<const jint*>(values.data()));
    return a;
}

bool init_resources() {
    if (g_res) return true;
    auto* r = new Resources();
    auto framework = arun::pkg::ZipReader::Open(g_app.framework_res);
    if (!framework.ok()) {
        LOGE("framework", "cannot open framework resources %s", narrow(g_app.framework_res).c_str());
        return false;
    }
    r->apks[0] = std::make_shared<arun::pkg::ZipReader>(std::move(*framework));
    auto app = arun::pkg::ZipReader::Open(g_app.host_apk);
    if (app.ok()) r->apks[1] = std::make_shared<arun::pkg::ZipReader>(std::move(*app));
    for (int i = 0; i < 2; ++i) {
        if (!r->apks[i]) continue;
        const arun::pkg::ZipEntry* e = r->apks[i]->Find("resources.arsc");
        if (!e) continue;
        auto bytes = r->apks[i]->Extract(*e);
        if (!bytes.ok()) continue;
        auto table = arun::res::ResourceTable::Load(*bytes);
        if (!table.ok()) {
            LOGE("framework", "resources.arsc of package %d: %s", i, std::string(table.status().message()).c_str());
            continue;
        }
        // A table the set refuses is not kept: its package's resources stay
        // unresolved, and the package's files are still served.
        auto added = r->assets.AddTable(table->get());
        if (!added.ok()) {
            LOGE("framework", "resources.arsc of package %d: %s", i, std::string(added.status().message()).c_str());
            continue;
        }
        r->cookies.bind(*added, i);
        r->tables[i] = std::move(*table);
    }
    if (r->tables[kAppPackage]) r->tables[kAppPackage]->NumberLocales(&r->locales);
    r->app_locales = r->locales.size();
    if (r->tables[kFrameworkPackage]) r->tables[kFrameworkPackage]->NumberLocales(&r->locales);
    g_res = r;
    return true;
}

void write_resolved(const arun::res::Resolved& v, jint* out) {
    out[0] = v.value.type;
    out[1] = static_cast<jint>(v.value.data);
    out[2] = v.cookie;
    out[3] = static_cast<jint>(v.resid);
    out[4] = static_cast<jint>(v.spec_flags);
    out[5] = v.density;
    out[6] = 0;
}

bool xml_attrs(JNIEnv* env, jintArray ids, jintArray types, jintArray data, std::vector<arun::res::XmlAttr>* out) {
    out->clear();
    if (!ids) return true;
    const jsize n = env->GetArrayLength(ids);
    if (!types || !data || env->GetArrayLength(types) < n || env->GetArrayLength(data) < n) {
        throw_new(env, "java/lang/IllegalArgumentException", "attribute arrays");
        return false;
    }
    std::vector<jint> a(n), b(n), c(n);
    env->GetIntArrayRegion(ids, 0, n, a.data());
    env->GetIntArrayRegion(types, 0, n, b.data());
    env->GetIntArrayRegion(data, 0, n, c.data());
    for (jsize i = 0; i < n; ++i) {
        arun::res::XmlAttr x;
        x.resource_id = static_cast<uint32_t>(a[i]);
        x.value.type = static_cast<uint8_t>(b[i]);
        x.value.data = static_cast<uint32_t>(c[i]);
        out->push_back(x);
    }
    return true;
}

// The languages of the tables ("es-MX", "" for none): the app's, or those of both in the order of nativeSetConfiguration's ranks.
jobjectArray JNICALL am_getLocales(JNIEnv* env, jclass, jboolean app) {
    const size_t n = !init_resources() ? 0 : app ? g_res->app_locales : g_res->locales.size();
    jobjectArray names = env->NewObjectArray(static_cast<jsize>(n), env->FindClass("java/lang/String"), nullptr);
    for (size_t i = 0; names && i < n; ++i) {
        jstring name = env->NewStringUTF(g_res->locales[i].c_str());
        env->SetObjectArrayElement(names, static_cast<jsize>(i), name);
        env->DeleteLocalRef(name);
    }
    return names;
}

// The user's languages, the best known one first; --prop ro.axrb.host_locales=ca-ES,es-ES puts others in their place.
jstring JNICALL rl_userLanguages(JNIEnv* env, jclass, jstring first) {
    std::string list = libc::get_property("ro.axrb.host_locales");
    if (list.empty()) list = utf8(env, first) + "," + os::user_languages();
    return env->NewStringUTF(list.c_str());
}

// AssetManager.java holds a lock around it.
void JNICALL am_setConfiguration(JNIEnv* env, jclass, jint mcc, jint mnc, jintArray locale_ranks, jint orientation, jint touchscreen,
                                 jint density, jint keyboard, jint keyboard_hidden, jint navigation, jint screen_width,
                                 jint screen_height, jint smallest_dp, jint width_dp, jint height_dp, jint layout, jint ui_mode,
                                 jint color_mode, jint major) {
    if (!init_resources()) return;
    arun::res::Config c;
    c.mcc = static_cast<uint16_t>(mcc);
    c.mnc = static_cast<uint16_t>(mnc);
    auto ranks = std::make_unique<std::vector<int32_t>>(static_cast<size_t>(env->GetArrayLength(locale_ranks)));
    env->GetIntArrayRegion(locale_ranks, 0, static_cast<jsize>(ranks->size()), reinterpret_cast<jint*>(ranks->data()));
    c.locale_ranks = ranks.get();
    c.orientation = static_cast<uint8_t>(orientation);
    c.touchscreen = static_cast<uint8_t>(touchscreen);
    c.density = static_cast<uint16_t>(density);
    c.keyboard = static_cast<uint8_t>(keyboard);
    c.input_flags = static_cast<uint8_t>(keyboard_hidden & 0x03);
    c.navigation = static_cast<uint8_t>(navigation);
    c.screen_width = static_cast<uint16_t>(screen_width);
    c.screen_height = static_cast<uint16_t>(screen_height);
    c.smallest_screen_width_dp = static_cast<uint16_t>(smallest_dp);
    c.screen_width_dp = static_cast<uint16_t>(width_dp);
    c.screen_height_dp = static_cast<uint16_t>(height_dp);
    c.screen_layout = static_cast<uint8_t>(layout);
    c.ui_mode = static_cast<uint8_t>(ui_mode);
    c.color_mode = static_cast<uint8_t>(color_mode);
    c.sdk_version = static_cast<uint16_t>(major);
    g_res->assets.SetConfig(c);
    g_res->locale_ranks = std::move(ranks);  // no lookup reads the old ones any more
}

// Resources.java: the configuration of the app's resources, for native code.
void JNICALL res_setAppConfiguration(JNIEnv* env, jclass, jstring language, jstring country, jint mcc, jint mnc, jint orientation,
                                     jint touchscreen, jint density, jint keyboard, jint navigation, jint smallest_dp, jint width_dp,
                                     jint height_dp, jint screen_layout, jint ui_mode) {
    set_app_configuration({utf8(env, language), utf8(env, country), mcc, mnc, orientation, touchscreen, density, keyboard, navigation,
                           smallest_dp, width_dp, height_dp, screen_layout, ui_mode});
}

jboolean JNICALL am_getResourceValue(JNIEnv* env, jclass, jint resid, jint density, jboolean resolve, jintArray out) {
    if (!init_resources() || !out || env->GetArrayLength(out) < arun::res::kStyleNumEntries) return JNI_FALSE;
    auto v = g_res->assets.GetResource(static_cast<uint32_t>(resid), true, static_cast<uint16_t>(density));
    if (!v.ok()) {
        throw_new(env, "java/lang/RuntimeException", std::string(v.status().message()));
        return JNI_FALSE;
    }
    if (!*v) return JNI_FALSE;
    arun::res::Resolved value = **v;
    if (resolve) {
        if (auto s = g_res->assets.ResolveReference(&value); !s.ok()) {
            throw_new(env, "java/lang/RuntimeException", std::string(s.message()));
            return JNI_FALSE;
        }
    }
    jint values[7];
    write_resolved(value, values);
    env->SetIntArrayRegion(out, 0, 7, values);
    return JNI_TRUE;
}

jintArray JNICALL am_getBag(JNIEnv* env, jclass, jint resid) {
    if (!init_resources()) return nullptr;
    auto bag = g_res->assets.GetBag(static_cast<uint32_t>(resid));
    if (!bag.ok()) {
        throw_new(env, "java/lang/RuntimeException", std::string(bag.status().message()));
        return nullptr;
    }
    if (!*bag) return nullptr;
    std::vector<int32_t> v;
    v.push_back(static_cast<int32_t>((*bag)->spec_flags));
    v.push_back(static_cast<int32_t>((*bag)->entries.size()));
    for (const auto& e : (*bag)->entries) {
        v.push_back(static_cast<int32_t>(e.key));
        v.push_back(e.value.type);
        v.push_back(static_cast<int32_t>(e.value.data));
        v.push_back(e.cookie);
    }
    return int_array(env, v);
}

jstring JNICALL am_getResourceName(JNIEnv* env, jclass, jint resid) {
    if (!init_resources()) return nullptr;
    auto name = g_res->assets.ResourceName(static_cast<uint32_t>(resid));
    return name ? env->NewStringUTF(name->c_str()) : nullptr;
}

jint JNICALL am_getIdentifier(JNIEnv* env, jclass, jstring name, jstring type, jstring package) {
    if (!init_resources()) return 0;
    return static_cast<jint>(g_res->assets.Identifier(utf8(env, name), utf8(env, type), utf8(env, package)));
}

jstring JNICALL am_getPooledString(JNIEnv* env, jclass, jint cookie, jint index) {
    if (!init_resources()) return nullptr;
    auto s = g_res->assets.PooledString(cookie, static_cast<uint32_t>(index));
    if (!s.ok()) {
        throw_new(env, "java/lang/RuntimeException", std::string(s.status().message()));
        return nullptr;
    }
    return env->NewString(reinterpret_cast<const jchar*>(s->data()), static_cast<jsize>(s->size()));
}

jint JNICALL am_themeCreate(JNIEnv* env, jclass, jintArray pairs) {
    if (!init_resources() || !pairs) return 0;
    const jsize n = env->GetArrayLength(pairs);
    std::vector<jint> v(n);
    env->GetIntArrayRegion(pairs, 0, n, v.data());
    std::vector<std::pair<uint32_t, bool>> styles;
    for (jsize i = 0; i + 1 < n; i += 2) styles.emplace_back(static_cast<uint32_t>(v[i]), v[i + 1] != 0);
    auto id = g_res->assets.Theme(styles);
    if (!id.ok()) {
        throw_new(env, "java/lang/RuntimeException", std::string(id.status().message()));
        return 0;
    }
    return *id;
}

jboolean JNICALL am_themeGetAttribute(JNIEnv* env, jclass, jint theme, jint attr, jboolean resolve, jintArray out) {
    if (!init_resources() || !out || env->GetArrayLength(out) < arun::res::kStyleNumEntries) return JNI_FALSE;
    auto v = g_res->assets.ThemeAttribute(theme, static_cast<uint32_t>(attr));
    if (!v.ok()) {
        throw_new(env, "java/lang/RuntimeException", std::string(v.status().message()));
        return JNI_FALSE;
    }
    if (!*v) return JNI_FALSE;
    arun::res::Resolved value = **v;
    if (resolve) {
        if (auto s = g_res->assets.ResolveReference(&value); !s.ok()) {
            throw_new(env, "java/lang/RuntimeException", std::string(s.message()));
            return JNI_FALSE;
        }
    }
    jint values[7];
    write_resolved(value, values);
    env->SetIntArrayRegion(out, 0, 7, values);
    return JNI_TRUE;
}

void copy_out(JNIEnv* env, jintArray out, const std::vector<int32_t>& v) {
    if (out && !v.empty()) env->SetIntArrayRegion(out, 0, static_cast<jsize>(std::min<size_t>(v.size(), env->GetArrayLength(out))), reinterpret_cast<const jint*>(v.data()));
}

void JNICALL am_applyStyle(JNIEnv* env, jclass, jint theme, jintArray xml_ids, jintArray xml_types, jintArray xml_data, jint style_type,
                           jint style_data, jint def_attr, jint def_res, jintArray attrs, jintArray out_data, jintArray out_indices) {
    if (!init_resources() || !attrs) return;
    std::vector<arun::res::XmlAttr> xml;
    if (!xml_attrs(env, xml_ids, xml_types, xml_data, &xml)) return;
    const jsize n = env->GetArrayLength(attrs);
    std::vector<uint32_t> ids(n);
    env->GetIntArrayRegion(attrs, 0, n, reinterpret_cast<jint*>(ids.data()));
    std::vector<int32_t> data, indices;
    const arun::res::Value style{static_cast<uint8_t>(style_type), static_cast<uint32_t>(style_data)};
    auto s = g_res->assets.ApplyStyle(theme, xml, style, static_cast<uint32_t>(def_attr), static_cast<uint32_t>(def_res), ids, &data, &indices);
    if (!s.ok()) {
        throw_new(env, "java/lang/RuntimeException", std::string(s.message()));
        return;
    }
    copy_out(env, out_data, data);
    copy_out(env, out_indices, indices);
}

void JNICALL am_retrieveAttributes(JNIEnv* env, jclass, jintArray xml_ids, jintArray xml_types, jintArray xml_data, jintArray attrs,
                                   jintArray out_data, jintArray out_indices) {
    if (!init_resources() || !attrs) return;
    std::vector<arun::res::XmlAttr> xml;
    if (!xml_attrs(env, xml_ids, xml_types, xml_data, &xml)) return;
    const jsize n = env->GetArrayLength(attrs);
    std::vector<uint32_t> ids(n);
    env->GetIntArrayRegion(attrs, 0, n, reinterpret_cast<jint*>(ids.data()));
    std::vector<int32_t> data, indices;
    auto s = g_res->assets.RetrieveAttributes(xml, ids, &data, &indices);
    if (!s.ok()) {
        throw_new(env, "java/lang/RuntimeException", std::string(s.message()));
        return;
    }
    copy_out(env, out_data, data);
    copy_out(env, out_indices, indices);
}

// `path` of package `package` (kFrameworkPackage, kAppPackage; anything else has no files).
std::optional<std::vector<uint8_t>> read_package_file(JNIEnv* env, int package, const std::string& path, uint64_t limit) {
    const arun::pkg::ZipReader* zip = package >= 0 && package < kPackageCount && g_res ? g_res->apks[package].get() : nullptr;
    const arun::pkg::ZipEntry* e = zip ? zip->Find(path) : nullptr;
    if (!e || e->is_directory) {
        throw_new(env, "java/io/FileNotFoundException", path);
        return std::nullopt;
    }
    if (e->uncompressed_size > limit) {
        throw_new(env, "java/io/IOException", path + " is too large");
        return std::nullopt;
    }
    auto bytes = zip->Extract(*e);
    if (!bytes.ok()) {
        throw_new(env, "java/io/IOException", path + ": " + std::string(bytes.status().message()));
        return std::nullopt;
    }
    return std::move(*bytes);
}

// `path` of the package a resource cookie names.
std::optional<std::vector<uint8_t>> read_cookie_file(JNIEnv* env, int cookie, const std::string& path, uint64_t limit) {
    return read_package_file(env, g_res ? g_res->cookies.package(cookie) : -1, path, limit);
}

jbyteArray byte_array(JNIEnv* env, const std::vector<uint8_t>& data) {
    jbyteArray a = env->NewByteArray(static_cast<jsize>(data.size()));
    if (a && !data.empty()) env->SetByteArrayRegion(a, 0, static_cast<jsize>(data.size()), reinterpret_cast<const jbyte*>(data.data()));
    return a;
}

jbyteArray JNICALL am_openNonAsset(JNIEnv* env, jclass, jint cookie, jstring path) {
    if (!init_resources()) return nullptr;
    auto bytes = read_cookie_file(env, cookie, utf8(env, path), kMaxResourceFileBytes);
    return bytes ? byte_array(env, *bytes) : nullptr;
}

jobjectArray JNICALL am_openXmlBlock(JNIEnv* env, jclass, jint cookie, jstring path_text) {
    if (!init_resources()) return nullptr;
    const std::string path = utf8(env, path_text);
    auto bytes = read_cookie_file(env, cookie, path, kMaxResourceFileBytes);
    if (!bytes) return nullptr;
    auto doc = arun::axml::ParseEvents(*bytes);
    if (!doc.ok()) {
        throw_new(env, "org/xmlpull/v1/XmlPullParserException", path + ": " + std::string(doc.status().message()));
        return nullptr;
    }
    std::vector<int32_t> events, attrs;
    for (const auto& e : doc->events)
        events.insert(events.end(), {static_cast<int32_t>(e.kind), static_cast<int32_t>(e.line), static_cast<int32_t>(e.ns),
                                     static_cast<int32_t>(e.name), static_cast<int32_t>(e.first_attribute),
                                     static_cast<int32_t>(e.attribute_count)});
    for (const auto& at : doc->attributes)
        attrs.insert(attrs.end(), {static_cast<int32_t>(at.ns), static_cast<int32_t>(at.name), static_cast<int32_t>(at.resource_id),
                                   static_cast<int32_t>(at.raw), static_cast<int32_t>(at.type), static_cast<int32_t>(at.data)});
    jobjectArray result = env->NewObjectArray(3, env->FindClass("java/lang/Object"), nullptr);
    env->SetObjectArrayElement(result, 0, int_array(env, events));
    env->SetObjectArrayElement(result, 1, int_array(env, attrs));
    jobjectArray strings = env->NewObjectArray(static_cast<jsize>(doc->pool.size()), env->FindClass("java/lang/String"), nullptr);
    std::u16string s;
    for (uint32_t i = 0; i < doc->pool.size(); ++i) {
        if (!doc->pool.Get16(i, &s).ok()) {
            throw_new(env, "org/xmlpull/v1/XmlPullParserException", path + ": bad string pool");
            return nullptr;
        }
        jstring str = env->NewString(reinterpret_cast<const jchar*>(s.data()), static_cast<jsize>(s.size()));
        env->SetObjectArrayElement(strings, static_cast<jsize>(i), str);
        env->DeleteLocalRef(str);
    }
    env->SetObjectArrayElement(result, 2, strings);
    return result;
}

// Asset names are relative paths inside assets/; nothing may climb out.
bool asset_name(JNIEnv* env, jstring text, std::string& name) {
    name = utf8(env, text);
    if (name.find('\0') != std::string::npos) return false;
    for (size_t start = 0; start <= name.size();) {
        size_t end = name.find('/', start);
        if (end == std::string::npos) end = name.size();
        if (name.compare(start, end - start, "..") == 0 && end - start == 2) return false;
        start = end + 1;
    }
    while (!name.empty() && name.front() == '/') name.erase(name.begin());
    return true;
}

// The content of a small asset. Of a larger one null, and {an AssetStream, the
// length} in `stream`. Null and nothing there: no such asset.
jbyteArray JNICALL am_openAsset(JNIEnv* env, jclass, jstring text, jlongArray stream) {
    std::string name;
    if (!init_resources() || !asset_name(env, text, name) || name.empty() || !g_res->apks[1]) return nullptr;
    const arun::pkg::ZipEntry* e = g_res->apks[1]->Find("assets/" + name);
    if (!e || e->is_directory) return nullptr;
    if (e->uncompressed_size > AssetStream::kSmall) {
        auto* asset = new AssetStream(g_res->apks[1], *e);
        const jlong values[2] = {reinterpret_cast<jlong>(asset), static_cast<jlong>(asset->length())};
        env->SetLongArrayRegion(stream, 0, 2, values);
        return nullptr;
    }
    auto bytes = read_package_file(env, kAppPackage, "assets/" + name, AssetStream::kSmall);
    return bytes ? byte_array(env, *bytes) : nullptr;
}
// Fills out[at, at + count) from `position` on as far as the asset goes.
jint JNICALL am_readAsset(JNIEnv* env, jclass, jlong ptr, jlong position, jbyteArray out, jint at, jint count) {
    auto* asset = reinterpret_cast<AssetStream*>(ptr);
    if (!asset->seek(position)) return 0;
    jint done = 0;
    while (done < count) {
        const auto bytes = asset->next(static_cast<size_t>(count - done));
        if (!bytes) {
            throw_new(env, "java/io/IOException", "The asset is damaged at or after byte " + std::to_string(asset->position()));
            return done;
        }
        if (bytes->empty()) break;
        const auto size = static_cast<jsize>(bytes->size());
        env->SetByteArrayRegion(out, at + done, size, reinterpret_cast<const jbyte*>(bytes->data()));
        done += size;
    }
    return done;
}
void JNICALL am_closeAsset(JNIEnv*, jclass, jlong ptr) { delete reinterpret_cast<AssetStream*>(ptr); }

jobjectArray JNICALL am_list(JNIEnv* env, jclass, jstring text) {
    std::string dir;
    std::set<std::string> names;
    if (init_resources() && asset_name(env, text, dir) && g_res->apks[1]) {
        while (!dir.empty() && dir.back() == '/') dir.pop_back();
        const std::string prefix = dir.empty() ? "assets/" : "assets/" + dir + "/";
        for (const auto& e : g_res->apks[1]->entries()) {
            if (e.name.size() <= prefix.size() || e.name.compare(0, prefix.size(), prefix) != 0) continue;
            std::string rest = e.name.substr(prefix.size());
            if (const size_t slash = rest.find('/'); slash != std::string::npos) rest.resize(slash);
            if (!rest.empty()) names.insert(rest);
        }
    }
    jobjectArray out = env->NewObjectArray(static_cast<jsize>(names.size()), env->FindClass("java/lang/String"), nullptr);
    jsize i = 0;
    for (const std::string& n : names) {
        jstring s = env->NewStringUTF(n.c_str());
        env->SetObjectArrayElement(out, i++, s);
        env->DeleteLocalRef(s);
    }
    return out;
}

// {fd, offset, length} of an uncompressed asset (fd is a guest descriptor of
// the APK), or fd -1 for a compressed one.
jlongArray package_file_fd(JNIEnv* env, const std::string& path) {
    const arun::pkg::ZipEntry* e = g_res->apks[1]->Find(path);
    if (!e || e->is_directory) return nullptr;
    jlong values[3] = {-1, 0, 0};
    if (e->method == arun::pkg::CompressionMethod::kStore) {
        GuestThread* t = current_thread();
        if (!t) t = libc::adopt_current_thread();
        const int64_t fd = do_syscall(*t, 56, static_cast<uint64_t>(static_cast<int64_t>(AT_FDCWD_)),
                                      reinterpret_cast<uint64_t>(g_app.guest_apk.c_str()), O_RDONLY_ | O_CLOEXEC_, 0, 0, 0);
        if (fd >= 0) {
            values[0] = fd;
            values[1] = static_cast<jlong>(e->data_offset);
            values[2] = static_cast<jlong>(e->uncompressed_size);
        }
    }
    jlongArray out = env->NewLongArray(3);
    env->SetLongArrayRegion(out, 0, 3, values);
    return out;
}
jlongArray JNICALL am_openAssetFd(JNIEnv* env, jclass, jstring text) {
    std::string name;
    if (!init_resources() || !asset_name(env, text, name) || name.empty() || !g_res->apks[1]) return nullptr;
    return package_file_fd(env, "assets/" + name);
}
jlongArray JNICALL am_openNonAssetFd(JNIEnv* env, jclass, jstring text) {
    if (!init_resources() || !g_res->apks[1]) return nullptr;
    return package_file_fd(env, utf8(env, text));
}

// --- message queues ----------------------------------------------------------------

struct Queue {
    SharedEvent wake;
    bool main;  // the app's main thread, which takes the display's input
    std::shared_ptr<LooperWatch> watch;  // of descriptors the thread's ALooper has
    // For MessageQueue's own listeners of descriptors.
    os::ThreadId thread = os::thread_id();
    Looper* looper = nullptr;  // the thread's, once there was one
    bool made = false;         // for the queue
    JNIEnv* env = nullptr;     // during nativePollOnce
    jobject self = nullptr;
};

jlong JNICALL mq_init(JNIEnv*, jclass) {
    GuestThread* t = current_thread();
    auto* q = new Queue{{os::event_create(), os::event_close}, t && t->tid == process().pid};
    if (q->main) thread_looper(true);  // native code finds it with ALooper_forThread
    return reinterpret_cast<jlong>(q);
}
void JNICALL mq_destroy(JNIEnv*, jclass, jlong ptr) {
    auto* q = reinterpret_cast<Queue*>(ptr);
    if (q->made) drop_thread_looper();
    delete q;
}
void JNICALL mq_pollOnce(JNIEnv* env, jobject self, jlong ptr, jint timeout) {
    auto* q = reinterpret_cast<Queue*>(ptr);
    if (!q) return;
    looper_watch(q->watch, q->wake);
    if (q->main) {
        display_wait(q->wake.get(), timeout);
        dispatch_input(env);
    } else {
        os::event_wait(q->wake.get(), timeout < 0 ? os::kForever : static_cast<int64_t>(timeout) * 1000000);
    }
    if (q->watch && !env->ExceptionCheck()) {
        q->env = env;
        q->self = self;
        looper_run_ready(*current_thread(), q->watch.get());
        q->self = nullptr;
    }
}
// MessageQueue.dispatchEvents. Its events are ALOOPER_EVENT_INPUT and _OUTPUT, and one for all kinds of errors.
void dispatch_fd(Queue* q, int fd, int happened) {
    constexpr int kInputOutput = 3, kError = 4;
    // Not now: another listener has thrown, or native code polls the looper itself. The descriptor stays ready.
    if (!q->self || q->env->ExceptionCheck()) return;
    static const jmethodID dispatch = q->env->GetMethodID(q->env->GetObjectClass(q->self), "dispatchEvents", "(II)V");
    q->env->CallVoidMethod(q->self, dispatch, fd, (happened & kInputOutput) | (happened & ~kInputOutput ? kError : 0));
}
// Called with the MessageQueue's lock. False when the queue has to do it on its own thread, which has no looper yet.
jboolean JNICALL mq_setFileDescriptorEvents(JNIEnv*, jclass, jlong ptr, jint fd, jint events) {
    auto* q = reinterpret_cast<Queue*>(ptr);
    if (!q->looper && q->thread != os::thread_id()) return JNI_FALSE;
    if (!current_thread()) libc::adopt_current_thread();
    if (!q->looper) {
        q->made = !thread_looper(false);
        q->looper = thread_looper(true);
    }
    if (events) {
        looper_add_host_fd(q->looper, fd, events, [q, fd](GuestThread&, int happened) {
            dispatch_fd(q, fd, happened);
            return true;  // dispatchEvents has removed it if it is to go
        });
    } else {
        looper_remove_fd(q->looper, fd);
    }
    os::event_set(q->wake.get());
    return JNI_TRUE;
}
void JNICALL mq_wake(JNIEnv*, jclass, jlong ptr) {
    if (auto* q = reinterpret_cast<Queue*>(ptr)) os::event_set(q->wake.get());
}

// --- small natives ---------------------------------------------------------------

jlong JNICALL uptime_millis(JNIEnv*, jclass) { return static_cast<jlong>(monotonic_ns() / 1000000); }
jint JNICALL my_pid(JNIEnv*, jclass) { return process().pid; }
jint JNICALL my_tid(JNIEnv*, jclass) {
    GuestThread* t = current_thread();
    return t ? t->tid : static_cast<jint>(os::thread_id());
}
jint JNICALL log_println(JNIEnv* env, jclass, jint, jint priority, jstring tag, jstring message) {
    static const char letters[] = "??VDIWEFS";
    const std::string text = std::string(1, priority >= 0 && priority < 9 ? letters[priority] : '?') + "/" + utf8(env, tag) + ": " +
                             utf8(env, message) + "\n";
    log_raw(text.data(), text.size());
    return static_cast<jint>(text.size());
}
jlong JNICALL total_memory(JNIEnv*, jclass) { return static_cast<jlong>(guest_total_memory()); }
jlong JNICALL available_memory(JNIEnv*, jclass) { return static_cast<jlong>(guest_free_memory()); }

// Runtime.maxMemory() as on Android: the heap of the app's memory class.
// HotSpot's answer is a quarter of the PC's memory, of which apps would take
// their usual share for caches. The heap itself may still grow to that. Where
// it has outgrown the memory class, the answer is its size, so that what an app
// works out as free (maxMemory - totalMemory + freeMemory) is not negative.
jlong g_max_memory = 0;   // the memory class, in bytes
jlong g_heap_limit = 0;   // HotSpot's answer
jmethodID g_heap_size = nullptr;
jlong JNICALL max_memory(JNIEnv* env, jobject runtime) {
    return std::min(g_heap_limit, std::max(g_max_memory, env->CallLongMethod(runtime, g_heap_size)));
}
// The JDK reads the limit only while it starts, for direct buffers; those keep it.
void JNICALL set_max_memory(JNIEnv* env, jclass, jlong bytes) {
    jclass cls = env->FindClass("java/lang/Runtime");
    jobject runtime = env->CallStaticObjectMethod(cls, env->GetStaticMethodID(cls, "getRuntime", "()Ljava/lang/Runtime;"));
    g_max_memory = bytes;
    g_heap_limit = env->CallLongMethod(runtime, env->GetMethodID(cls, "maxMemory", "()J"));
    g_heap_size = env->GetMethodID(cls, "totalMemory", "()J");
    const JNINativeMethod method{const_cast<char*>("maxMemory"), const_cast<char*>("()J"), (void*)&max_memory};
    if (env->RegisterNatives(cls, &method, 1) != JNI_OK) env->ExceptionDescribe();
}
jlong JNICALL resident_memory(JNIEnv*, jclass) { return static_cast<jlong>(guest_memory().resident); }
jobject JNICALL app_class_loader(JNIEnv* env, jclass) {
    jclass loader = env->FindClass("java/lang/ClassLoader");
    jmethodID system = env->GetStaticMethodID(loader, "getSystemClassLoader", "()Ljava/lang/ClassLoader;");
    return env->CallStaticObjectMethod(loader, system);
}
void JNICALL wait_for_stop(JNIEnv*, jclass) {
    if (const os::Event event = session_stop_event()) os::event_wait(event);
    else for (;;) os::sleep_ms(1u << 30);  // no stop request can arrive
    request_session_end("stop requested");
}
// The files SharedPreferences.apply() left to a thread of its own
// (android.app.QueuedWork). The thread that ends the process may be in no state
// to call Java, so it only gives the other one the time.
std::atomic<int64_t> g_writes_queued{0}, g_writes_done{0};  // since the start
void finish_queued_writes() {
    const int64_t last = g_writes_queued.load();
    int64_t done = g_writes_done.load(), since = os::ticks_now();
    while (done < last) {
        os::sleep_ms(1);
        if (const int64_t now = g_writes_done.load(); now != done) {
            done = now;
            since = os::ticks_now();
        } else if (os::ticks_now() - since > 5 * os::ticks_per_second()) {
            LOGW("app", "%d preference files are not written: the thread that writes them is stuck", static_cast<int>(last - done));
            log_flush();
            return;
        }
    }
}
void JNICALL qw_setCounts(JNIEnv*, jclass, jlong queued, jlong done) {
    g_writes_queued = queued;
    g_writes_done = done;
    os::g_before_exit = &finish_queued_writes;
}
void JNICALL rh_displayInfo(JNIEnv* env, jclass, jintArray out) {
    const DisplayInfo display = display_info();
    const jint values[3] = {display.width, display.height, display.density};
    if (out && env->GetArrayLength(out) >= 3) env->SetIntArrayRegion(out, 0, 3, values);
}
// What the JDK's streams use of a guest descriptor of a host file
// (FileInputStream(FileDescriptor) and the like): a second, synchronous handle
// on the same file (the descriptor's own is overlapped), a descriptor of the
// host outside Windows. -1 for anything else.
jlong JNICALL fd_host_handle(JNIEnv*, jclass, jint fd) {
    auto file = std::dynamic_pointer_cast<HostFile>(fds().get(fd));
    if (!file || !file->mappable()) return -1;
#ifdef _WIN32
    DWORD access = GENERIC_READ;
    if (!file->read_only()) access |= GENERIC_WRITE;
    HANDLE h = CreateFileW(file->host_path().c_str(), access, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                           OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE && (access & GENERIC_WRITE))
        h = CreateFileW(file->host_path().c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                        OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return -1;
    LARGE_INTEGER at;
    at.QuadPart = file->position();  // where the guest descriptor is
    SetFilePointerEx(h, at, nullptr, FILE_BEGIN);
    return static_cast<jlong>(reinterpret_cast<intptr_t>(h));
#else
    os::File h = os::kNoFile;
    if (os::file_open(file->host_path(), {.read = true, .write = !file->read_only()}, h) != 0 &&
        (file->read_only() || os::file_open(file->host_path(), {.read = true}, h) != 0))
        return -1;
    const int host = static_cast<int>(reinterpret_cast<intptr_t>(h));
    lseek(host, static_cast<off_t>(file->position()), SEEK_SET);  // where the guest descriptor is
    return host;
#endif
}

// Whether writing to a guest descriptor appends now (O_APPEND). If the handle
// that Java's streams use does not know yet (`known`), it is told here; on
// Windows the JDK says so with each write.
jboolean JNICALL fd_appends(JNIEnv*, jclass, jint fd, [[maybe_unused]] jlong host, [[maybe_unused]] jboolean known) {
    const auto file = fds().get(fd);
    const bool appends = file && (file->status_flags & O_APPEND_);
#ifndef _WIN32
    if (appends != (known == JNI_TRUE)) {
        const int flags = fcntl(static_cast<int>(host), F_GETFL);
        if (flags != -1) fcntl(static_cast<int>(host), F_SETFL, appends ? flags | O_APPEND : flags & ~O_APPEND);
    }
#endif
    return appends ? JNI_TRUE : JNI_FALSE;
}

jint JNICALL pfd_open(JNIEnv* env, jclass, jstring path_text, jint mode) {
    const std::string path = utf8(env, path_text);
    uint32_t flags = O_CLOEXEC_;
    switch (static_cast<uint32_t>(mode) & 0x30000000u) {
        case 0x20000000u: flags |= O_WRONLY_; break;
        case 0x30000000u: flags |= O_RDWR_; break;
        default: flags |= O_RDONLY_; break;
    }
    if (mode & 0x08000000) flags |= O_CREAT_;
    if (mode & 0x04000000) flags |= O_TRUNC_;
    if (mode & 0x02000000) flags |= O_APPEND_;
    GuestThread* t = current_thread();
    if (!t) t = libc::adopt_current_thread();
    return static_cast<jint>(do_syscall(*t, 56, static_cast<uint64_t>(static_cast<int64_t>(AT_FDCWD_)), reinterpret_cast<uint64_t>(path.c_str()),
                                        flags, 0660, 0, 0));
}
jlong JNICALL pfd_stat_size(JNIEnv*, jclass, jint fd) {
    GuestThread* t = current_thread();
    if (!t) t = libc::adopt_current_thread();
    kstat st{};
    if (do_syscall(*t, 80, static_cast<uint64_t>(fd), reinterpret_cast<uint64_t>(&st), 0, 0, 0, 0) < 0) return -1;
    return st.st_size;
}
void JNICALL pfd_close(JNIEnv*, jclass, jint fd) {
    GuestThread* t = current_thread();
    if (!t) t = libc::adopt_current_thread();
    do_syscall(*t, 57, static_cast<uint64_t>(fd), 0, 0, 0, 0, 0);
}

}  // namespace

bool register_natives(JNIEnv* env, const Native* natives, size_t count) {
    bool ok = true;
    for (size_t i = 0; i < count; ++i) {
        const Native& n = natives[i];
        jclass cls = env->FindClass(n.cls);
        if (!cls) {
            env->ExceptionClear();
            LOGE("framework", "framework class %s missing", n.cls);
            ok = false;
            continue;
        }
        JNINativeMethod m{const_cast<char*>(n.name), const_cast<char*>(n.signature), n.fn};
        if (env->RegisterNatives(cls, &m, 1) != JNI_OK) {
            env->ExceptionDescribe();
            LOGE("framework", "cannot register %s.%s%s", n.cls, n.name, n.signature);
            ok = false;
        }
        env->DeleteLocalRef(cls);
    }
    return ok;
}

void set_app_environment(const AppEnvironment& app) { g_app = app; }
const AppEnvironment& app_environment() { return g_app; }

bool register_framework_natives(JNIEnv* env) {
    const Native natives[] = {
        {"android/content/res/AssetManager", "nativeGetLocales", "(Z)[Ljava/lang/String;", (void*)&am_getLocales},
        {"android/content/res/AssetManager", "nativeSetConfiguration", "(II[IIIIIIIIIIIIIIII)V", (void*)&am_setConfiguration},
        {"android/content/res/AssetManager", "nativeGetResourceValue", "(IIZ[I)Z", (void*)&am_getResourceValue},
        {"android/content/res/AssetManager", "nativeGetBag", "(I)[I", (void*)&am_getBag},
        {"android/content/res/AssetManager", "nativeGetResourceName", "(I)Ljava/lang/String;", (void*)&am_getResourceName},
        {"android/content/res/AssetManager", "nativeGetIdentifier", "(Ljava/lang/String;Ljava/lang/String;Ljava/lang/String;)I", (void*)&am_getIdentifier},
        {"android/content/res/AssetManager", "nativeGetPooledString", "(II)Ljava/lang/String;", (void*)&am_getPooledString},
        {"android/content/res/AssetManager", "nativeThemeCreate", "([I)I", (void*)&am_themeCreate},
        {"android/content/res/AssetManager", "nativeThemeGetAttribute", "(IIZ[I)Z", (void*)&am_themeGetAttribute},
        {"android/content/res/AssetManager", "nativeApplyStyle", "(I[I[I[IIIII[I[I[I)V", (void*)&am_applyStyle},
        {"android/content/res/AssetManager", "nativeRetrieveAttributes", "([I[I[I[I[I[I)V", (void*)&am_retrieveAttributes},
        {"android/content/res/AssetManager", "nativeOpenNonAsset", "(ILjava/lang/String;)[B", (void*)&am_openNonAsset},
        {"android/content/res/AssetManager", "nativeOpenXmlBlock", "(ILjava/lang/String;)[Ljava/lang/Object;", (void*)&am_openXmlBlock},
        {"android/content/res/AssetManager", "nativeOpenAsset", "(Ljava/lang/String;[J)[B", (void*)&am_openAsset},
        {"android/content/res/AssetManager", "nativeReadAsset", "(JJ[BII)I", (void*)&am_readAsset},
        {"android/content/res/AssetManager", "nativeCloseAsset", "(J)V", (void*)&am_closeAsset},
        {"android/content/res/AssetManager", "nativeList", "(Ljava/lang/String;)[Ljava/lang/String;", (void*)&am_list},
        {"android/content/res/AssetManager", "nativeOpenAssetFd", "(Ljava/lang/String;)[J", (void*)&am_openAssetFd},
        {"android/content/res/AssetManager", "nativeOpenNonAssetFd", "(Ljava/lang/String;)[J", (void*)&am_openNonAssetFd},
        {"android/content/res/Resources", "nativeSetAppConfiguration", "(Ljava/lang/String;Ljava/lang/String;IIIIIIIIIIII)V", (void*)&res_setAppConfiguration},
        {"android/os/MessageQueue", "nativeInit", "()J", (void*)&mq_init},
        {"android/os/MessageQueue", "nativeDestroy", "(J)V", (void*)&mq_destroy},
        {"android/os/MessageQueue", "nativePollOnce", "(JI)V", (void*)&mq_pollOnce},
        {"android/os/MessageQueue", "nativeWake", "(J)V", (void*)&mq_wake},
        {"android/os/MessageQueue", "nativeSetFileDescriptorEvents", "(JII)Z", (void*)&mq_setFileDescriptorEvents},
        {"android/os/SystemClock", "uptimeMillis", "()J", (void*)&uptime_millis},
        {"android/os/Process", "nativeMyPid", "()I", (void*)&my_pid},
        {"android/os/Process", "nativeMyTid", "()I", (void*)&my_tid},
        {"android/util/Log", "println_native", "(IILjava/lang/String;Ljava/lang/String;)I", (void*)&log_println},
        {"android/app/ActivityManager", "nativeTotalMemory", "()J", (void*)&total_memory},
        {"android/app/ActivityManager", "nativeAvailableMemory", "()J", (void*)&available_memory},
        {"android/app/ActivityManager", "nativeSetMaxMemory", "(J)V", (void*)&set_max_memory},
        {"android/os/Debug", "nativeResidentMemory", "()J", (void*)&resident_memory},
        {"android/app/ActivityThread", "nativeWaitForStopRequest", "()V", (void*)&wait_for_stop},
        {"android/app/QueuedWork", "nativeSetCounts", "(JJ)V", (void*)&qw_setCounts},
        {"android/content/res/ResourcesHost", "nativeDisplayInfo", "([I)V", (void*)&rh_displayInfo},
        {"com/axrb/runtime/ResourceLocales", "nativeUserLanguages", "(Ljava/lang/String;)Ljava/lang/String;", (void*)&rl_userLanguages},
        {"android/os/ParcelFileDescriptor", "nativeOpen", "(Ljava/lang/String;I)I", (void*)&pfd_open},
        {"com/axrb/runtime/FileDescriptors", "nativeHostHandle", "(I)J", (void*)&fd_host_handle},
        {"com/axrb/runtime/FileDescriptors", "nativeAppends", "(IJZ)Z", (void*)&fd_appends},
        {"android/os/ParcelFileDescriptor", "nativeStatSize", "(I)J", (void*)&pfd_stat_size},
        {"android/os/ParcelFileDescriptor", "nativeClose", "(I)V", (void*)&pfd_close},
    };
    const bool core = register_natives(env, natives, std::size(natives));
    const bool graphics = register_graphics_natives(env);
    const bool views = register_view_natives(env);
    const bool gles = register_gles_natives(env);
    const bool media = register_media_natives(env) && register_hardware_buffer_natives(env);
    const bool data = register_sqlite_natives(env) && register_os_natives(env);
    return core && graphics && views && gles && media && data;
}

}  // namespace axrb::hle
