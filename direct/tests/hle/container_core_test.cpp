// The declarative half of the container: which device, modules and display an
// app gets (container_plan.h), the profiles and their properties, the store
// of installed apps (container_store.h), input scripts (input_script.h), and
// what the APK reader (arun/zip_reader.h) makes of damaged archives.
#include "hle/container_plan.h"
#include "hle/container_store.h"
#include "hle/input_script.h"

#include "arun/zip_reader.h"

#include <cstdio>
#include <fstream>
#include <set>

using namespace axrb::hle;
namespace fs = std::filesystem;

namespace {

int failures = 0;
#define CHECK(condition) \
    ((condition) ? void() : (std::printf("FAIL line %d: %s\n", __LINE__, #condition), void(++failures)))

ContainerPlan planned(const AppTraits& app, const ContainerRequest& request = {}) {
    ContainerPlan plan;
    std::string error;
    const bool ok = plan_container(request, app, plan, error);
    if (!ok) std::printf("plan: %s\n", error.c_str());
    CHECK(ok);
    return plan;
}
std::string refused(const ContainerRequest& request) {
    ContainerPlan plan;
    std::string error;
    CHECK(!plan_container(request, {}, plan, error));
    return error;
}

void plain_apps() {
    AppTraits app;
    app.package = "com.example.app";
    ContainerPlan plan = planned(app);
    CHECK(plan.profile.name == "desktop" && plan.modules.empty() && plan.display == DisplayKind::kWindow && plan.audio && !plan.code_cache && !plan.sized);

    app.portrait = true;
    CHECK(planned(app).profile.name == "phone");
    ContainerRequest r;
    r.profile = "desktop";
    CHECK(planned(app, r).profile.name == "desktop");
    app.portrait = false;

    // Phone apps name VR features they can do without.
    app.features = {"android.hardware.vr.headtracking", "oculus.software.handtracking"};
    CHECK(planned(app).modules.empty());

    r = {};
    r.width = 640, r.height = 480, r.density = 120;
    r.display = DisplayKind::kHeadless;
    r.audio = "none";
    r.code_cache = "on";
    plan = planned(app, r);
    CHECK(plan.sized && plan.profile.width == 640 && plan.profile.height == 480 && plan.profile.density == 120);
    CHECK(plan.display == DisplayKind::kHeadless && !plan.audio && plan.code_cache);
}

void bad_requests() {
    ContainerRequest r;
    r.profile = "toaster";
    CHECK(refused(r).find("desktop") != std::string::npos);  // names the ones there are
    r = {};
    r.module = "nonsense";
    CHECK(refused(r).find("nonsense") != std::string::npos);
    r = {};
    r.density = 5000;
    CHECK(!refused(r).empty());
    r = {};
    r.audio = "loud";
    CHECK(!refused(r).empty());
    r = {};
    r.code_cache = "maybe";
    CHECK(refused(r).find("on, off") != std::string::npos);
    int w = 0, h = 0;
    CHECK(parse_size("1280x800", w, h) && w == 1280 && h == 800);
    for (const char* bad : {"", "x", "1280", "1280x", "x800", "1280x800x", "-5x800", "10x10", "99999x800", "1280 x800"}) CHECK(!parse_size(bad, w, h));
}

void xr_apps() {
    AppTraits quest;
    quest.categories = {"android.intent.category.LAUNCHER", "com.oculus.intent.category.VR"};
    AppTraits openxr;
    openxr.libraries = {"libmain.so", "libopenxr_loader.so"};
    AppTraits required;
    required.features = required.required_features = {"android.hardware.vr.headtracking"};
#if AXRB_HLE_XR
    for (const AppTraits& app : {quest, openxr, required}) {
        const ContainerPlan plan = planned(app);
        CHECK(plan.has_module("xr") && plan.profile.name == "quest3" && plan.display == DisplayKind::kNone);
        CHECK(!plan.reason.empty());
    }
    ContainerRequest r;
    r.module = "none";
    ContainerPlan plan = planned(quest, r);
    CHECK(plan.modules.empty() && plan.profile.name == "desktop" && plan.display == DisplayKind::kWindow);
    // The module without its device, and the device's screen in a window.
    r = {};
    r.profile = "desktop";
    CHECK(planned(quest, r).has_module("xr") && planned(quest, r).profile.name == "desktop");
    r = {};
    r.display = DisplayKind::kWindow;
    CHECK(planned(quest, r).display == DisplayKind::kWindow);
    r = {};
    r.module = "xr";
    CHECK(planned({}, r).has_module("xr"));
#else
    for (const AppTraits& app : {quest, openxr, required}) CHECK(planned(app).modules.empty() && planned(app).profile.name == "desktop");
    CHECK(find_module("xr") == nullptr);
#endif
}

void profiles() {
    std::set<std::string> names;
    for (const DeviceProfile& p : device_profiles()) {
        CHECK(names.insert(p.name).second);
        std::set<std::string> keys;
        bool sdk = false, model = false;
        for (const auto& [key, value] : system_properties(p)) {
            CHECK(keys.insert(key).second);
            sdk |= key == "ro.build.version.sdk" && value == std::to_string(kAndroidSdk);
            model |= key == "ro.product.model" && value == p.model;
        }
        CHECK(sdk && model);
    }
    // The core's own devices know nothing of a headset.
    for (const DeviceProfile& p : {desktop_profile(), phone_profile()}) {
        const std::string features = feature_list(p);
        for (const char* word : {"vr.", "oculus", "xr."}) CHECK(features.find(word) == std::string::npos);
        for (const auto& [key, value] : system_properties(p)) CHECK(key.find("oculus") == std::string::npos && value.find("Quest") == std::string::npos);
    }
}

void traits() {
    AppTraits app;
    CHECK(!app.wrong_abi());  // Java only
    app.other_abis = {"x86_64"};
    CHECK(app.wrong_abi());
    app.libraries = {"libmain.so"};
    CHECK(!app.wrong_abi() && app.has_library("libmain.so") && !app.has_library("main"));
}

void names() {
    for (const char* good : {"com.example.app", "a", "Game-2_b", "9lives", "com1x.app", "console"}) CHECK(valid_container_name(good));
    for (const char* bad : {"", ".", "..", ".hidden", "a/b", "a\\b", "a:b", "C:", "a b", "app.", "nul", "NUL.txt", "com1.example", "lpt9", "-x", "\xc3\xa9"})
        CHECK(!valid_container_name(bad));
    CHECK(!valid_container_name(std::string(200, 'a')));
}

void records() {
    Container c;
    c.name = "one";
    c.package = "com.example.app";
    c.label = "A = \"B\"\nversion_code=9";  // must stay one line
    c.version_name = "1.0";
    c.version_code = 1ll << 40;
    c.settings.size = "640x480";
    Container back;
    back.name = "one";
    CHECK(read_record(write_record(c), back));
    CHECK(back.name == "one" && back.package == c.package && back.version_code == 1ll << 40 && back.settings.size == "640x480");
    CHECK(back.label == "A = \"B\"version_code=9" && back.settings.profile.empty());
    CHECK(read_record("package=x\r\nfrom_the_future=1\r\nno equals\r\n", back) && back.package == "x");
    CHECK(!read_record("", back) && !read_record("label=x\n", back));

    // A record as it was before the settings had a table: read, and written the same.
    const std::string before =
        "version_code=7\npackage=com.example.app\nlabel=App\nversion_name=1.0\nconverter=12-34\nprofile=phone\nmodule=none\n"
        "display=headless\nsize=640x480\ndensity=160\naudio=none\nactivity=com.example.app.Main\n";
    CHECK(read_record(before, back) && write_record(back) == before);
    CHECK((back.settings.arguments() == std::vector<std::string>{"--profile", "phone", "--module", "none", "--display", "headless", "--size", "640x480",
                                                                 "--density", "160", "--audio", "none", "--launch", "com.example.app.Main"}));
    // Every setting of the table has a text, a key and an option of its own.
    Container all;
    all.package = "x";
    std::vector<std::string> arguments;
    std::set<std::string> keys = {"version_code", "package", "label", "version_name", "converter"};
    for (const LaunchSetting& s : launch_settings()) {
        all.settings.*s.text = s.key;
        arguments.insert(arguments.end(), {s.option, s.key});
        CHECK(keys.insert(s.key).second && keys.insert(s.option).second);
    }
    CHECK(all.settings.arguments() == arguments);
    CHECK(read_record(write_record(all), back) && back.settings.arguments() == arguments);

    LaunchSettings s;
    s.profile = "phone", s.size = "640x480";
    LaunchSettings o;
    o.size = "800x600", o.audio = "none";
    s.override_with(o);
    CHECK((s.arguments() == std::vector<std::string>{"--profile", "phone", "--size", "800x600", "--audio", "none"}));
    ContainerRequest r;
    std::string error;
    CHECK(s.request(r, error) && r.width == 800 && r.audio == "none" && r.code_cache == "off" && r.module == "auto");
    s.code_cache = "on";
    CHECK(s.request(r, error) && r.code_cache == "on");
    s.density = "12x";
    CHECK(!s.request(r, error));
    s.density.clear(), s.display = "hologram";
    CHECK(!s.request(r, error) && error.find("hologram") != std::string::npos);

    s = {};  // how ETC2 textures are kept: without loss unless asked for
    r = {};
    CHECK(s.request(r, error) && r.textures == Etc2Textures::kExact && planned({}, r).textures == Etc2Textures::kExact);
    for (Etc2Textures t : {Etc2Textures::kExact, Etc2Textures::kSmall, Etc2Textures::kOff}) {
        s.textures = etc2_textures_name(t);
        CHECK(s.request(r, error) && r.textures == t && planned({}, r).textures == t);
        CHECK((s.arguments() == std::vector<std::string>{"--textures", s.textures}));
    }
    for (const char* unknown : {"0", "Small", "small ", "tiny"}) {
        s.textures = unknown;
        CHECK(!s.request(r, error) && error == "unknown textures \"" + s.textures + "\" (exact, small, off)");
    }
}

void write(const fs::path& path, const std::string& text) {
    fs::create_directories(path.parent_path());
    std::ofstream(path, std::ios::binary) << text;
}
std::string read(const fs::path& path) {
    std::ifstream file(path, std::ios::binary);
    return {std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>()};
}

void store() {
    const fs::path root = fs::temp_directory_path() / ("axrb-container-core-test-" + std::to_string(std::hash<std::string>()(__TIME__ __DATE__)));
    fs::remove_all(root);
    const ContainerStore store(root);
    CHECK(store.list().empty());
    std::string error;
    Container c;
    CHECK(!store.find("one", c, error) && !error.empty());
    CHECK(!store.find("..", c, error));

    c = {};
    c.name = "one";
    c.package = "com.example.app";
    write(store.staging("one") / "base.apk", "v1");
    CHECK(store.commit(c, error) && read(store.apk("one")) == "v1" && !fs::exists(store.staging("one")));
    write(store.data("one") / "file", "saved");
    write(store.staging("one") / "base.apk", "v2");
    c.version_code = 2;
    CHECK(store.commit(c, error) && read(store.apk("one")) == "v2" && read(store.data("one") / "file") == "saved");
    CHECK(!fs::exists(store.directory("one") / "app.old"));
    // Without anything staged the installed version stays.
    CHECK(!store.commit(c, error) && read(store.apk("one")) == "v2");

    Container found;
    CHECK(store.find("one", found, error) && found.version_code == 2);
    CHECK(store.find("com.example.app", found, error) && found.name == "one");
    c.name = "two";
    write(store.staging("two") / "base.apk", "v1");
    CHECK(store.commit(c, error) && store.list().size() == 2 && store.list()[1].name == "two");
    CHECK(!store.find("com.example.app", found, error));  // which one?

    CHECK(store.clear_data("one", error) && !fs::exists(store.data("one")) && fs::exists(store.apk("one")));
    CHECK(store.remove("one", error) && !fs::exists(store.directory("one")) && store.list().size() == 1);
    write(root / "stranger" / "file", "not a container");
    CHECK(!store.remove("stranger", error) && fs::exists(root / "stranger" / "file"));
    CHECK(!store.remove("..", error) && fs::exists(root));
    fs::remove_all(root);
}

// Expansion files are gigabytes that may be nowhere else: whatever goes wrong, they are somewhere.
void expansion_files() {
    const fs::path root = fs::temp_directory_path() / ("axrb-container-obb-test-" + std::to_string(std::hash<std::string>()(__TIME__ __DATE__)));
    fs::remove_all(root);
    const ContainerStore store(root / "store");
    const fs::path given = root / "given", app = store.directory("one") / "app", old = store.directory("one") / "app.old";
    std::string error;
    Container c, found;
    c.name = "one";
    c.package = "com.example.app";
    const auto stage = [&](const char* version) { write(store.staging("one") / "base.apk", version); };

    // Nothing staged: neither a first installation nor an update takes the folder.
    write(given / "sub" / "main.obb", "first");
    CHECK(!store.commit(c, error, given) && read(given / "sub" / "main.obb") == "first" && !fs::exists(app));
    stage("v1");
    CHECK(store.commit(c, error, given) && read(store.obb("one") / "sub" / "main.obb") == "first" && !fs::exists(given));
    write(given / "main.obb", "second");
    CHECK(!store.commit(c, error, given) && read(given / "main.obb") == "second" && read(store.obb("one") / "sub" / "main.obb") == "first");

    // An update keeps them, takes another folder, or fails and changes nothing.
    stage("v2");
    CHECK(store.commit(c, error) && read(store.apk("one")) == "v2" && read(store.obb("one") / "sub" / "main.obb") == "first");
    stage("v3");
    c.version_code = 3;
    CHECK(!store.commit(c, error, root / "missing") && error.find("missing") != std::string::npos);
    CHECK(read(store.apk("one")) == "v2" && read(store.obb("one") / "sub" / "main.obb") == "first" && store.find("one", found, error) && found.version_code == 0);
    fs::create_directories(store.directory("one") / "container.new");  // the record cannot be written
    stage("v3");
    CHECK(!store.commit(c, error, given) && read(given / "main.obb") == "second");
    CHECK(read(store.apk("one")) == "v2" && read(store.obb("one") / "sub" / "main.obb") == "first");
    stage("v3");
    CHECK(!store.commit(c, error) && read(store.obb("one") / "sub" / "main.obb") == "first");
    fs::remove(store.directory("one") / "container.new");
    stage("v3");
    CHECK(store.commit(c, error, given) && read(store.obb("one") / "main.obb") == "second" && !fs::exists(store.obb("one") / "sub") && !fs::exists(old));

    // Cut short before the new version was in place, and before it had the files.
    fs::rename(app, old);
    stage("v4");
    CHECK(store.commit(c, error) && read(store.apk("one")) == "v4" && read(store.obb("one") / "main.obb") == "second");
    fs::rename(app, old);
    write(store.apk("one"), "v5");
    stage("v6");
    CHECK(store.commit(c, error) && read(store.apk("one")) == "v6" && read(store.obb("one") / "main.obb") == "second" && !fs::exists(old));

    // Staged ones (a copy) replace those it had.
    stage("v7");
    write(store.staging("one") / "obb" / "main.obb", "third");
    CHECK(store.commit(c, error) && read(store.obb("one") / "main.obb") == "third");
    fs::remove_all(root);
}

void scripts() {
    ScriptCommand c;
    bool empty = false;
    std::string error;
    CHECK(parse_script_line("  # comment", c, empty, error) && empty);
    CHECK(parse_script_line("", c, empty, error) && empty);
    CHECK(parse_script_line("tap 10 20.5\r", c, empty, error) && !empty && c.kind == ScriptCommand::kTap && c.numbers[1] == 20.5f);
    CHECK(parse_script_line("type Hello  world ", c, empty, error) && c.text == "Hello  world ");
    CHECK(parse_script_line("key ENTER", c, empty, error) && c.key_code == 66);
    CHECK(parse_script_line("swipe 1 2 3 4 500", c, empty, error) && c.numbers.size() == 5);
    for (const char* bad : {"tap 1", "tap 1 2 3", "tap a b", "key NOPE", "wait -1", "jump", "type", "screenshot"}) {
        error.clear();
        CHECK(!parse_script_line(bad, c, empty, error) && !error.empty());
    }
    CHECK(key_code_for_virtual_key('A') == 29 && key_code_for_virtual_key(0x70) == 131 && key_code_for_virtual_key(0xff) == 0);
}

using Bytes = std::vector<std::uint8_t>;

struct Entry {
    std::string name;
    int method;  // 0 stored, 8 deflated
    Bytes data;
    std::uint32_t crc32;
    std::uint32_t declared_size;
    std::string local_extra;  // in the local header only
};

Bytes archive(const std::vector<Entry>& entries) {
    Bytes zip, directory;
    const auto put = [](Bytes& out, std::uint64_t value, int bytes) {
        for (int i = 0; i < bytes; ++i) out.push_back(static_cast<std::uint8_t>(value >> (8 * i)));
    };
    const auto common = [&](Bytes& out, const Entry& e, std::size_t extra) {  // version, flags, method, time, CRC, sizes, name and extra lengths
        put(out, 20, 2), put(out, 0, 2), put(out, e.method, 2), put(out, 0, 4), put(out, e.crc32, 4);
        put(out, e.data.size(), 4), put(out, e.declared_size, 4), put(out, e.name.size(), 2), put(out, extra, 2);
    };
    for (const Entry& e : entries) {
        const std::size_t offset = zip.size();
        put(zip, 0x04034b50, 4), common(zip, e, e.local_extra.size());
        zip.insert(zip.end(), e.name.begin(), e.name.end());
        zip.insert(zip.end(), e.local_extra.begin(), e.local_extra.end());
        zip.insert(zip.end(), e.data.begin(), e.data.end());
        put(directory, 0x02014b50, 4), put(directory, 20, 2), common(directory, e, 0);
        put(directory, 0, 2), put(directory, 0, 2), put(directory, 0, 2), put(directory, 0, 4), put(directory, offset, 4);
        directory.insert(directory.end(), e.name.begin(), e.name.end());
    }
    const std::size_t at = zip.size();
    zip.insert(zip.end(), directory.begin(), directory.end());
    put(zip, 0x06054b50, 4), put(zip, 0, 4), put(zip, entries.size(), 2), put(zip, entries.size(), 2);
    put(zip, directory.size(), 4), put(zip, at, 4), put(zip, 0, 2);
    return zip;
}

// An archive of one deflated entry, "a": 1 MiB of zeros in 1033 bytes (1015:1).
Bytes zeros_archive(std::uint32_t declared_size) {
    Bytes data = {0xed, 0xc1, 0x31, 0x01, 0, 0, 0, 0xc2, 0xa0, 0xf5, 0x4f, 0x6d, 0x08, 0x5f, 0xa0};
    data.resize(data.size() + 1016);
    data.insert(data.end(), {0x3e, 0x03});
    return archive({{"a", 8, data, 0xa738ea1c, declared_size, {}}});
}

// Games ship entries that are nearly all zeros. Only a ratio that DEFLATE cannot reach is refused.
void compression_ratios() {
    const auto bytes = zeros_archive(1 << 20);
    const auto zip = arun::pkg::ZipReader::FromBytes(bytes, "zeros");
    CHECK(zip.ok());
    if (zip.ok()) {
        const auto* entry = zip->Find("a");
        CHECK(entry);
        if (entry) {
            const auto out = zip->Extract(*entry);
            CHECK(out.ok() && *out == std::vector<std::uint8_t>(1 << 20));
        }
    }
    CHECK(!arun::pkg::ZipReader::FromBytes(zeros_archive(1 << 21), "false size").ok());
}

const std::string kPlain = "hello hello hello hello, reader";
const Bytes kDeflated = {0xcb, 0x48, 0xcd, 0xc9, 0xc9, 0x57, 0xc8, 0x40, 0x27, 0x75, 0x14, 0x8a, 0x52, 0x13, 0x53, 0x52, 0x8b, 0x00};
constexpr std::uint32_t kPlainCrc = 0x00d419a2;

// What the only entry of an archive holds, or "refused".
std::string content(const Entry& entry) {
    const Bytes bytes = archive({entry});
    const auto zip = arun::pkg::ZipReader::FromBytes(bytes, "one entry");
    if (!zip.ok()) return "not opened";
    const auto out = zip->Extract(zip->entries()[0]);
    return out.ok() ? std::string(out->begin(), out->end()) : "refused";
}

void compressed_entries() {
    const auto size = static_cast<std::uint32_t>(kPlain.size());
    const Entry good{"a", 8, kDeflated, kPlainCrc, size, {}};
    CHECK(content(good) == kPlain);
    // The stream decides where it ends, the directory how much comes out of it.
    Entry e = good;
    e.data.insert(e.data.end(), {1, 2, 3});
    CHECK(content(e) == kPlain);
    for (std::size_t length = 0; length < kDeflated.size(); ++length) {
        e.data.assign(kDeflated.begin(), kDeflated.begin() + length);
        CHECK(content(e) == "refused");
    }
    e = good;
    for (const std::uint32_t wrong : {0u, 1u, size - 1, size + 1, size * 20}) {
        e.declared_size = wrong;
        CHECK(content(e) == "refused");
    }
    e = good;
    e.crc32 ^= 1;
    CHECK(content(e) == "refused");
    e = good;
    e.data[0] = 0x07;  // a block of the reserved type
    CHECK(content(e) == "refused");
    CHECK(content({"far match", 8, {0x4b, 0x04, 0x42, 0x00}, 0, 4, {}}) == "refused");  // "a", then what is 2 bytes back

    CHECK(content({"nothing", 8, {0x03, 0x00}, 0, 0, {}}).empty());
    CHECK(content({"no stream", 8, {}, 0, 0, {}}) == "refused");
    CHECK(content({"nothing", 0, {}, 0, 0, {}}).empty());
    CHECK(content({"stored", 0, {'h', 'i'}, 0xd8932aac, 2, {}}) == "hi");
    CHECK(content({"stored", 0, {'h', 'i'}, 0xd8932aac, 3, {}}) == "refused");
}

// With fast reading, opening an archive does not read the entries' local headers:
// a damaged one is an error for whoever uses that entry, and for nobody else.
// Without, it makes the whole archive unreadable.
void damaged_local_headers(bool fast) {
    const Entry hi{"hi", 0, {'h', 'i'}, 0xd8932aac, 2, "extra"};
    const Entry text{"text", 8, kDeflated, kPlainCrc, static_cast<std::uint32_t>(kPlain.size()), {}};
    const Bytes good = archive({text, hi});
    const std::size_t second = 30 + 4 + kDeflated.size();  // hi's local header

    const auto check = [&](const Bytes& bytes, bool readable) {
        const auto zip = arun::pkg::ZipReader::FromBytes(bytes, "two entries");
        if (!fast && !readable) {
            CHECK(!zip.ok() && zip.status().code() == arun::ReasonCode::kPackageMalformed);
            return;
        }
        CHECK(zip.ok() && zip->entries().size() == 2);
        if (!zip.ok()) return;
        const auto* first = zip->Find("text");
        CHECK(first == &zip->entries()[0] && first->data_offset == 34 && zip->Extract(*first).ok());
        const auto& entry = zip->entries()[1];
        CHECK(zip->Find("hi") == (readable ? &entry : nullptr));
        CHECK(entry.data_offset == (readable ? second + 30 + 2 + 5 : 0));
        CHECK(zip->RawData(entry).ok() == readable && zip->Extract(entry).ok() == readable);
    };
    check(good, true);
    Bytes bytes = good;
    bytes[second] = 'X';  // the signature
    check(bytes, false);
    bytes = good;
    bytes[second + 27] = 0xff;  // a name that leaves no room for the data
    check(bytes, false);

    // What the directory says of the data is checked when the archive is opened.
    bytes = good;
    bytes[bytes.size() - 22 - 48 + 23] = 0x7f;  // hi's compressed size
    CHECK(!arun::pkg::ZipReader::FromBytes(bytes, "false size").ok());

    // A reader stays as it was opened.
    bytes = good;
    bytes[second] = 'X';
    const auto zip = arun::pkg::ZipReader::FromBytes(fast ? bytes : good, "either");
    arun::pkg::UseFastZipReading(!fast);
    CHECK(zip.ok() && (zip->Find("hi") == nullptr) == fast && zip->Extract(zip->entries()[1]).ok() == !fast);
    arun::pkg::UseFastZipReading(fast);
}

void entry_names() {
    std::vector<Entry> entries;
    for (int i = 0; i < 1000; ++i) entries.push_back({"assets/" + std::to_string(i), 0, {}, 0, 0, {}});
    for (int i = 0; i < 1000; i += 3) entries.push_back({"assets/" + std::to_string(i), 0, {'h', 'i'}, 0xd8932aac, 2, {}});
    entries.push_back({"", 0, {}, 0, 0, {}});
    const Bytes bytes = archive(entries);
    const auto zip = arun::pkg::ZipReader::FromBytes(bytes, "names");
    CHECK(zip.ok());
    if (!zip.ok()) return;
    // Of entries with one name, the first.
    int wrong = 0;
    for (int i = 0; i < 1000; ++i) wrong += zip->Find("assets/" + std::to_string(i)) != &zip->entries()[i];
    CHECK(wrong == 0);
    CHECK(zip->Find("") == &zip->entries().back());
    CHECK(!zip->Find("assets/1000") && !zip->Find("assets") && !zip->Find("ASSETS/1"));
    const auto none = archive({});
    const auto empty = arun::pkg::ZipReader::FromBytes(none, "empty");
    CHECK(empty.ok() && empty->entries().empty() && !empty->Find("a"));
}

// Both ways of reading: the one the HLE runtime chooses, and the default.
void apk_reader() {
    for (const bool fast : {false, true}) {
        const int before = failures;
        arun::pkg::UseFastZipReading(fast);
        compression_ratios();
        compressed_entries();
        damaged_local_headers(fast);
        entry_names();
        if (failures != before) std::printf("... with fast reading %s\n", fast ? "on" : "off");
    }
}

}  // namespace

int main() {
    plain_apps();
    bad_requests();
    xr_apps();
    profiles();
    traits();
    names();
    records();
    store();
    expansion_files();
    scripts();
    apk_reader();
    std::printf("container core: %d failure(s)\n", failures);
    return failures != 0;
}
